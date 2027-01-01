package roundtable

import (
	"context"
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/aimee/server-go/modules/roundtable/panel"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func TestParseCaptureEnvelopeEmptyAndMalformed(t *testing.T) {
	empty := ParseCaptureEnvelope("", false)
	if empty.Present || empty.ParseOK || empty.IsDraft {
		t.Fatalf("empty = %+v, want present=false parse_ok=false is_draft=false", empty)
	}
	if got := fnv1a64Hex(""); got != "14650fb0739d0383" {
		t.Fatalf("fnv1a64Hex(\"\") = %q, want 14650fb0739d0383", got)
	}

	malformed := ParseCaptureEnvelope("{not json", true)
	if !malformed.Present || malformed.ParseOK || !malformed.IsDraft {
		t.Fatalf("malformed = %+v, want present=true parse_ok=false is_draft=true", malformed)
	}

	nonObj := ParseCaptureEnvelope(`[1,2,3]`, false)
	if !nonObj.Present || nonObj.ParseOK {
		t.Fatalf("nonObj = %+v, want present=true parse_ok=false", nonObj)
	}

	nullJSON := ParseCaptureEnvelope(`null`, false)
	if !nullJSON.Present || nullJSON.ParseOK {
		t.Fatalf("nullJSON = %+v, want present=true parse_ok=false", nullJSON)
	}
}

func TestParseCaptureEnvelopeFullPayload(t *testing.T) {
	payload := `{
		"artifact": "# Proposal",
		"converged": true,
		"degraded": false,
		"truncated": false,
		"items_truncated": true,
		"cost_capped": false,
		"deadline_hit": false,
		"cancelled": false,
		"items_round": 2,
		"artifact_round": 2,
		"best_round": 2,
		"rounds_run": 3,
		"cost_usd": 0.42,
		"items": [
			{"severity": "blocking"},
			{"severity": "suggestion"},
			{"severity": "suggestion"},
			{"severity": "nit"},
			{"severity": "other"},
			"not-an-object"
		],
		"answered_questions": [
			{"answered": true},
			{"answered": false},
			{"answered": true}
		],
		"coverage_gaps": ["gap1", "gap2"]
	}`
	env := ParseCaptureEnvelope(payload, false)
	if !env.Present || !env.ParseOK || env.HasError || !env.ArtifactPresent || !env.Converged || !env.ItemsTruncated {
		t.Fatalf("unexpected flags: %+v", env)
	}
	if env.ItemsRound != 2 || env.ArtifactRound != 2 || env.BestRound != 2 || env.RoundsRun != 3 {
		t.Fatalf("unexpected rounds: %+v", env)
	}
	if !env.CostKnown || env.CostUSD != 0.42 {
		t.Fatalf("unexpected cost: known=%v usd=%v", env.CostKnown, env.CostUSD)
	}
	if env.ItemCount != 6 || env.BlockingCount != 1 || env.SuggestionCount != 2 || env.NitCount != 3 {
		t.Fatalf("unexpected item counts: %+v", env)
	}
	if env.AnsweredCount != 2 || env.CoverageGapCount != 2 {
		t.Fatalf("unexpected question/gap counts: %+v", env)
	}
}

func TestHandleCaptureParseWireAndNewHandlerDispatch(t *testing.T) {
	reqBytes, err := json.Marshal(CaptureParseRequest{
		Version:    1,
		ResultJSON: `{"artifact":"ok","converged":true,"error":null}`,
		IsDraft:    true,
	})
	if err != nil {
		t.Fatal(err)
	}

	respBytes, status := Handle(ring.ModuleInvocation{StageID: StageCaptureParse}, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("Handle status = %v, want OK", status)
	}
	var resp CaptureParseResponse
	if err := json.Unmarshal(respBytes, &resp); err != nil {
		t.Fatalf("unmarshal response: %v", err)
	}
	if resp.Version != 1 || !resp.Envelope.Present || !resp.Envelope.ParseOK || !resp.Envelope.HasError || !resp.Envelope.IsDraft || !resp.Envelope.ArtifactPresent {
		t.Fatalf("unexpected response: %+v", resp)
	}
	if len(resp.ResultHash) != 16 {
		t.Fatalf("result_hash len = %d, want 16 (%q)", len(resp.ResultHash), resp.ResultHash)
	}

	// Invalid version must fail closed.
	if _, status := Handle(ring.ModuleInvocation{StageID: StageCaptureParse}, []byte(`{"version":2}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version status = %v, want InvalidRequest", status)
	}

	// Cancelled invocation must return Cancelled.
	if _, status := Handle(ring.ModuleInvocation{StageID: StageCaptureParse, DeadlineNS: 1}, reqBytes); status != ring.ModuleStatusCancelled {
		t.Fatalf("cancelled status = %v, want Cancelled", status)
	}

	// NewHandler must forward pure stages (including CaptureParse, PipelineEval,
	// PresetValidate) to Handle even when a Reviewer is attached.
	h := NewHandler(stubCaptureReviewer{})
	if _, status := h(ring.ModuleInvocation{StageID: StageCaptureParse}, reqBytes); status != ring.ModuleStatusOK {
		t.Fatalf("NewHandler(StageCaptureParse) status = %v, want OK", status)
	}
}

type stubCaptureReviewer struct{}

func (stubCaptureReviewer) Review(context.Context, panel.ReviewRequest) (panel.RunResult, error) {
	return panel.RunResult{}, nil
}
