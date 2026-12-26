package engine

import (
	"context"
	"errors"
	"fmt"
	"strings"
	"time"

	canonical "github.com/RakuenSoftware/aimee/server-go/ir"
)

// DelegateLimitError names both time bounds that could have stopped a delegate,
// and how long it actually ran. Two independent limits bound one dispatch -- the
// stage wall cap and the delegate's own tool-loop budget -- and a bare "context
// deadline exceeded" says neither which one fired nor what the other one was, so
// a conflicting pair could not be diagnosed from the event log at all.
//
// The Go delegates producer reports its execution bound, elapsed time, and
// typed stop reason. This wrapper adds the caller-owned stage wall bound once,
// using the same formatting path for direct and grouped dispatch.
type DelegateLimitError struct {
	Err error
	// FiringBound is stage_wall, turn_cap, execution_deadline, or cancelled.
	// It is empty only for legacy callers that construct this type directly.
	FiringBound string
	// StageWallRemaining is the stage wall budget this dispatch was given.
	StageWallRemaining time.Duration
	// ToolLoopCap is the tool-loop budget actually handed to the delegate, after
	// applyDelegateDeadlineCap bounded it by the stage's remaining wall.
	ToolLoopCap   time.Duration
	MaxTurns      int
	ObservedTurns int
	// Elapsed is how long the dispatch ran before it failed.
	Elapsed time.Duration
	Detail  string
}

func (e *DelegateLimitError) Error() string {
	message := fmt.Sprintf("%s (stage_wall_remaining=%s delegate_tool_loop_cap=%s elapsed=%s",
		e.Err, boundOrUnset(e.StageWallRemaining), boundOrUnset(e.ToolLoopCap),
		e.Elapsed.Round(time.Millisecond))
	if e.FiringBound != "" {
		message += " firing_bound=" + e.FiringBound
	}
	if e.MaxTurns > 0 {
		message += fmt.Sprintf(" max_turns=%d observed_turns=%d", e.MaxTurns, e.ObservedTurns)
	}
	if e.Detail != "" {
		message += " detail=" + safeDiagnostic(e.Detail)
	}
	return message + ")"
}

// Exactly zero means the bound was never set — no deadline on the context, or no
// tool-loop cap applied — which is a different fact from a bound of zero length.
// Printing "0s" for it invites the misreading this error exists to prevent: that
// the limit was reached instantly.
//
// A NEGATIVE value is a third, distinct fact. StageWallRemaining comes from
// time.Until(deadline), which goes negative once the deadline has passed and is
// not clamped, so a non-positive test would report the one case where the limit
// provably WAS reached as though no limit existed — the same inversion, pointing
// the other way. Negatives are rendered as themselves.
func boundOrUnset(d time.Duration) string {
	if d == 0 {
		return "unset"
	}
	return d.Round(time.Millisecond).String()
}

func (e *DelegateLimitError) Unwrap() error { return e.Err }

func decorateDelegateLimitError(err error, stageWallRemaining time.Duration,
	request DelegateRequest, callerElapsed time.Duration) error {
	if err == nil {
		return nil
	}
	toolLoopCap := time.Duration(request.ToolLoopTimeoutMSCap) * time.Millisecond
	var execution *DelegateExecutionError
	if errors.As(err, &execution) && execution.Termination != nil {
		termination := execution.Termination
		elapsed := time.Duration(termination.ElapsedMS) * time.Millisecond
		if elapsed <= 0 {
			elapsed = callerElapsed
		}
		if termination.ExecutionTimeoutMS > 0 {
			toolLoopCap = time.Duration(termination.ExecutionTimeoutMS) * time.Millisecond
		}
		return &DelegateLimitError{
			Err: err, FiringBound: termination.Kind, StageWallRemaining: stageWallRemaining,
			ToolLoopCap: toolLoopCap, MaxTurns: termination.MaxTurns,
			ObservedTurns: termination.ObservedTurns, Elapsed: elapsed, Detail: termination.Detail,
		}
	}
	if errors.Is(err, context.DeadlineExceeded) {
		return &DelegateLimitError{
			Err: err, FiringBound: "stage_wall", StageWallRemaining: stageWallRemaining,
			ToolLoopCap: toolLoopCap, Elapsed: callerElapsed,
		}
	}
	return err
}

func (r *NativeRunner) delegate(ctx context.Context, step StepRequest, request DelegateRequest) (DelegateResult, error) {
	if err := applyDelegateDeadlineCap(ctx, &request); err != nil {
		return DelegateResult{}, err
	}
	request.WorkItemID = step.WorkItem.ID
	request.Stage = step.Node.ID
	request.ExecutionVersion = step.WorkItem.UpdatedAt
	request.MaxCostUSD = step.CostLimitUSD
	request.ReplayOnly = step.ReplayOnly
	stageWallRemaining := time.Duration(0)
	if deadline, ok := ctx.Deadline(); ok {
		stageWallRemaining = time.Until(deadline)
	}
	started := time.Now()
	result, err := r.agents.Delegate(ctx, request)
	if err == nil {
		_, err = result.SemanticText()
	}
	return result, decorateDelegateLimitError(err, stageWallRemaining, request, time.Since(started))
}

func (r *NativeRunner) delegateGroup(ctx context.Context, step StepRequest, requests []DelegateRequest) []DelegateGroupResult {
	if len(requests) == 0 {
		return nil
	}
	stageWallRemaining := time.Duration(0)
	if deadline, ok := ctx.Deadline(); ok {
		stageWallRemaining = time.Until(deadline)
	}
	for i := range requests {
		if err := applyDelegateDeadlineCap(ctx, &requests[i]); err != nil {
			out := make([]DelegateGroupResult, len(requests))
			for j := range out {
				out[j].Err = err
			}
			return out
		}
		requests[i].WorkItemID = step.WorkItem.ID
		requests[i].Stage = step.Node.ID
		requests[i].ExecutionVersion = step.WorkItem.UpdatedAt
		requests[i].ReplayOnly = step.ReplayOnly
		if step.CostLimitUSD > 0 {
			// Group calls execute concurrently, so their individual ceilings must
			// sum to no more than the step reservation.
			requests[i].MaxCostUSD = step.CostLimitUSD / float64(len(requests))
		}
	}
	if group, ok := r.agents.(DelegateGroupClient); ok {
		started := time.Now()
		out := group.DelegateGroup(ctx, requests)
		elapsed := time.Since(started)
		for i := range out {
			if i < len(requests) {
				out[i].Err = decorateDelegateLimitError(out[i].Err, stageWallRemaining,
					requests[i], elapsed)
			}
		}
		return out
	}
	// Roundtable never reconstructs grouped delegation or participant identity.
	// A resource plane without the generic group contract is unavailable to it.
	out := make([]DelegateGroupResult, len(requests))
	for i := range requests {
		out[i].Err = errors.New("delegate service does not support grouped delegation")
	}
	return out
}

// applyDelegateDeadlineCap converts the enclosing stage deadline into a
// resource-plane tool-loop cap. Write delegates leave enough time for the
// mandatory repository verifier; read-only delegates only need cancellation
// and lifecycle-transition slack. The cap can only reduce the agent's own
// configured loop budget.
func applyDelegateDeadlineCap(ctx context.Context, request *DelegateRequest) error {
	deadline, ok := ctx.Deadline()
	if !ok {
		return nil
	}
	remaining := time.Until(deadline)
	reserve := remaining / 20
	if reserve > delegateDeadlineGraceReserve {
		reserve = delegateDeadlineGraceReserve
	}
	if request.Role == "code" && request.Tools {
		reserve = delegateWriteVerifyReserve
		if remaining < reserve+delegateWriteMinRunBudget {
			return fmt.Errorf("delegate stage wall budget exhausted: remaining=%s reserve=%s minimum_run=%s: %w",
				remaining.Round(time.Millisecond), reserve, delegateWriteMinRunBudget,
				context.DeadlineExceeded)
		}
	}
	capMillis := (remaining - reserve).Milliseconds()
	maxInt := int64(^uint(0) >> 1)
	if capMillis > maxInt {
		capMillis = maxInt
	}
	if capMillis < 1 {
		capMillis = 1
	}
	capValue := int(capMillis)
	if request.ToolLoopTimeoutMSCap <= 0 || request.ToolLoopTimeoutMSCap > capValue {
		request.ToolLoopTimeoutMSCap = capValue
	}
	return nil
}

// request and exact branch diff that the acceptance gate reviewed. A branch
// name alone invites the delegate to mine unrelated history for undocumented
// changes and expand the final PR after acceptance.
func documentDelegateInput(ctx context.Context, req StepRequest, workdir, persona string) (*canonical.Request, error) {
	acceptedDiff, err := frozenWorktreeDiff(ctx, req.WorkItem, workdir)
	if err != nil {
		return nil, err
	}
	procedure := "Document only the accepted implementation of the original request below. " +
		"Do not infer work from unrelated repository history or document pre-existing changes. " +
		"Update appropriate user or developer documentation and inline comments only when the " +
		"accepted implementation needs it; if its documentation is already complete, leave the " +
		"worktree unchanged."
	return workflowRequest(persona, workflowHostTask(procedure),
		workflowOriginalTask("\n\nORIGINAL REQUEST:\n"+req.Proposal),
		workflowToolEvidence("\n\nACCEPTED IMPLEMENTATION DIFF:\n"+acceptedDiff)), nil
}

// The shared write-role guard reports a successful no-op as a partial result so
// ordinary implementation steps cannot silently advance without producing work.
// Documentation is different: its prompt explicitly requires an unchanged tree
// when the accepted implementation is already documented. Recognize only the
// guard's stable diagnostics; unrelated partial results remain failures.
func delegatePartialIsNoChange(response string) bool {
	return strings.Contains(response, "result treated as incomplete") &&
		(strings.Contains(response, "no owned files changed") ||
			strings.Contains(response, "no file changes detected"))
}

// implementationPartialIsSatisfiedNoChange distinguishes an explicit
// completion report from a delegate that merely failed to edit anything. The
// implementation prompt requires this exact claim when sibling/base work
// already satisfies the packet; mechanical verification still runs before the
// unchanged HEAD can advance. Other partial no-change results remain failures.
func implementationPartialIsSatisfiedNoChange(response string) bool {
	return delegatePartialIsNoChange(response) &&
		strings.Contains(strings.ToLower(response), "task already complete")
}

func retryDetailForPrompt(detail string) string {
	detail = strings.TrimSpace(safeDiagnostic(detail))
	const maxRunes = 24_000
	runes := []rune(detail)
	if len(runes) <= maxRunes {
		return detail
	}
	const headRunes = 8_000
	return string(runes[:headRunes]) + "\n...[retry diagnostic truncated]...\n" + string(runes[len(runes)-(maxRunes-headRunes):])
}

func implementationDelegatePrompt() string {
	return "Implement the complete approved task in this worktree, run the repository verification, fix failures, and leave the accepted changes in the worktree. " +
		"If the current branch already fully satisfies the task (including work merged by a sibling), leave the worktree unchanged and report that it is complete; do not manufacture cosmetic changes."
}

// delegateText projects only admitted successful canonical content. The caller
// has already propagated admission failure; there is no display-string fallback.
func delegateText(result DelegateResult) string {
	text, _ := result.SemanticText()
	return text
}
