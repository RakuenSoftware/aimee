package providers

import (
	"encoding/json"
	"errors"
	"fmt"
	"sort"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventBedrockPolicy uint32 = 12548
	StageBedrockPolicy uint32 = 4
)

// BedrockTargetType mirrors bedrock_target_type_t in bedrock_policy.h.
type BedrockTargetType int

const (
	BedrockTargetFoundation                   BedrockTargetType = 0
	BedrockTargetProvisioned                  BedrockTargetType = 1
	BedrockTargetCustom                       BedrockTargetType = 2
	BedrockTargetAppInferenceProfile          BedrockTargetType = 3
	BedrockTargetCrossRegionInferenceProfile  BedrockTargetType = 4
)

type BedrockPolicyRequest struct {
	Version          int               `json:"version"`
	Type             BedrockTargetType `json:"type"`
	Partition        string            `json:"partition"`
	InvokeRegion     string            `json:"invoke_region"`
	RegionSet        []string          `json:"region_set"`
	Account          string            `json:"account,omitempty"`
	ID               string            `json:"id"`
	UnderlyingFMArns []string          `json:"underlying_fm_arns,omitempty"`
	IsStreaming      bool              `json:"is_streaming"`
}

type BedrockPolicyResponse struct {
	Policy string `json:"policy"`
}

var errInvalidBedrockTarget = errors.New("invalid bedrock target")

func bedrockTokenSafe(s string) bool {
	if s == "" {
		return false
	}
	for i := 0; i < len(s); i++ {
		c := s[i]
		ok := (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
			c == ':' || c == '/' || c == '.' || c == '-' || c == '_'
		if !ok {
			return false
		}
	}
	return true
}

func bedrockRegionValid(region string) bool {
	if region == "" || len(region) > 63 {
		return false
	}
	for i := 0; i < len(region); i++ {
		c := region[i]
		if !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') {
			return false
		}
	}
	return true
}

func bedrockAccountValid(account string) bool {
	if len(account) != 12 {
		return false
	}
	for i := 0; i < 12; i++ {
		if account[i] < '0' || account[i] > '9' {
			return false
		}
	}
	return true
}

func bedrockPartitionValid(p string) bool {
	return p == "aws" || p == "aws-us-gov" || p == "aws-cn"
}

func bedrockFMArnRegion(arn, partition string) (string, bool) {
	if !bedrockTokenSafe(arn) {
		return "", false
	}
	prefix := "arn:" + partition + ":bedrock:"
	if !strings.HasPrefix(arn, prefix) {
		return "", false
	}
	rest := arn[len(prefix):]
	const marker = "::foundation-model/"
	idx := strings.Index(rest, marker)
	if idx <= 0 || strings.IndexByte(rest[:idx], ':') >= 0 {
		return "", false
	}
	if len(rest) <= idx+len(marker) {
		return "", false
	}
	region := rest[:idx]
	if !bedrockRegionValid(region) {
		return "", false
	}
	return region, true
}

type bedrockResSet struct {
	seen map[string]struct{}
	list []string
}

func (s *bedrockResSet) add(arn string) error {
	if !bedrockTokenSafe(arn) || len(arn) >= 512 {
		return errInvalidBedrockTarget
	}
	if _, exists := s.seen[arn]; exists {
		return nil
	}
	if len(s.list) >= 65 {
		return errInvalidBedrockTarget
	}
	s.seen[arn] = struct{}{}
	s.list = append(s.list, arn)
	return nil
}

// DeriveBedrockSessionPolicy derives a minimal, fail-closed, canonically sorted
// AWS IAM session policy JSON for a Bedrock invocation target.
func DeriveBedrockSessionPolicy(req BedrockPolicyRequest) (string, error) {
	if !bedrockPartitionValid(req.Partition) || !bedrockTokenSafe(req.ID) ||
		!bedrockRegionValid(req.InvokeRegion) ||
		len(req.RegionSet) == 0 || len(req.RegionSet) > 64 || len(req.UnderlyingFMArns) > 64 {
		return "", errInvalidBedrockTarget
	}
	for _, r := range req.RegionSet {
		if !bedrockRegionValid(r) {
			return "", errInvalidBedrockTarget
		}
	}

	rs := bedrockResSet{seen: make(map[string]struct{}, 8)}
	part := req.Partition

	switch req.Type {
	case BedrockTargetFoundation:
		if len(req.RegionSet) != 1 || req.RegionSet[0] != req.InvokeRegion || len(req.UnderlyingFMArns) != 0 {
			return "", errInvalidBedrockTarget
		}
		if err := rs.add(fmt.Sprintf("arn:%s:bedrock:%s::foundation-model/%s", part, req.InvokeRegion, req.ID)); err != nil {
			return "", err
		}

	case BedrockTargetProvisioned, BedrockTargetCustom:
		if !bedrockAccountValid(req.Account) ||
			len(req.RegionSet) != 1 || req.RegionSet[0] != req.InvokeRegion || len(req.UnderlyingFMArns) != 0 {
			return "", errInvalidBedrockTarget
		}
		kind := "custom-model"
		if req.Type == BedrockTargetProvisioned {
			kind = "provisioned-model"
		}
		if err := rs.add(fmt.Sprintf("arn:%s:bedrock:%s:%s:%s/%s", part, req.InvokeRegion, req.Account, kind, req.ID)); err != nil {
			return "", err
		}

	case BedrockTargetAppInferenceProfile, BedrockTargetCrossRegionInferenceProfile:
		if len(req.UnderlyingFMArns) == 0 || !bedrockAccountValid(req.Account) {
			return "", errInvalidBedrockTarget
		}
		kind := "inference-profile"
		if req.Type == BedrockTargetAppInferenceProfile {
			kind = "application-inference-profile"
		}
		if err := rs.add(fmt.Sprintf("arn:%s:bedrock:%s:%s:%s/%s", part, req.InvokeRegion, req.Account, kind, req.ID)); err != nil {
			return "", err
		}
		covered := make([]bool, len(req.RegionSet))
		for _, fmArn := range req.UnderlyingFMArns {
			region, ok := bedrockFMArnRegion(fmArn, part)
			if !ok {
				return "", errInvalidBedrockTarget
			}
			found := false
			for j, r := range req.RegionSet {
				if r == region {
					covered[j] = true
					found = true
					break
				}
			}
			if !found {
				return "", errInvalidBedrockTarget
			}
			if err := rs.add(fmArn); err != nil {
				return "", err
			}
		}
		for _, ok := range covered {
			if !ok {
				return "", errInvalidBedrockTarget
			}
		}

	default:
		return "", errInvalidBedrockTarget
	}

	if len(rs.list) == 0 {
		return "", errInvalidBedrockTarget
	}
	sort.Strings(rs.list)

	action := "bedrock:InvokeModel"
	if req.IsStreaming {
		action = "bedrock:InvokeModelWithResponseStream"
	}

	var b strings.Builder
	b.Grow(128 + len(rs.list)*80)
	b.WriteString(`{"Version":"2012-10-17","Statement":[{"Effect":"Allow","Action":["`)
	b.WriteString(action)
	b.WriteString(`"],"Resource":[`)
	for i, arn := range rs.list {
		if i > 0 {
			b.WriteByte(',')
		}
		b.WriteByte('"')
		b.WriteString(arn)
		b.WriteByte('"')
	}
	b.WriteString(`]}]}`)
	return b.String(), nil
}

func handleBedrockPolicy(inv ring.ModuleInvocation, body []byte) ([]byte, ring.ModuleStatus) {
	if inv.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req BedrockPolicyRequest
	if err := jsonx.DecodeStrict(body, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	policy, err := DeriveBedrockSessionPolicy(req)
	if err != nil {
		return nil, ring.ModuleStatusInvalidRequest
	}
	out, err := json.Marshal(BedrockPolicyResponse{Policy: policy})
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
