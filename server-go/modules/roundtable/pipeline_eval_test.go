package roundtable

import (
	"encoding/json"
	"testing"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

func baseValidEnvelope() PipelineEnvelope {
	return PipelineEnvelope{
		Present:       true,
		ParseOK:       true,
		Converged:     true,
		ItemsRound:    2,
		ArtifactRound: 2,
		BestRound:     2,
		RoundsRun:     2,
		CostUSD:       0.10,
		CostKnown:     true,
	}
}

func TestPipelineEvalParity(t *testing.T) {
	env := baseValidEnvelope()
	if !EnvelopeValid(env) {
		t.Fatalf("expected valid baseline envelope")
	}

	// Provenance mismatch invalidates envelope.
	badProv := env
	badProv.ArtifactRound = 3
	if EnvelopeValid(badProv) {
		t.Fatalf("expected round mismatch to invalidate envelope")
	}

	// Draft requires artifact_present.
	draft := PipelineEnvelope{Present: true, ParseOK: true, IsDraft: true}
	if EnvelopeValid(draft) {
		t.Fatalf("expected draft without artifact to be invalid")
	}
	draft.ArtifactPresent = true
	if !EnvelopeValid(draft) {
		t.Fatalf("expected draft with artifact to be valid")
	}

	// Done-bars
	if got := EvalDoneBar("zero_blocking", env, 0); got != "met" {
		t.Fatalf("zero_blocking: got %q", got)
	}
	withSug := env
	withSug.SuggestionCount = 1
	if got := EvalDoneBar("zero_blocking_and_suggestions", withSug, 0); got != "blocked" {
		t.Fatalf("suggestions bar: got %q", got)
	}
	withQ := env
	withQ.AnsweredCount = 3
	if got := EvalDoneBar("zero_blocking_and_questions_answered", withQ, 3); got != "met" {
		t.Fatalf("questions bar met: got %q", got)
	}
	if got := EvalDoneBar("zero_blocking_and_questions_answered", withQ, 17); got != "invalid" {
		t.Fatalf("questions overflow: got %q", got)
	}

	// Loop decisions: pass, revise, retry, escalate on cost/pass caps
	cfg := PipelineLoopConfig{
		DoneBar:            "zero_blocking",
		MaxPasses:          3,
		MaxAttemptsPerPass: 2,
		MaxPhaseCostUSD:    1.0,
		MaxTotalCostUSD:    5.0,
		CheckerFailureMode: "degrade",
	}
	st := PipelineLoopState{PassNo: 1, AttemptNo: 1, PhaseCostUSD: 0.2, TotalCostUSD: 0.5}
	if got := DecideLoop(cfg, st, env); got != "pass" {
		t.Fatalf("pass: got %q", got)
	}

	blocked := env
	blocked.BlockingCount = 1
	if got := DecideLoop(cfg, st, blocked); got != "revise" {
		t.Fatalf("revise: got %q", got)
	}

	atCap := st
	atCap.PassNo = 3
	if got := DecideLoop(cfg, atCap, blocked); got != "escalate" {
		t.Fatalf("pass cap: got %q", got)
	}

	atCost := st
	atCost.TotalCostUSD = 5.0
	if got := DecideLoop(cfg, atCost, blocked); got != "escalate" {
		t.Fatalf("cost cap: got %q", got)
	}

	infra := PipelineEnvelope{Present: false}
	if got := DecideLoop(cfg, st, infra); got != "retry" {
		t.Fatalf("infra retry: got %q", got)
	}
	exhausted := st
	exhausted.AttemptNo = 2
	if got := DecideLoop(cfg, exhausted, infra); got != "escalate" {
		t.Fatalf("infra exhausted: got %q", got)
	}
}

func TestHandlePipelineEvalStageRoundtrip(t *testing.T) {
	inv := ring.ModuleInvocation{StageID: StagePipelineEval}
	reqBytes, _ := json.Marshal(PipelineEvalRequest{
		Version:  1,
		Op:       "loop_decide",
		Config:   PipelineLoopConfig{DoneBar: "zero_blocking", MaxPasses: 2, MaxAttemptsPerPass: 2},
		State:    PipelineLoopState{PassNo: 1, AttemptNo: 1},
		Envelope: baseValidEnvelope(),
	})
	raw, status := Handle(inv, reqBytes)
	if status != ring.ModuleStatusOK {
		t.Fatalf("status=%v, want OK", status)
	}
	var resp PipelineEvalResponse
	if err := json.Unmarshal(raw, &resp); err != nil || !resp.EnvelopeValid || resp.Action != "pass" {
		t.Fatalf("got %+v err=%v", resp, err)
	}
	if _, status := Handle(inv, []byte(`{"version":2,"op":"loop_decide"}`)); status != ring.ModuleStatusInvalidRequest {
		t.Fatalf("bad version: got %v", status)
	}
	cancelled := ring.ModuleInvocation{StageID: StagePipelineEval, DeadlineNS: 1}
	if _, status := Handle(cancelled, reqBytes); status != ring.ModuleStatusCancelled {
		t.Fatalf("cancelled: got %v", status)
	}
}
