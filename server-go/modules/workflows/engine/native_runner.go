package engine

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os/exec"
	"sort"
	"strings"
	"time"

	canonical "github.com/RakuenSoftware/aimee/server-go/ir"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/wfe"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/workflowstore"
)

type NativeRunner struct {
	db        *workflowstore.Store
	worktrees *WorktreeManager
	agents    AgentClient
	verifier  Verifier
	artifacts *wfe.ArtifactStore
	workflows *wfe.Registry
	forge     Forge
	// reviews convenes a roundtable. The runner does not host a panel: the
	// module does, over the bus, so this is the whole of the runner's coupling
	// to reviewing.
	reviews RoundtableReviewer
}

const (
	roundtableDelegateRole        = "review"
	roundtableDelegateMaxTurnsCap = 24
	delegateDeadlineGraceReserve  = 5 * time.Second
	delegateWriteVerifyReserve    = 5 * time.Minute
	// Keep the Go admission boundary aligned with AGENT_LOOP_MIN_CALL_MS in
	// agent_types.h. Dispatching a write delegate with less than one viable
	// model-call window only creates a zero-call failed job before the C runtime
	// reports that its tool-loop budget is exhausted.
	delegateWriteMinRunBudget = time.Minute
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

func NewNativeRunner(db *workflowstore.Store, worktrees *WorktreeManager, agents AgentClient, verifier Verifier, artifacts *wfe.ArtifactStore, workflows *wfe.Registry, forge Forge) (*NativeRunner, error) {
	if db == nil || worktrees == nil || agents == nil || artifacts == nil || workflows == nil {
		return nil, errors.New("DB1, worktrees, agent client, artifacts, and workflow registry are required")
	}
	if verifier == nil {
		verifier = CommandVerifier{}
	}
	if forge == nil {
		forge = unavailableForge{}
	}
	return &NativeRunner{db: db, worktrees: worktrees, agents: agents, verifier: verifier, artifacts: artifacts, workflows: workflows, forge: forge}, nil
}

func (r *NativeRunner) Run(ctx context.Context, req StepRequest) (StepResult, error) {
	if req.WorkItem.ParentID != "" {
		result, blocked, err := r.packetDependencyGate(ctx, req.WorkItem)
		if err != nil {
			return StepResult{}, err
		}
		if blocked {
			return result, nil
		}
	}
	switch req.Node.Block {
	case "trigger.watch-dir", "author.proposal":
		return StepResult{Status: StepAdvanced, ArtifactType: "proposal", Artifact: req.Proposal}, nil
	case "author.plan":
		return r.author(ctx, req, "plan")
	case "understand":
		return r.structured(ctx, req, "intent")
	case "split":
		return r.structured(ctx, req, "packets")
	case "branch.open":
		return r.branchOpen(ctx, req)
	case "implement":
		return r.mutate(ctx, req, false)
	case "document":
		return r.mutate(ctx, req, true)
	case "freeze":
		return r.freeze(ctx, req)
	case "gate.roundtable":
		return r.roundtable(ctx, req)
	case "review":
		return r.review(ctx, req)
	case "gate.human":
		return StepResult{Status: StepPending, PauseReason: "human_gate", Detail: paramString(req.Node, "policy", "approval required")}, nil
	case "gate.deliver":
		return StepResult{Status: StepAdvanced, ArtifactType: "none", Artifact: "delivered"}, nil
	case "check.mergeable":
		return r.checkMergeable(ctx, req)
	case "foreach.workflow":
		return r.foreach(ctx, req)
	case "pr.open":
		return r.prOpen(ctx, req)
	case "gate.ci":
		return r.gateCI(ctx, req)
	case "merge":
		return r.merge(ctx, req)
	case "source.archive":
		return r.archive(ctx, req)
	default:
		block := req.Block
		if block.Name == "" || !block.Custom {
			return StepResult{}, fmt.Errorf("native Go runner does not implement block %q", req.Node.Block)
		}
		return r.custom(ctx, req, block)
	}
}

type workflowPacket struct {
	PacketID     string   `json:"packet_id"`
	Dependencies []string `json:"dependencies"`
}

// packetDependencyGate keeps a generated slice at its current stage until every
// dependency in the approved packet plan has actually reached accepted. Packet
// order and the per-workflow concurrency limit are scheduling policy, not a
// dependency contract: a parked predecessor must never make the next slice
// runnable merely because it released an execution slot.
func (r *NativeRunner) packetDependencyGate(ctx context.Context, item workflowstore.WorkItem) (StepResult, bool, error) {
	content, err := r.artifacts.Proposal(item.ID)
	if err != nil {
		return StepResult{}, false, fmt.Errorf("load slice packet: %w", err)
	}
	var packet workflowPacket
	if err := json.Unmarshal(content, &packet); err != nil || strings.TrimSpace(packet.PacketID) == "" {
		if err == nil {
			err = errors.New("packet_id is required")
		}
		return StepResult{}, false, fmt.Errorf("decode slice packet: %w", err)
	}
	if len(packet.Dependencies) == 0 {
		return StepResult{}, false, nil
	}

	lastDot := strings.LastIndexByte(item.ID, '.')
	if lastDot < 0 {
		return StepResult{}, false, errors.New("slice work-item id has no packet generation")
	}
	generationPrefix := item.ID[:lastDot+1]
	siblings, err := r.db.Children(ctx, item.ParentID)
	if err != nil {
		return StepResult{}, false, fmt.Errorf("load slice siblings: %w", err)
	}
	byPacketID := make(map[string]workflowstore.WorkItem, len(siblings))
	for _, sibling := range siblings {
		if !strings.HasPrefix(sibling.ID, generationPrefix) {
			continue
		}
		siblingContent, readErr := r.artifacts.Proposal(sibling.ID)
		if readErr != nil {
			return StepResult{}, false, fmt.Errorf("load sibling packet %s: %w", sibling.ID, readErr)
		}
		var siblingPacket workflowPacket
		if err := json.Unmarshal(siblingContent, &siblingPacket); err != nil || strings.TrimSpace(siblingPacket.PacketID) == "" {
			if err == nil {
				err = errors.New("packet_id is required")
			}
			return StepResult{}, false, fmt.Errorf("decode sibling packet %s: %w", sibling.ID, err)
		}
		if _, exists := byPacketID[siblingPacket.PacketID]; exists {
			return StepResult{}, false, fmt.Errorf("duplicate packet_id %s in slice generation", siblingPacket.PacketID)
		}
		byPacketID[siblingPacket.PacketID] = sibling
	}

	for _, dependencyID := range packet.Dependencies {
		dependency, ok := byPacketID[dependencyID]
		if !ok {
			return StepResult{Status: StepFailed, Detail: "packet dependency " + dependencyID + " is unavailable"}, true, nil
		}
		switch dependency.State {
		case "accepted":
			continue
		case "rejected", "stopped", "abandoned":
			return StepResult{Status: StepFailed, Detail: fmt.Sprintf("packet dependency %s ended %s", dependencyID, dependency.State)}, true, nil
		default:
			detail := fmt.Sprintf("waiting for packet dependency %s (%s)", dependencyID, dependency.State)
			if dependency.PauseReason != "" {
				detail += ": " + dependency.PauseReason
			}
			return StepResult{Status: StepPending, PauseReason: "dependency_pending", Detail: detail}, true, nil
		}
	}
	return StepResult{}, false, nil
}

func (r *NativeRunner) custom(ctx context.Context, req StepRequest, block wfe.BlockDefinition) (StepResult, error) {
	workdir := req.WorkItem.Repo
	branch := ""
	if block.Produces == "branch" || block.Consumes == "branch" {
		var err error
		workdir, branch, err = r.worktrees.Ensure(ctx, req.WorkItem, req.WorkItem.ParentID == "")
		if err != nil {
			return StepResult{}, err
		}
	}
	if block.Executor == "command" {
		// A custom process owns its explicit text stdin boundary.
		prompt := block.Prompt + "\n\nORIGINAL REQUEST:\n" + req.Proposal
		for name, input := range req.Inputs {
			prompt += "\n\nINPUT " + name + " (" + input.Type + "):\n" + string(input.Content)
		}
		if len(block.Command) == 0 {
			return StepResult{}, errors.New("custom command has no argv")
		}
		commandCtx := ctx
		cancel := func() {}
		if block.CommandTimeoutMS > 0 {
			commandCtx, cancel = context.WithTimeout(ctx, time.Duration(block.CommandTimeoutMS)*time.Millisecond)
		}
		defer cancel()
		cmd := exec.CommandContext(commandCtx, block.Command[0], block.Command[1:]...)
		cmd.Dir = workdir
		cmd.Stdin = strings.NewReader(prompt)
		output, err := cmd.CombinedOutput()
		if err != nil {
			if req.Node.OnFail == "" {
				return StepResult{Status: StepFailed, Detail: strings.TrimSpace(string(output))}, nil
			}
			return StepResult{Status: StepChanges, Detail: strings.TrimSpace(string(output))}, nil
		}
		if block.Produces == "branch" {
			if err := r.ensureRunnable(ctx, req.WorkItem.ID); err != nil {
				return StepResult{}, err
			}
			if err := r.commitChanges(ctx, workdir, req.Node.ID); err != nil {
				return StepResult{}, err
			}
			head, err := gitText(ctx, workdir, "rev-parse", "HEAD")
			if err != nil {
				return StepResult{}, err
			}
			return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch, ContentHash: head}, nil
		}
		return StepResult{Status: StepAdvanced, ArtifactType: block.Produces, Artifact: string(output)}, nil
	}
	persona := firstNonempty(paramString(req.Node, "persona", ""), block.Persona)
	input := workflowRequest(persona, workflowOperatorTask(block.Prompt),
		workflowOriginalTask("\n\nORIGINAL REQUEST:\n"+req.Proposal))
	for name, artifact := range req.Inputs {
		appendWorkflowBlocks(input, workflowArtifact("\n\nINPUT "+name+" ("+artifact.Type+"):\n"+string(artifact.Content)))
	}
	result, err := r.delegate(ctx, req, DelegateRequest{Role: "code", Persona: persona, Delegate: paramString(req.Node, "delegate", ""), Input: input, Workdir: workdir, Tools: true})
	if err != nil {
		return StepResult{}, err
	}
	if block.Produces == "branch" {
		if err := r.ensureRunnable(ctx, req.WorkItem.ID); err != nil {
			return StepResult{}, err
		}
		if err := r.commitChanges(ctx, workdir, req.Node.ID); err != nil {
			return StepResult{}, err
		}
		head, err := gitText(ctx, workdir, "rev-parse", "HEAD")
		if err != nil {
			return StepResult{}, err
		}
		return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch, ContentHash: head, CostUSD: result.CostUSD, CostUnknown: result.CostUnknown}, nil
	}
	return StepResult{Status: StepAdvanced, ArtifactType: block.Produces, Artifact: delegateText(result), CostUSD: result.CostUSD, CostUnknown: result.CostUnknown}, nil
}

func (r *NativeRunner) author(ctx context.Context, req StepRequest, kind string) (StepResult, error) {
	proposal, ok := req.Inputs["proposal"]
	if !ok {
		return StepResult{}, errors.New("author.plan missing proposal input")
	}
	// The proposal input is the immutable workflow-entry request; only its schema name is historical.
	prompt := "Author a complete implementation plan for the original request below. Return only the plan; do not truncate it. " +
		"Complete means every part of the request is covered, not that the plan is large. Plan the smallest work that satisfies the request as written: " +
		"do not add deliverables, mechanisms, file formats, flags, or migrations the request did not ask for, and do not generalize a specific ask into a framework. " +
		"Work the request did not ask for but that you judge genuinely necessary is technical debt. Taking on documented technical debt is completely acceptable; the requirement is that it is written down. " +
		"Name it under a Technical debt, Deferred follow-up, or Non-goals heading and do not plan it — that is a correct and expected outcome, not a failure to plan. " +
		"Deferring it means planning none of it, including its groundwork: do not plan a store, fixture, format, or hook whose only purpose is to enable work this same plan defers. " +
		"What is not acceptable is leaving it undocumented: debt you neither plan nor record is a gap that silently ships."
	input := workflowRequest(paramString(req.Node, "persona", "architect"), workflowHostTask(prompt),
		workflowOriginalTask("\n\nORIGINAL REQUEST:\n"+string(proposal.Content)))
	if req.Feedback != nil {
		encoded, _ := json.Marshal(req.Feedback)
		appendWorkflowBlocks(input, workflowModelEvidence("\n\nPRIOR REVIEW FEEDBACK TO RESOLVE:\n"+string(encoded)))
	}
	result, err := r.delegate(ctx, req, DelegateRequest{Role: "draft", Persona: paramString(req.Node, "persona", "architect"), Delegate: paramString(req.Node, "delegate", ""), Input: input, Workdir: req.WorkItem.Repo})
	if err != nil {
		return StepResult{}, err
	}
	if strings.TrimSpace(delegateText(result)) == "" {
		return StepResult{Status: StepChanges, Detail: "planner returned an empty artifact", CostUSD: result.CostUSD, CostUnknown: result.CostUnknown}, nil
	}
	return StepResult{Status: StepAdvanced, ArtifactType: kind, Artifact: delegateText(result), CostUSD: result.CostUSD, CostUnknown: result.CostUnknown}, nil
}

func (r *NativeRunner) structured(ctx context.Context, req StepRequest, kind string) (StepResult, error) {
	var prompt string
	var evidence []canonical.Block
	if kind == "intent" {
		prompt = "Scope the engineering task below. Return only JSON shaped {\"schema_version\":1,\"status\":\"unconfirmed\",\"summary\":\"...\",\"rationale\":\"...\",\"acceptance_criteria\":[\"...\"]}. Describe the task, never the bookkeeping record."
		evidence = append(evidence, workflowOriginalTask("\n\nTASK:\n"+req.Proposal))
	} else {
		source := inputText(req, "plan")
		if source == "" {
			source = inputText(req, "intent")
		}
		if source == "" {
			return StepResult{}, errors.New("split requires an in.plan or in.intent artifact binding")
		}
		if requestRequiresSingleSlice(req.Proposal) {
			title, err := pullRequestTitle(req.Proposal)
			if err != nil {
				return StepResult{}, fmt.Errorf("single-slice request title: %w", err)
			}
			content, err := json.Marshal(map[string]any{
				"schema_version": 1,
				"packets": []map[string]any{{
					"packet_id":     "p1",
					"summary":       title,
					"target_blocks": []string{"implement"},
					"dependencies":  []string{},
					"acceptance_criteria": []string{
						"Implement the complete approved plan as one reviewable change.",
						"Do not add deferred, post-adoption, or otherwise out-of-scope deliverables.",
					},
					"original_request": req.Proposal,
					"approved_plan":    source,
				}},
			})
			if err != nil {
				return StepResult{}, err
			}
			return StepResult{Status: StepAdvanced, ArtifactType: "plan", Artifact: string(content)}, nil
		}
		prompt = "Decompose the complete approved plan into the smallest independent implementation packets that preserve the ORIGINAL REQUEST exactly. " +
			"Return only JSON shaped {\"schema_version\":1,\"packets\":[{\"packet_id\":\"p1\",\"summary\":\"...\",\"target_blocks\":[\"implement\"],\"dependencies\":[],\"acceptance_criteria\":[\"...\"]}]}. " +
			"Only create packets for repository changes that can be completed in this workflow run. Do not create packets for post-adoption measurements, future observation windows, operational follow-up, proposal bookkeeping, or manual verification. " +
			"Tests and acceptance checks are criteria, not packets, unless the original request explicitly asks for a new reusable test artifact. Every packet must trace to an explicit requested deliverable; useful extra work is scope drift. " +
			"Each summary becomes a pull request title: make it a concise reviewer-facing outcome that says what changes, not a process instruction such as inspect, only if necessary, or minimally update. Do not omit requested implementation work or truncate content."
		evidence = append(evidence, workflowOriginalTask("\n\nORIGINAL REQUEST:\n"+req.Proposal),
			workflowArtifact("\n\nAPPROVED PLAN:\n"+source))
		if req.Feedback != nil {
			encoded, _ := json.Marshal(req.Feedback)
			evidence = append(evidence, workflowModelEvidence("\n\nACCEPTANCE FEEDBACK THAT THE NEW PACKETS MUST RESOLVE:\n"+string(encoded)))
		}
	}
	var cost float64
	costUnknown := false
	var result DelegateResult
	var content []byte
	var validationErr error
	input := workflowRequest(paramString(req.Node, "persona", "architect"), workflowHostTask(prompt))
	appendWorkflowBlocks(input, evidence...)
	for attempt := 1; attempt <= 3; attempt++ {
		result, validationErr = r.delegate(ctx, req, DelegateRequest{Role: "draft", Persona: paramString(req.Node, "persona", "architect"), Delegate: paramString(req.Node, "delegate", ""), Input: input, Workdir: req.WorkItem.Repo})
		if validationErr != nil {
			return StepResult{}, validationErr
		}
		cost += result.CostUSD
		costUnknown = costUnknown || result.CostUnknown
		content, validationErr = extractJSONObject(delegateText(result))
		if validationErr == nil {
			validationErr = validateStructured(kind, content)
		}
		if validationErr == nil {
			break
		}
		// A workflow-level retry previously repeated the identical request without
		// telling the delegate what was malformed. Keep the complete response and
		// exact validation error so the next synthesis can repair, not regenerate,
		// the artifact. The changed prompt is part of DelegateRequest and therefore
		// receives a distinct durable job key. Do not byte-truncate the artifact:
		// silent byte limits were the original non-convergence failure mode.
		nextInput, repairErr := canonical.RepairRequest(input, result.Output, "YOUR PREVIOUS RESPONSE WAS INVALID ("+validationErr.Error()+"). Repair the preceding assistant artifact and return one complete JSON object only. Do not truncate or omit any field.")
		if repairErr != nil {
			return StepResult{}, repairErr
		}
		input = nextInput
	}
	if validationErr != nil {
		return StepResult{Status: StepChanges, Detail: "structured response remained invalid after corrective synthesis: " + validationErr.Error(), CostUSD: cost, CostUnknown: costUnknown}, nil
	}
	typeName := "intent"
	if kind == "packets" {
		typeName = "plan"
	}
	return StepResult{Status: StepAdvanced, ArtifactType: typeName, Artifact: string(content), CostUSD: cost, CostUnknown: costUnknown}, nil
}

func requestRequiresSingleSlice(request string) bool {
	replacer := strings.NewReplacer("-", " ", "‑", " ", "–", " ", "—", " ", "_", " ")
	for _, raw := range strings.Split(strings.ReplaceAll(request, "\r\n", "\n"), "\n") {
		line := strings.ToLower(replacer.Replace(raw))
		line = strings.Join(strings.Fields(line), " ")
		if strings.Contains(line, "state:") && strings.Contains(line, "single slice") {
			return true
		}
	}
	return false
}

func (r *NativeRunner) branchOpen(ctx context.Context, req StepRequest) (StepResult, error) {
	workdir, branch, err := r.worktrees.Ensure(ctx, req.WorkItem, true)
	if err != nil {
		return StepResult{}, err
	}
	if err := r.ensureRunnable(ctx, req.WorkItem.ID); err != nil {
		return StepResult{}, err
	}
	if err := r.forge.Push(ctx, req.WorkItem.Repo, workdir, branch); err != nil {
		return StepResult{}, err
	}
	return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch, ContentHash: wfe.Hash([]byte(branch))}, nil
}

// documentDelegateInput anchors documentation work to the same immutable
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

func (r *NativeRunner) mutate(ctx context.Context, req StepRequest, docs bool) (StepResult, error) {
	workdir, branch, err := r.worktrees.Ensure(ctx, req.WorkItem, req.WorkItem.ParentID == "")
	if err != nil {
		return StepResult{}, err
	}
	// A slice worktree is cut off aimee/feat/<parent> once, at creation. Sibling
	// slices merge into that feature branch afterwards, but the reused worktree is
	// never re-synced — so a dependent slice runs against a base missing its
	// prerequisites, produces no diff, and parks convergence_no_progress. Integrate
	// the feature branch here, at code-mutating entry (implement/document + its TDD
	// pre-step below), so this attempt sees siblings that have merged since. Not done
	// at freeze/pr/ci/merge — those must observe a stable diff.
	if req.WorkItem.ParentID != "" {
		parkReason, integErr := r.integrateFeatureBase(ctx, workdir, req.WorkItem.ParentID)
		if integErr != nil {
			return StepResult{}, integErr
		}
		if parkReason != "" {
			return StepResult{Status: StepPending, PauseReason: parkReason,
				Detail: "conflict merging aimee/feat/" + req.WorkItem.ParentID + " into slice"}, nil
		}
	}
	// A review gate can be resumed after a human repair commit. The
	// reviewed hash then remains on both the work item and feedback artifact,
	// while the clean exact frozen diff has changed. Send that new diff back through
	// freeze + roundtable rather than demanding that a delegate invent another
	// edit solely to satisfy its "owned files changed" contract. Implementation
	// repairs must also pass the same mechanical verifier used after a delegate.
	// This does not bypass review, and feedback left by an earlier gate cannot
	// trigger it.
	// The first pass after review may verify a clean committed repair without
	// asking a delegate to make a meaningless extra edit. Once that verifier has
	// failed, the engine supplies its diagnostic and a later pass must dispatch an
	// implementation delegate. RetryDetail remains present across an operator
	// retry-budget reset, unlike the numeric attempt counter.
	repairFastPath := docs || req.RetryDetail == ""
	if repairFastPath && req.Feedback != nil && req.WorkItem.ContentHash != "" &&
		req.WorkItem.ContentHash == req.Feedback.ArtifactHash {
		diff, diffErr := frozenWorktreeDiff(ctx, req.WorkItem, workdir)
		if diffErr != nil {
			return StepResult{}, diffErr
		}
		status, statusErr := gitText(ctx, workdir, "status", "--porcelain")
		if statusErr != nil {
			return StepResult{}, statusErr
		}
		if status == "" && strings.TrimSpace(diff) != "" &&
			wfe.Hash([]byte(diff)) != req.Feedback.ArtifactHash {
			if !docs {
				if err := r.verifier.Verify(ctx, workdir); err != nil {
					return StepResult{Status: StepChanges, Detail: err.Error()}, nil
				}
				regressionDetail, err := r.verifyAdmittedRegressions(ctx, req, workdir)
				if err != nil {
					return StepResult{Status: StepChanges, Detail: err.Error()}, nil
				}
				detail := "reviewed worktree advanced; verified and re-freezing exact repair"
				if regressionDetail != "" {
					detail += "; " + regressionDetail
				}
				head, headErr := gitText(ctx, workdir, "rev-parse", "HEAD")
				if headErr != nil {
					return StepResult{}, headErr
				}
				return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch,
					ContentHash: head, Detail: detail}, nil
			}
			head, headErr := gitText(ctx, workdir, "rev-parse", "HEAD")
			if headErr != nil {
				return StepResult{}, headErr
			}
			detail := "reviewed worktree advanced; re-freezing exact repair"
			if !docs {
				detail = "reviewed worktree advanced; verified and re-freezing exact repair"
			}
			return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch,
				ContentHash: head, Detail: detail}, nil
		}
	}
	persona := paramString(req.Node, "persona", "engineer")
	input := workflowRequest(persona, workflowHostTask(implementationDelegatePrompt()),
		workflowOriginalTask("\n\nORIGINAL REQUEST:\n"+req.Proposal))
	if docs {
		input, err = documentDelegateInput(ctx, req, workdir, persona)
		if err != nil {
			return StepResult{}, err
		}
	}
	if task := paramString(req.Node, "task", ""); task != "" {
		appendWorkflowBlocks(input, workflowOperatorTask("\n\nWORKFLOW STEP INSTRUCTIONS:\n"+task))
	}
	for name, artifact := range req.Inputs {
		appendWorkflowBlocks(input, workflowArtifact("\n\nINPUT "+name+" ("+artifact.Type+"):\n"+string(artifact.Content)))
	}
	if req.Feedback != nil {
		encoded, _ := json.Marshal(req.Feedback)
		appendWorkflowBlocks(input, workflowModelEvidence("\n\nREVIEW FEEDBACK TO RESOLVE:\n"+string(encoded)))
	}
	if retryDetail := retryDetailForPrompt(req.RetryDetail); retryDetail != "" {
		appendWorkflowBlocks(input, workflowToolEvidence("\n\nPREVIOUS ATTEMPT FAILURE TO FIX:\n"+retryDetail))
	}
	var cost float64
	costUnknown := false
	if !docs && paramBool(req.Node, "tdd") {
		testPersona := paramString(req.Node, "test_persona", "qa")
		testInput := workflowRequest(testPersona, workflowHostTask("Write the failing tests required by this task before implementation. Run them to confirm they fail for the intended reason, and leave the tests in the worktree.\n\n"))
		appendWorkflowBlocks(testInput, input.Messages[0].Blocks...)
		// implement/document are native branch-producing blocks regardless of the
		// custom block registry's Produces metadata. This pre-step is committed here,
		// and the completed implementation is verified before the step advances.
		testResult, testErr := r.delegate(ctx, req, DelegateRequest{Role: "code", Persona: paramString(req.Node, "test_persona", "qa"), Delegate: paramString(req.Node, "test_delegate", ""), Input: testInput, Workdir: workdir, Tools: true, AcceptPartial: true})
		if testErr != nil {
			return StepResult{}, testErr
		}
		cost += testResult.CostUSD
		costUnknown = costUnknown || testResult.CostUnknown
		if err := r.ensureRunnable(ctx, req.WorkItem.ID); err != nil {
			return StepResult{}, err
		}
		if err := r.commitChanges(ctx, workdir, req.Node.ID+" tests"); err != nil {
			return StepResult{}, err
		}
		appendWorkflowBlocks(input, workflowHostTask("\n\nTDD: failing tests have already been authored in the worktree. Make them pass without weakening or deleting their assertions."))
	}
	// acceptPartial is granted here on the contract that this block "is
	// independently committed and verified by the Go native runner". Record the
	// pre-delegate HEAD so that promise can actually be checked below.
	baseHead, baseHeadErr := gitText(ctx, workdir, "rev-parse", "HEAD")
	result, err := r.delegate(ctx, req, DelegateRequest{Role: "code", Persona: paramString(req.Node, "persona", "engineer"), Delegate: paramString(req.Node, "delegate", ""), Input: input, Workdir: workdir, Tools: true, AcceptPartial: true})
	if err != nil {
		return StepResult{}, err
	}
	cost += result.CostUSD
	costUnknown = costUnknown || result.CostUnknown
	if err := r.ensureRunnable(ctx, req.WorkItem.ID); err != nil {
		return StepResult{}, err
	}
	if err := r.commitChanges(ctx, workdir, req.Node.ID); err != nil {
		return StepResult{}, err
	}
	// A delegate that reported partial AND left no commit did not implement the
	// task -- it said so itself. Advancing turns that into an empty diff at freeze,
	// which reads as "the work is already in the base" and accepts the slice, so a
	// run can reach done=N with no commits, no artifact and no PR. Only the partial
	// case fails here: a completed delegate that legitimately had nothing to do is
	// still the freeze no-op path.
	if result.Partial && baseHeadErr == nil {
		head, headErr := gitText(ctx, workdir, "rev-parse", "HEAD")
		// baseHead is HEAD at the start of THIS attempt, so on a redispatch it
		// already contains whatever earlier attempts committed. A delegate that
		// correctly finds the work done then leaves no new commit and looks
		// identical to one that did nothing at all -- and the slice retried until
		// its wall cap, forever. Observed on wi_e51e37cf slice g0.0: two "wfe:
		// impl" commits carrying the whole change, and every redispatch reporting
		// "no owned files changed; result treated as incomplete".
		//
		// So only fail when the BRANCH carries no work either. Ask the branch, not
		// this attempt. Review correction is stricter: an older implementation commit
		// cannot excuse a partial retry when its current diff is still byte-identical
		// to the artifact carrying blocking findings. That exact failure advanced
		// wi_57186250 from impl to freeze without addressing its second review, then
		// immediately exhausted the roundtable convergence limit.
		// A document no-op is the requested outcome when the accepted diff is
		// already documented. Freeze the exact unchanged HEAD so doc_freeze and
		// doc_gate still review it; blocking review feedback overrides that exemption.
		satisfiedNoop := (docs && delegatePartialIsNoChange(delegateText(result))) ||
			(!docs && implementationPartialIsSatisfiedNoChange(delegateText(result)))
		blockingReviewUnchanged := false
		if headErr == nil && head == baseHead && feedbackHasBlockingFinding(req.Feedback) &&
			req.Feedback.ArtifactHash != "" {
			diff, diffErr := frozenWorktreeDiff(ctx, req.WorkItem, workdir)
			if diffErr != nil {
				return StepResult{}, diffErr
			}
			blockingReviewUnchanged = wfe.Hash([]byte(diff)) == req.Feedback.ArtifactHash
		}
		if headErr == nil && head == baseHead &&
			(blockingReviewUnchanged || (!satisfiedNoop &&
				!branchHasWorkOverBase(ctx, workdir, req.WorkItem.ParentID))) {
			detail := strings.TrimSpace(delegateText(result))
			if detail == "" {
				detail = "delegate returned a partial result and produced no commit"
			}
			return StepResult{Status: StepChanges, Detail: safeDiagnostic(detail),
				CostUSD: cost, CostUnknown: costUnknown}, nil
		}
	}
	if !docs {
		if err := r.verifier.Verify(ctx, workdir); err != nil {
			return StepResult{Status: StepChanges, Detail: err.Error(), CostUSD: cost, CostUnknown: costUnknown}, nil
		}
		regressionDetail, err := r.verifyAdmittedRegressions(ctx, req, workdir)
		if err != nil {
			return StepResult{Status: StepChanges, Detail: err.Error(), CostUSD: cost, CostUnknown: costUnknown}, nil
		}
		head, err := gitText(ctx, workdir, "rev-parse", "HEAD")
		if err != nil {
			return StepResult{}, err
		}
		return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch,
			ContentHash: head, Detail: regressionDetail, CostUSD: cost, CostUnknown: costUnknown}, nil
	}
	head, err := gitText(ctx, workdir, "rev-parse", "HEAD")
	if err != nil {
		return StepResult{}, err
	}
	return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch, ContentHash: head, CostUSD: cost, CostUnknown: costUnknown}, nil
}

func feedbackHasBlockingFinding(feedback *wfe.ReviewFeedback) bool {
	if feedback == nil {
		return false
	}
	for _, finding := range feedback.Findings {
		switch strings.ToLower(strings.TrimSpace(finding.Severity)) {
		case "suggestion", "nit":
		default:
			return true
		}
	}
	return false
}

func (r *NativeRunner) review(ctx context.Context, req StepRequest) (StepResult, error) {
	reviewed, ok := req.Inputs["src"]
	if !ok {
		return StepResult{}, errors.New("review missing src input")
	}
	persona := paramString(req.Node, "persona", paramString(req.Node, "reviewer", "reviewer"))
	procedure := "Review this complete artifact against the proposal. Return only JSON shaped {\"verdict\":\"approve\" or \"changes\" or \"blocked\",\"findings\":[{\"id\":\"...\",\"severity\":\"blocking\",\"location\":\"...\",\"summary\":\"...\",\"recommendation\":\"...\"}]}."
	workdir := req.WorkItem.Worktree
	if workdir == "" {
		var err error
		workdir, _, err = r.worktrees.Ensure(ctx, req.WorkItem, req.WorkItem.ParentID == "")
		if err != nil {
			return StepResult{}, err
		}
	}
	result, err := r.delegate(ctx, req, DelegateRequest{Role: "review", Persona: persona, Delegate: paramString(req.Node, "delegate", ""), Input: workflowRequest(persona, workflowHostTask(procedure), workflowOriginalTask("\n\nPROPOSAL:\n"+req.Proposal), workflowArtifact("\n\nARTIFACT:\n"+string(reviewed.Content))), Workdir: workdir})
	if err != nil {
		return StepResult{}, err
	}
	doc, err := extractJSONObject(delegateText(result))
	if err != nil {
		return malformedReview(reviewed.Hash, persona, err, result.CostUSD), nil
	}
	var parsed panelResponse
	if err := json.Unmarshal(doc, &parsed); err != nil {
		return malformedReview(reviewed.Hash, persona, err, result.CostUSD), nil
	}
	if parsed.Verdict == "approve" && len(parsed.Findings) == 0 {
		return StepResult{Status: StepAdvanced, ArtifactType: "verdict", Artifact: "approved", ContentHash: reviewed.Hash, CostUSD: result.CostUSD, CostUnknown: result.CostUnknown}, nil
	}
	feedback := wfe.ReviewFeedback{SchemaVersion: 1, ArtifactHash: reviewed.Hash}
	for i, finding := range parsed.Findings {
		feedback.Findings = append(feedback.Findings, wfe.Finding{ID: firstNonempty(finding.ID, fmt.Sprintf("%s-%d", persona, i+1)), Persona: persona, Severity: firstNonempty(finding.Severity, "blocking"), Location: finding.Location, Summary: finding.Summary, Recommendation: finding.Recommendation})
	}
	if len(feedback.Findings) == 0 {
		feedback.Findings = append(feedback.Findings, wfe.Finding{ID: "review-invalid", Persona: persona, Severity: "blocking", Summary: "review did not approve and supplied no finding", Recommendation: "review the artifact and provide an actionable finding"})
	}
	return StepResult{Status: StepChanges, Feedback: &feedback, CostUSD: result.CostUSD, CostUnknown: result.CostUnknown}, nil
}

func (r *NativeRunner) checkMergeable(ctx context.Context, req StepRequest) (StepResult, error) {
	prRef, err := prInputRef(req)
	if err != nil {
		return StepResult{}, err
	}
	item, err := r.db.WorkItem(ctx, req.WorkItem.ID)
	if err != nil {
		return StepResult{}, err
	}
	workdir, _, err := r.worktrees.Ensure(ctx, item, item.ParentID == "")
	if err != nil {
		return StepResult{}, err
	}
	if checker, ok := r.forge.(interface {
		Mergeable(context.Context, string, string) (bool, error)
	}); ok {
		mergeable, checkErr := checker.Mergeable(ctx, workdir, prRef)
		if checkErr != nil {
			return StepResult{}, checkErr
		}
		if !mergeable {
			return StepResult{Status: StepChanges, Detail: "pull request is not mergeable"}, nil
		}
		return StepResult{Status: StepAdvanced, ArtifactType: "verdict", Artifact: "mergeable"}, nil
	}
	return StepResult{}, errors.New("configured forge does not support mergeability checks")
}


func (r *NativeRunner) foreach(ctx context.Context, req StepRequest) (StepResult, error) {
	packetsArtifact, ok := req.Inputs["packets"]
	if !ok {
		return StepResult{}, errors.New("foreach.workflow requires packets input")
	}
	var packetPlan struct {
		Packets []json.RawMessage `json:"packets"`
	}
	if err := json.Unmarshal(packetsArtifact.Content, &packetPlan); err != nil || len(packetPlan.Packets) == 0 {
		return StepResult{}, errors.New("foreach packet plan is missing or invalid")
	}
	maxChildren := paramInt(req.Node, "max_children", 16)
	if len(packetPlan.Packets) > maxChildren {
		return StepResult{Status: StepPending, PauseReason: "fanout_limit", Detail: fmt.Sprintf("%d packets exceed configured max_children %d", len(packetPlan.Packets), maxChildren)}, nil
	}
	childName := paramString(req.Node, "workflow", "slice")
	definition, err := r.workflows.Pin(childName)
	if err != nil {
		return StepResult{}, err
	}
	start := definition.Start
	if start == "" {
		start = definition.Nodes[0].ID
	}
	loopCount, err := r.db.StageLoopCount(ctx, req.WorkItem.ID, req.Node.ID)
	if err != nil {
		return StepResult{}, err
	}
	generation := fmt.Sprintf("%s.g%d", packetsArtifact.Hash[:10], loopCount)
	allChildren, err := r.db.Children(ctx, req.WorkItem.ID)
	if err != nil {
		return StepResult{}, err
	}
	byID := make(map[string]workflowstore.WorkItem, len(allChildren))
	for _, child := range allChildren {
		byID[child.ID] = child
	}
	created := make([]string, 0, len(packetPlan.Packets))
	children := make([]workflowstore.WorkItem, 0, len(packetPlan.Packets))
	for i, packet := range packetPlan.Packets {
		id := fmt.Sprintf("%s.s%s.%d", req.WorkItem.ID, generation, i)
		if child, exists := byID[id]; exists {
			children = append(children, child)
			continue
		}
		if err := r.artifacts.PutProposal(id, packet); err != nil {
			r.rollbackChildren(ctx, created)
			return StepResult{}, err
		}
		// The child id already carries the fanout generation and is unique, so
		// deriving the identity from it keeps UNIQUE(repo, proposal_path)
		// satisfied when refinement regenerates byte-identical packet content.
		// Keying on the packet hash alone collided with the prior generation's
		// row and wedged the parent in slices. The content hash stays appended
		// for operator diagnosis. Same-generation retries still deduplicate on
		// the id above, before this insert is reached.
		if err := r.db.CreateWorkItem(ctx, workflowstore.CreateWorkItem{ID: id, Repo: req.WorkItem.Repo, ProposalPath: "packet:" + id + ":" + wfe.Hash(packet), WorkflowName: childName, WorkflowVersion: definition.Version, StartStage: start, Mode: "autonomous", ParentID: req.WorkItem.ID}); err != nil {
			r.rollbackChildren(ctx, created)
			return StepResult{}, err
		}
		created = append(created, id)
		child, loadErr := r.db.WorkItem(ctx, id)
		if loadErr != nil {
			r.rollbackChildren(ctx, created)
			return StepResult{}, loadErr
		}
		children = append(children, child)
	}
	if len(created) > 0 {
		return StepResult{Status: StepPending, PauseReason: "slices_running", Detail: fmt.Sprintf("spawned %d child workflows for packet generation %s", len(created), generation)}, nil
	}
	accepted := 0
	for _, child := range children {
		switch child.State {
		case "accepted":
			accepted++
		case "rejected", "stopped", "abandoned":
			return StepResult{Status: StepChanges, Detail: "child " + child.ID + " ended " + child.State}, nil
		}
	}
	if accepted < len(children) {
		return StepResult{Status: StepPending, PauseReason: "slices_running", Detail: fmt.Sprintf("%d/%d child workflows complete", accepted, len(children))}, nil
	}
	item, err := r.db.WorkItem(ctx, req.WorkItem.ID)
	if err != nil {
		return StepResult{}, err
	}
	workdir, branch, err := r.worktrees.Ensure(ctx, item, true)
	if err != nil {
		return StepResult{}, err
	}
	// Fetch the feature branch and ff-merge what the fetch retrieved. `git fetch
	// origin <branch>` with an explicit refspec updates ONLY FETCH_HEAD, not the
	// refs/remotes/origin/<branch> tracking ref — so merging "origin/<branch>" fails
	// with "not something we can merge" the first time this branch is fetched here
	// (the tracking ref never existed). Merge FETCH_HEAD, which the fetch just set to
	// the remote tip. This step is only reached once every slice has merged its sub-PR
	// into the feature branch, so FETCH_HEAD is exactly the assembled feature tip.
	if _, err := gitText(ctx, workdir, "fetch", "origin", branch); err != nil {
		return StepResult{}, err
	}
	if _, err := gitText(ctx, workdir, "merge", "--ff-only", "FETCH_HEAD"); err != nil {
		return StepResult{}, err
	}
	return StepResult{Status: StepAdvanced, ArtifactType: "branch", Artifact: branch, ContentHash: wfe.Hash([]byte(branch))}, nil
}

func (r *NativeRunner) rollbackChildren(ctx context.Context, ids []string) {
	for _, id := range ids {
		_ = r.db.Stop(ctx, id)
		_ = r.db.Delete(ctx, id)
	}
}

func (r *NativeRunner) ensureRunnable(ctx context.Context, id string) error {
	if err := ctx.Err(); err != nil {
		return err
	}
	item, err := r.db.WorkItem(ctx, id)
	if err != nil {
		return err
	}
	if item.State != "active" || item.PauseReason != "" {
		return errors.New("workflow is no longer runnable")
	}
	return nil
}
func stringSlice(value any) []string {
	raw, ok := value.([]any)
	if !ok {
		if s, ok := value.([]string); ok {
			return s
		}
		return nil
	}
	out := make([]string, 0, len(raw))
	for _, v := range raw {
		if s, ok := v.(string); ok && s != "" {
			out = append(out, s)
		}
	}
	return out
}
func paramString(node wfe.Node, key, fallback string) string {
	if v, ok := node.Params[key].(string); ok && v != "" {
		return v
	}
	return fallback
}
func paramInt(node wfe.Node, key string, fallback int) int {
	switch v := node.Params[key].(type) {
	case int:
		return v
	case uint64:
		return int(v)
	case float64:
		return int(v)
	}
	return fallback
}
func paramBool(node wfe.Node, key string) bool {
	switch value := node.Params[key].(type) {
	case bool:
		return value
	case string:
		return strings.EqualFold(value, "true")
	default:
		return false
	}
}
func inputText(req StepRequest, name string) string {
	if value, ok := req.Inputs[name]; ok {
		return string(value.Content)
	}
	return ""
}
func firstNonempty(value, fallback string) string {
	if value != "" {
		return value
	}
	return fallback
}

func validateStructured(kind string, doc []byte) error {
	var root map[string]any
	if err := json.Unmarshal(doc, &root); err != nil {
		return err
	}
	if root["schema_version"] != float64(1) {
		return errors.New("schema_version must be 1")
	}
	if kind == "intent" {
		if strings.TrimSpace(fmt.Sprint(root["summary"])) == "" {
			return errors.New("intent summary is required")
		}
		if len(stringSlice(root["acceptance_criteria"])) == 0 {
			return errors.New("intent acceptance criteria are required")
		}
		return nil
	}
	packets, ok := root["packets"].([]any)
	if !ok || len(packets) == 0 {
		return errors.New("packet plan requires at least one packet")
	}
	ids := make([]string, 0, len(packets))
	dependencies := make(map[string][]string, len(packets))
	for _, raw := range packets {
		packet, ok := raw.(map[string]any)
		if !ok {
			return errors.New("packet must be an object")
		}
		id, _ := packet["packet_id"].(string)
		if id == "" {
			return errors.New("packet_id is required")
		}
		ids = append(ids, id)
		if rawDependencies, exists := packet["dependencies"]; exists {
			values, valid := rawDependencies.([]any)
			if !valid {
				return fmt.Errorf("packet %s dependencies must be an array", id)
			}
			seen := make(map[string]bool, len(values))
			for _, rawDependency := range values {
				dependency, valid := rawDependency.(string)
				dependency = strings.TrimSpace(dependency)
				if !valid || dependency == "" {
					return fmt.Errorf("packet %s has an invalid dependency", id)
				}
				if seen[dependency] {
					return fmt.Errorf("packet %s repeats dependency %s", id, dependency)
				}
				seen[dependency] = true
				dependencies[id] = append(dependencies[id], dependency)
			}
		}
		if len(stringSlice(packet["acceptance_criteria"])) == 0 {
			return fmt.Errorf("packet %s needs acceptance criteria", id)
		}
	}
	sort.Strings(ids)
	for i := 1; i < len(ids); i++ {
		if ids[i] == ids[i-1] {
			return fmt.Errorf("duplicate packet_id %s", ids[i])
		}
	}
	known := make(map[string]bool, len(ids))
	for _, id := range ids {
		known[id] = true
	}
	for id, packetDependencies := range dependencies {
		for _, dependency := range packetDependencies {
			if dependency == id {
				return fmt.Errorf("packet %s cannot depend on itself", id)
			}
			if !known[dependency] {
				return fmt.Errorf("packet %s depends on unknown packet %s", id, dependency)
			}
		}
	}
	visiting := make(map[string]bool, len(ids))
	visited := make(map[string]bool, len(ids))
	var visit func(string) error
	visit = func(id string) error {
		if visiting[id] {
			return fmt.Errorf("packet dependency cycle includes %s", id)
		}
		if visited[id] {
			return nil
		}
		visiting[id] = true
		for _, dependency := range dependencies[id] {
			if err := visit(dependency); err != nil {
				return err
			}
		}
		visiting[id] = false
		visited[id] = true
		return nil
	}
	for _, id := range ids {
		if err := visit(id); err != nil {
			return err
		}
	}
	return nil
}

// delegateText projects only admitted successful canonical content. The caller
// has already propagated admission failure; there is no display-string fallback.
func delegateText(result DelegateResult) string {
	text, _ := result.SemanticText()
	return text
}
