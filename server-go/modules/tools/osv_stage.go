package tools

import (
	"encoding/json"

	"github.com/RakuenSoftware/aimee/server-go/modules/module-runtime/jsonx"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	StageOSVCheck uint32 = 4
	EventOSVCheck uint32 = 6916 // 4096 + 11*256 + 4
)

type OSVCheckRequest struct {
	Version int      `json:"version"`
	Op      string   `json:"op"` // "infer_target" | "check_response"
	Argv    []string `json:"argv,omitempty"`
	RawJSON string   `json:"raw_json,omitempty"`
}

type OSVCheckResponse struct {
	Matched     bool       `json:"matched,omitempty"`
	Target      *OSVTarget `json:"target,omitempty"`
	HasMalware  bool       `json:"has_malware,omitempty"`
	AdvisoryIDs string     `json:"advisory_ids,omitempty"`
}

func handleOSVCheck(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req OSVCheckRequest
	if err := jsonx.DecodeStrict(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	var resp OSVCheckResponse
	switch req.Op {
	case "infer_target":
		if target, ok := OSVInferTargetFromArgv(req.Argv); ok {
			resp.Matched = true
			resp.Target = &target
		}
	case "check_response":
		resp.HasMalware, resp.AdvisoryIDs = OSVResponseHasMalware([]byte(req.RawJSON))
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
	out, err := json.Marshal(resp)
	if err != nil {
		return nil, ring.ModuleStatusInternal
	}
	return out, ring.ModuleStatusOK
}
