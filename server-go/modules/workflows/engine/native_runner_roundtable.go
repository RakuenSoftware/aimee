package engine

import (
	"context"
	"errors"
	"fmt"
	"strings"
	"time"

	"github.com/RakuenSoftware/aimee/server-go/modules/roundtable/panelwire"
	"github.com/RakuenSoftware/ouroboros-ring/go/ring"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/wfe"
	roundtablecfg "github.com/RakuenSoftware/aimee/server-go/modules/roundtable/panel"
)

type panelFinding = panelwire.Finding
type panelAlignment = panelwire.Alignment
type panelResponse struct {
	RunID                    string         `json:"run_id"`
	ArtifactHash             string         `json:"artifact_hash"`
	ArtifactStage            string         `json:"artifact_stage"`
	OriginalRequestAlignment panelAlignment `json:"original_request_alignment"`
	Verdict                  string         `json:"verdict"`
	Findings                 []panelFinding `json:"findings"`
}
type panelSeat struct {
	persona, selector, participant string
	ordinal                        int
}

// ensureRoundtableDeadlineFits avoids spending an expiring workflow window on
// a panel that cannot possibly reach its last configured phase. Analysis and
// discussion share one panel deadline; an enabled chairman receives a second.
// Returning DeadlineExceeded before dispatch lets the scheduler reopen the
// workflow with a fresh wall window instead of cancelling a billed chairman
// and rerunning the whole panel.
func ensureRoundtableDeadlineFits(ctx context.Context, panel roundtablecfg.Panel) error {
	deadline, ok := ctx.Deadline()
	if !ok || panel.DeadlineMS <= 0 {
		return nil
	}
	phases := int64(1)
	if panel.ChairmanEnabled {
		phases++
	}
	maxDuration := time.Duration(1<<63 - 1)
	maxDeadlineMS := int64(maxDuration/time.Millisecond) / phases
	if int64(panel.DeadlineMS) > maxDeadlineMS {
		return fmt.Errorf("roundtable deadline budget overflows duration: deadline_ms=%d phases=%d: %w",
			panel.DeadlineMS, phases, context.DeadlineExceeded)
	}
	required := time.Duration(int64(panel.DeadlineMS)*phases) * time.Millisecond
	reserve := required / 20
	if reserve > delegateDeadlineGraceReserve {
		reserve = delegateDeadlineGraceReserve
	}
	required += reserve
	remaining := time.Until(deadline)
	if remaining <= required {
		return fmt.Errorf("roundtable phases do not fit workflow wall budget: remaining=%s required=%s phases=%d: %w",
			remaining.Round(time.Millisecond), required, phases, context.DeadlineExceeded)
	}
	return nil
}

func (r *NativeRunner) roundtable(ctx context.Context, req StepRequest) (StepResult, error) {
	lenses := panelSeats(req.Node)
	if len(lenses) == 0 {
		// A saved roundtable owns its exact seats and personas. Workflow-local panel
		// metadata is only an optional lens/pin overlay; it must not be required to
		// enter the one shared roundtable route. The direct fallback consumes only
		// the first two lenses by contract.
		for _, persona := range []string{"original-request", "reviewer"} {
			lenses = append(lenses, panelSeat{persona: persona})
		}
	}
	lensNames := make([]string, 0, len(lenses))
	for _, lens := range lenses {
		lensNames = append(lensNames, lens.persona)
	}
	// Reviews are convened by the roundtable module over the bus. Without a
	// reviewer there is no path to one, so park rather than pass through: a
	// review that never happened must be visible as a park, not as a verdict.
	if r.reviews == nil {
		return StepResult{Status: StepPending, PauseReason: "panel_unreachable",
			Detail: "no roundtable reviewer configured; reviews run in the roundtable module over the event bus"}, nil
	}
	reviewed, ok := req.Inputs["src"]
	if !ok {
		return StepResult{}, errors.New("roundtable missing src input")
	}
	// The author looped back without changing the artifact, so a fresh panel
	// would reach the same verdict at full cost. Re-serve the existing findings
	// instead of paying for a re-review of identical bytes.
	if req.Feedback != nil && req.Feedback.ArtifactHash == reviewed.Hash && len(req.Feedback.Findings) > 0 {
		unchanged := *req.Feedback
		return StepResult{Status: StepChanges, Feedback: &unchanged,
			Detail: "artifact unchanged since the previous review; prior findings still apply"}, nil
	}
	workdir := req.WorkItem.Worktree
	if workdir == "" && req.WorkItem.Repo != "" {
		var err error
		workdir, _, err = r.worktrees.Ensure(ctx, req.WorkItem, req.WorkItem.ParentID == "")
		if err != nil {
			return StepResult{}, err
		}
	}
	req.WorkItem.Worktree = workdir

	// The saved panel is named, not resolved here: the module owns its preset
	// store, and resolving a second time in the control plane is how the two
	// sides previously ended up with different notions of the same panel.
	reviewInput := workflowRequest("", workflowOriginalTask(req.Proposal))
	if strings.TrimSpace(req.Proposal) == "" {
		reviewInput = workflowRequest("", workflowHostTask("Review the supplied artifact for correctness, completeness, security, and test quality."))
	}
	result, err := r.reviews.Review(ctx, roundtablecfg.ReviewRequest{
		Artifact:         string(reviewed.Content),
		Request:          reviewInput,
		ArtifactStage:    reviewed.Type,
		Roundtable:       paramString(req.Node, "roundtable", ""),
		Workdir:          workdir,
		RunID:            req.WorkItem.ID,
		Stage:            req.Node.ID,
		ExecutionVersion: req.WorkItem.UpdatedAt,
		ReplayOnly:       req.ReplayOnly,
		CostLimitUSD:     req.CostLimitUSD,
		Focus:            paramString(req.Node, "focus", ""),
		Lenses:           lensNames,
		Pins:             panelPins(req.Node),
	})
	if err != nil {
		// A lost replay is not a park: retrying reproduces the same absence, and
		// only the engine's reservation recovery can resolve it.
		if errors.Is(err, roundtablecfg.ErrReplayUnavailable) {
			return StepResult{CostUSD: result.CostUSD, CostUnknown: result.CostUnknown},
				fmt.Errorf("%w: %w", ErrDelegateReplayUnavailable, err)
		}
		// A review the panel rejects as invalid fails the step rather than
		// parking it. Parking exists for a runner that might come back; this
		// request will be refused identically every time, so retrying it just
		// resubmits the same rejection every few seconds until someone notices.
		// The panel logs which part it refused; the status is all that crosses
		// the wire.
		var status *ring.ModuleCallStatusError
		if errors.As(err, &status) && status.Status == ring.ModuleStatusInvalidRequest {
			return StepResult{Status: StepFailed, CostUSD: result.CostUSD,
				CostUnknown: result.CostUnknown,
				Detail:      "roundtable rejected the review request as invalid; see the module log for which part"}, nil
		}
		return StepResult{}, err
	}
	return roundtableStepResult(result, reviewed.Hash), nil
}

// roundtableStepResult maps the panel's own verdict onto a workflow step. The
// panel deliberately does not know about steps: it is a module process whose
// result crosses a process boundary, so it reports what the review concluded
// and the engine decides what that means for the run.
func roundtableStepResult(result roundtablecfg.RunResult, artifactHash string) StepResult {
	rt := result
	step := StepResult{CostUSD: result.CostUSD, CostUnknown: result.CostUnknown, Roundtable: &rt}
	switch result.Status {
	case roundtablecfg.StatusApproved:
		step.Status = StepAdvanced
		step.ArtifactType = "verdict"
		step.Artifact = "approved"
		step.ContentHash = artifactHash
		step.Feedback = result.Feedback
	case roundtablecfg.StatusChanges:
		step.Status = StepChanges
		step.Feedback = result.Feedback
	default:
		step.Status = StepPending
		step.PauseReason = result.PauseReason
		step.Detail = result.Detail
		if result.PauseReason == "request_unimplementable" {
			step.Feedback = result.Feedback
		}
	}
	return step
}

func panelFailureCategory(err error, transport bool) string {
	// Typed deadlines intentionally unwrap to context.DeadlineExceeded, so their
	// specific sentinels must stay ahead of the generic deadline branch.
	switch {
	case errors.Is(err, ErrDelegateCapacityDeadline):
		return "capacity_deadline"
	case errors.Is(err, context.DeadlineExceeded):
		return "deadline"
	case errors.Is(err, ErrDelegateReplayUnavailable):
		return "replay_unavailable"
	case errors.Is(err, ErrDelegateUnassignedExpired):
		return "unassigned_expired"
	case isCapacityBackpressure(err):
		return "capacity_backpressure"
	case errors.Is(err, ErrDelegateTerminal):
		return "delegate_terminal"
	case transport:
		return "delegate_error"
	default:
		return "malformed_after_repair"
	}
}

func panelSeats(node wfe.Node) []panelSeat {
	panel, _ := node.Params["panel"].(map[string]any)
	if panel == nil {
		return nil
	}
	required := stringSlice(panel["required"])
	eligible := stringSlice(panel["eligible"])
	pins := stringMap(panel["pins"])
	var out []panelSeat
	for _, p := range required {
		selector := pins[p]
		out = append(out, panelSeat{persona: p, selector: selector})
	}
	for _, p := range eligible {
		selector := pins[p]
		out = append(out, panelSeat{persona: p, selector: selector})
	}
	return out
}

func panelPins(node wfe.Node) map[string]string {
	panel, _ := node.Params["panel"].(map[string]any)
	if panel == nil {
		return nil
	}
	return stringMap(panel["pins"])
}

func stringMap(value any) map[string]string {
	out := map[string]string{}
	mapping, _ := value.(map[string]any)
	for key, raw := range mapping {
		if text, ok := raw.(string); ok {
			out[key] = text
		}
	}
	return out
}

func malformedReview(hash, persona string, err error, cost float64) StepResult {
	feedback := &wfe.ReviewFeedback{SchemaVersion: 1, ArtifactHash: hash, Findings: []wfe.Finding{{
		ID: "malformed-review", Persona: persona, Severity: "blocking",
		Summary: "reviewer returned an invalid structured response", Recommendation: err.Error(),
	}}}
	return StepResult{Status: StepChanges, Feedback: feedback, Detail: err.Error(), CostUSD: cost}
}

// RoundtableReviewer convenes one review. Narrow on purpose: the runner depends
// on the capability, not on whatever transport reaches it.
type RoundtableReviewer interface {
	Review(context.Context, roundtablecfg.ReviewRequest) (roundtablecfg.RunResult, error)
}

func (r *NativeRunner) SetRoundtableReviewer(reviewer RoundtableReviewer) { r.reviews = reviewer }

// extractJSONObject returns the exact bytes of the first parseable top-level
// JSON object. Candidate spans are disjoint and the scan index is monotonic, so
// every byte is scanned once and passed to json.Unmarshal at most once.
func extractJSONObject(text string) ([]byte, error) {
	return panelwire.ExtractJSONObject(text)
}
