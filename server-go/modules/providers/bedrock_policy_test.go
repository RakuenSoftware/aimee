package providers

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestDeriveBedrockSessionPolicyFoundationAndStreaming(t *testing.T) {
	t.Parallel()
	policy, err := DeriveBedrockSessionPolicy(BedrockPolicyRequest{
		Version:      1,
		Type:         BedrockTargetFoundation,
		Partition:    "aws",
		InvokeRegion: "us-east-1",
		RegionSet:    []string{"us-east-1"},
		ID:           "anthropic.claude-sonnet-4-20250514-v1:0",
		IsStreaming:  true,
	})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	want := `{"Version":"2012-10-17","Statement":[{"Effect":"Allow","Action":["bedrock:InvokeModelWithResponseStream"],"Resource":["arn:aws:bedrock:us-east-1::foundation-model/anthropic.claude-sonnet-4-20250514-v1:0"]}]}`
	if policy != want {
		t.Fatalf("policy =\n %s\nwant:\n %s", policy, want)
	}
}

func TestDeriveBedrockSessionPolicyCrossRegionProfileDedupAndSort(t *testing.T) {
	t.Parallel()
	req := BedrockPolicyRequest{
		Version:      1,
		Type:         BedrockTargetCrossRegionInferenceProfile,
		Partition:    "aws",
		InvokeRegion: "us-east-1",
		RegionSet:    []string{"us-west-2", "us-east-1"},
		Account:      "123456789012",
		ID:           "us.anthropic.claude-sonnet-4-20250514-v1:0",
		UnderlyingFMArns: []string{
			"arn:aws:bedrock:us-west-2::foundation-model/anthropic.claude-sonnet-4-20250514-v1:0",
			"arn:aws:bedrock:us-east-1::foundation-model/anthropic.claude-sonnet-4-20250514-v1:0",
			"arn:aws:bedrock:us-east-1::foundation-model/anthropic.claude-sonnet-4-20250514-v1:0",
		},
		IsStreaming: false,
	}
	raw, _ := json.Marshal(req)
	reply, status := Rules(ring.ModuleInvocation{StageID: StageBedrockPolicy}, raw)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status=%v, want OK", status)
	}
	var resp BedrockPolicyResponse
	if err := json.Unmarshal(reply, &resp); err != nil {
		t.Fatalf("unmarshal: %v", err)
	}
	want := `{"Version":"2012-10-17","Statement":[{"Effect":"Allow","Action":["bedrock:InvokeModel"],"Resource":["arn:aws:bedrock:us-east-1:123456789012:inference-profile/us.anthropic.claude-sonnet-4-20250514-v1:0","arn:aws:bedrock:us-east-1::foundation-model/anthropic.claude-sonnet-4-20250514-v1:0","arn:aws:bedrock:us-west-2::foundation-model/anthropic.claude-sonnet-4-20250514-v1:0"]}]}`
	if resp.Policy != want {
		t.Fatalf("policy =\n %s\nwant:\n %s", resp.Policy, want)
	}
}

func TestDeriveBedrockSessionPolicyFailClosed(t *testing.T) {
	t.Parallel()
	cases := []struct {
		name string
		req  BedrockPolicyRequest
	}{
		{
			name: "wildcard id rejected",
			req: BedrockPolicyRequest{
				Version: 1, Type: BedrockTargetFoundation, Partition: "aws",
				InvokeRegion: "us-east-1", RegionSet: []string{"us-east-1"}, ID: "*",
			},
		},
		{
			name: "cross-partition underlying arn rejected",
			req: BedrockPolicyRequest{
				Version: 1, Type: BedrockTargetCrossRegionInferenceProfile, Partition: "aws",
				InvokeRegion: "us-east-1", RegionSet: []string{"us-east-1"}, Account: "123456789012",
				ID: "p1", UnderlyingFMArns: []string{"arn:aws-us-gov:bedrock:us-east-1::foundation-model/m1"},
			},
		},
		{
			name: "uncovered region rejected",
			req: BedrockPolicyRequest{
				Version: 1, Type: BedrockTargetCrossRegionInferenceProfile, Partition: "aws",
				InvokeRegion: "us-east-1", RegionSet: []string{"us-east-1", "us-west-2"}, Account: "123456789012",
				ID: "p1", UnderlyingFMArns: []string{"arn:aws:bedrock:us-east-1::foundation-model/m1"},
			},
		},
		{
			name: "bad account rejected",
			req: BedrockPolicyRequest{
				Version: 1, Type: BedrockTargetProvisioned, Partition: "aws",
				InvokeRegion: "us-east-1", RegionSet: []string{"us-east-1"}, Account: "12345", ID: "m1",
			},
		},
		{
			name: "unknown type rejected",
			req: BedrockPolicyRequest{
				Version: 1, Type: BedrockTargetType(99), Partition: "aws",
				InvokeRegion: "us-east-1", RegionSet: []string{"us-east-1"}, ID: "m1",
			},
		},
	}
	for _, tc := range cases {
		if _, err := DeriveBedrockSessionPolicy(tc.req); err == nil {
			t.Fatalf("%s: expected fail-closed error, got nil", tc.name)
		}
	}
}
