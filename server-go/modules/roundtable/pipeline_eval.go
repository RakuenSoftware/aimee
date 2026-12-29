package roundtable

import (
	"encoding/json"

	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
)

const (
	EventPipelineEval uint32 = 9476
	StagePipelineEval uint32 = 4

	maxBriefQuestions = 16
)

// PipelineEnvelope mirrors rtp_envelope_t from roundtable_pipeline_eval.h.
type PipelineEnvelope struct {
	Present          bool    `json:"present"`
	ParseOK          bool    `json:"parse_ok"`
	HasError         bool    `json:"has_error"`
	LostResult       bool    `json:"lost_result"`
	IsDraft          bool    `json:"is_draft"`
	ArtifactPresent  bool    `json:"artifact_present"`
	Converged        bool    `json:"converged"`
	Degraded         bool    `json:"degraded"`
	Truncated        bool    `json:"truncated"`
	ItemsTruncated   bool    `json:"items_truncated"`
	CostCapped       bool    `json:"cost_capped"`
	DeadlineHit      bool    `json:"deadline_hit"`
	Cancelled        bool    `json:"cancelled"`
	ItemCount        int     `json:"item_count"`
	BlockingCount    int     `json:"blocking_count"`
	SuggestionCount  int     `json:"suggestion_count"`
	NitCount         int     `json:"nit_count"`
	AnsweredCount    int     `json:"answered_count"`
	CoverageGapCount int     `json:"coverage_gap_count"`
	ItemsRound       int     `json:"items_round"`
	ArtifactRound    int     `json:"artifact_round"`
	BestRound        int     `json:"best_round"`
	RoundsRun        int     `json:"rounds_run"`
	CostUSD          float64 `json:"cost_usd"`
	CostKnown        bool    `json:"cost_known"`
}

// PipelineLoopConfig mirrors rtp_loop_cfg_t.
type PipelineLoopConfig struct {
	DoneBar            string  `json:"done_bar"`
	MaxPasses          int     `json:"max_passes"`
	MaxAttemptsPerPass int     `json:"max_attempts_per_pass"`
	MaxPhaseCostUSD    float64 `json:"max_phase_cost_usd"`
	MaxTotalCostUSD    float64 `json:"max_total_cost_usd"`
	CheckerFailureMode string  `json:"checker_failure_mode"` // degrade | fail_closed | fail_open
}

// PipelineLoopState mirrors rtp_loop_state_t.
type PipelineLoopState struct {
	PassNo                int     `json:"pass_no"`
	AttemptNo             int     `json:"attempt_no"`
	PhaseCostUSD          float64 `json:"phase_cost_usd"`
	TotalCostUSD          float64 `json:"total_cost_usd"`
	AcceptedQuestionCount int     `json:"accepted_question_count"`
}

// PipelineEvalRequest is the JSON wire request for StagePipelineEval.
type PipelineEvalRequest struct {
	Version  uint32             `json:"version"`
	Op       string             `json:"op"` // "loop_decide" | "envelope_valid" | "donebar_eval"
	Config   PipelineLoopConfig `json:"config"`
	State    PipelineLoopState  `json:"state"`
	Envelope PipelineEnvelope   `json:"envelope"`
}

// PipelineEvalResponse is the JSON wire response for StagePipelineEval.
type PipelineEvalResponse struct {
	Version       uint32 `json:"version"`
	EnvelopeValid bool   `json:"envelope_valid"`
	DoneBar       string `json:"done_bar,omitempty"` // "met" | "blocked" | "invalid"
	Action        string `json:"action,omitempty"`   // "pass" | "revise" | "retry" | "escalate"
}

// EnvelopeValid is the canonical validity predicate for a captured roundtable
// child run envelope.
func EnvelopeValid(e PipelineEnvelope) bool {
	if !e.Present || !e.ParseOK || e.HasError || e.LostResult {
		return false
	}
	if e.Truncated || e.ItemsTruncated || e.Degraded || e.CostCapped || e.DeadlineHit || e.Cancelled {
		return false
	}
	if e.IsDraft {
		return e.ArtifactPresent
	}
	if e.ItemsRound > 0 && e.ArtifactRound > 0 && e.ItemsRound != e.ArtifactRound {
		return false
	}
	return true
}

func envelopeIsInfraFault(e PipelineEnvelope) bool {
	return !e.Present || !e.ParseOK || e.HasError || e.LostResult
}

// EvalDoneBar evaluates the configured done-bar against a captured envelope.
func EvalDoneBar(doneBar string, e PipelineEnvelope, acceptedQuestions int) string {
	if !EnvelopeValid(e) {
		return "invalid"
	}
	if !e.Converged || e.BlockingCount > 0 {
		return "blocked"
	}
	switch doneBar {
	case "zero_blocking_and_suggestions":
		if e.SuggestionCount > 0 {
			return "blocked"
		}
	case "zero_blocking_and_questions_answered":
		if acceptedQuestions > maxBriefQuestions {
			return "invalid"
		}
		if e.AnsweredCount < acceptedQuestions || e.CoverageGapCount > 0 {
			return "blocked"
		}
	}
	return "met"
}

// DecideChecker maps a typed checker verdict through the configured failure policy.
func DecideChecker(failureMode, verdict string) string {
	switch verdict {
	case "approved":
		return "pass"
	case "rejected":
		return "revise"
	}
	switch failureMode {
	case "fail_open":
		return "pass"
	case "fail_closed":
		return "revise"
	default:
		return "escalate"
	}
}

// DecideLoop chooses the next outer-loop action (pass/revise/retry/escalate)
// while ensuring pass/cost caps escalate rather than auto-passing unfinished work.
func DecideLoop(cfg PipelineLoopConfig, st PipelineLoopState, e PipelineEnvelope) string {
	maxAttempts := cfg.MaxAttemptsPerPass
	if maxAttempts <= 0 {
		maxAttempts = 2
	}
	if !EnvelopeValid(e) {
		if envelopeIsInfraFault(e) {
			if st.AttemptNo < maxAttempts {
				return "retry"
			}
			return DecideChecker(cfg.CheckerFailureMode, "error")
		}
		return DecideChecker(cfg.CheckerFailureMode, "skipped")
	}

	doneBar := cfg.DoneBar
	if doneBar == "" {
		doneBar = "zero_blocking"
	}
	switch EvalDoneBar(doneBar, e, st.AcceptedQuestionCount) {
	case "met":
		return "pass"
	case "invalid":
		return "escalate"
	}

	if cfg.MaxPasses > 0 && st.PassNo >= cfg.MaxPasses {
		return "escalate"
	}
	if cfg.MaxPhaseCostUSD > 0 && st.PhaseCostUSD >= cfg.MaxPhaseCostUSD {
		return "escalate"
	}
	if cfg.MaxTotalCostUSD > 0 && st.TotalCostUSD >= cfg.MaxTotalCostUSD {
		return "escalate"
	}
	return "revise"
}

func handlePipelineEval(invocation ring.ModuleInvocation, request []byte) ([]byte, ring.ModuleStatus) {
	if invocation.Cancelled() {
		return nil, ring.ModuleStatusCancelled
	}
	var req PipelineEvalRequest
	if err := json.Unmarshal(request, &req); err != nil || req.Version != 1 {
		return nil, ring.ModuleStatusInvalidRequest
	}
	valid := EnvelopeValid(req.Envelope)
	resp := PipelineEvalResponse{
		Version:       1,
		EnvelopeValid: valid,
	}
	switch req.Op {
	case "envelope_valid":
	case "donebar_eval":
		resp.DoneBar = EvalDoneBar(req.Config.DoneBar, req.Envelope, req.State.AcceptedQuestionCount)
	case "loop_decide":
		resp.DoneBar = EvalDoneBar(req.Config.DoneBar, req.Envelope, req.State.AcceptedQuestionCount)
		resp.Action = DecideLoop(req.Config, req.State, req.Envelope)
	default:
		return nil, ring.ModuleStatusInvalidRequest
	}
	encoded, err := json.Marshal(resp)
	if err != nil || uint32(len(encoded)) > ring.ModuleMessageMaxBody {
		return nil, ring.ModuleStatusInternal
	}
	return encoded, ring.ModuleStatusOK
}
