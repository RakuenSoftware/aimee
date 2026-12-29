package delegates

import (
	"encoding/json"
	"strings"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestClassifyExitAllModes(t *testing.T) {
	cases := []struct {
		name     string
		req      ExitClassifyRequest
		wantMode string
		wantConf float64
		wantText string
	}{
		{
			name: "no-progress circuit breaker",
			req: ExitClassifyRequest{
				Version:   1,
				Role:      "execute",
				Turns:     18,
				ToolCalls: 28,
				Success:   false,
				HadWrites: 0,
				Error:     `no-progress circuit breaker tripped after 28 calls with "quotes" and \slash`,
			},
			wantMode: ExitModeNoProgress,
			wantConf: 0.95,
			wantText: "concrete defect hypothesis",
		},
		{
			name: "stall no writes high turns",
			req: ExitClassifyRequest{
				Version:           1,
				Role:              "code",
				Turns:             16,
				ToolCalls:         20,
				Success:           false,
				WriteEnforceFired: true,
				HadWrites:         0,
			},
			wantMode: ExitModeStallNoWrites,
			wantConf: 0.9,
			wantText: "zero writes",
		},
		{
			name: "stall slow writes",
			req: ExitClassifyRequest{
				Version:           1,
				Role:              "code",
				Turns:             12,
				ToolCalls:         15,
				Success:           false,
				WriteEnforceFired: true,
				HadWrites:         1,
			},
			wantMode: ExitModeStallSlowWrites,
			wantConf: 0.6,
			wantText: "slow to produce writes",
		},
		{
			name: "max turns exhausted without writes",
			req: ExitClassifyRequest{
				Version:       1,
				Role:          "execute",
				Turns:         30,
				ToolCalls:     40,
				MaxTurnsLimit: 30,
				Success:       false,
				HadWrites:     0,
				Error:         "turn budget exhausted",
			},
			wantMode: ExitModeMaxTurns,
			wantConf: 0.85,
			wantText: "max-turns limit",
		},
		{
			name: "drift preflight",
			req: ExitClassifyRequest{
				Version:   1,
				Role:      "code",
				Turns:     2,
				Success:   false,
				HadWrites: -1,
				Error:     "pre-flight drift detected",
			},
			wantMode: ExitModeDriftPreflight,
			wantConf: 0.6,
			wantText: "drifted",
		},
		{
			name: "drift branch",
			req: ExitClassifyRequest{
				Version:   1,
				Role:      "code",
				Turns:     3,
				Success:   false,
				HadWrites: -1,
				Error:     "branch drift on target file",
			},
			wantMode: ExitModeDriftBranch,
			wantConf: 0.6,
			wantText: "drifted",
		},
		{
			name: "cancelled",
			req: ExitClassifyRequest{
				Version:   1,
				Role:      "review",
				Turns:     5,
				Success:   false,
				HadWrites: -1,
				Error:     "context cancelled by watchdog",
			},
			wantMode: ExitModeCancelled,
			wantConf: 0.6,
			wantText: "cancelled",
		},
		{
			name: "opaque failure is unknown",
			req: ExitClassifyRequest{
				Version:   1,
				Role:      "execute",
				Turns:     2,
				ToolCalls: 1,
				Success:   false,
				HadWrites: -1,
				Error:     "opaque native execution failed",
			},
			wantMode: ExitModeUnknown,
			wantConf: 0.6,
			wantText: "opaque native execution failed",
		},
		{
			name: "success ungraded",
			req: ExitClassifyRequest{
				Version:   1,
				Role:      "code",
				Turns:     4,
				ToolCalls: 9,
				Success:   true,
				HadWrites: -1,
			},
			wantMode: ExitModeSuccess,
			wantConf: 0.6,
			wantText: "ungraded",
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			res := ClassifyExit(tc.req)
			if res.FailureMode != tc.wantMode {
				t.Fatalf("mode = %q, want %q", res.FailureMode, tc.wantMode)
			}
			if res.Confidence != tc.wantConf {
				t.Fatalf("confidence = %v, want %v", res.Confidence, tc.wantConf)
			}
			if !strings.Contains(res.Lesson, tc.wantText) {
				t.Fatalf("lesson %q does not contain %q", res.Lesson, tc.wantText)
			}
			var parsed map[string]any
			if err := json.Unmarshal([]byte(res.Evidence), &parsed); err != nil {
				t.Fatalf("evidence is invalid JSON: %v (raw=%q)", err, res.Evidence)
			}
			if parsed["verification"] != "ungraded" {
				t.Fatalf("verification = %v, want ungraded", parsed["verification"])
			}
			if tc.req.HadWrites < 0 && parsed["had_writes"] != nil {
				t.Fatalf("had_writes = %v, want nil when unknown", parsed["had_writes"])
			}
		})
	}
}

func TestHandleExitClassifyStageValidation(t *testing.T) {
	reqBytes, _ := json.Marshal(ExitClassifyRequest{
		Version:   1,
		Role:      "code",
		Turns:     5,
		ToolCalls: 12,
		Success:   false,
		HadWrites: -1,
		Error:     "error with \"quotes\"\nand newline",
	})
	reply, status := Handle(ring.ModuleInvocation{StageID: StageExitClassify}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status = %d, want OK", status)
	}
	var res ExitClassifyResult
	if err := json.Unmarshal(reply, &res); err != nil {
		t.Fatalf("decode reply: %v", err)
	}
	var ev map[string]any
	if err := json.Unmarshal([]byte(res.Evidence), &ev); err != nil {
		t.Fatalf("evidence is not valid JSON: %v", err)
	}
	if ev["error"] != "error with \"quotes\"\nand newline" {
		t.Fatalf("evidence error = %q", ev["error"])
	}

	if _, status := Handle(ring.ModuleInvocation{StageID: StageExitClassify}, []byte(`{"version":2}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("wrong version status = %d, want InvalidRequest", status)
	}
	if _, status := Handle(ring.ModuleInvocation{StageID: StageExitClassify}, []byte(`{"version":1,"turns":-1}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("negative turns status = %d, want InvalidRequest", status)
	}
}
