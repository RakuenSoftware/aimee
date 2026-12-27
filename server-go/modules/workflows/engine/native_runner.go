package engine


import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os/exec"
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
	roundtableDelegateRole       = "review"
	delegateDeadlineGraceReserve = 5 * time.Second
	delegateWriteVerifyReserve    = 5 * time.Minute
	// Keep the Go admission boundary aligned with AGENT_LOOP_MIN_CALL_MS in
	// agent_types.h. Dispatching a write delegate with less than one viable
	// model-call window only creates a zero-call failed job before the C runtime
	// reports that its tool-loop budget is exhausted.
	delegateWriteMinRunBudget = time.Minute
)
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
		var promptBuf strings.Builder
		promptBuf.WriteString(block.Prompt)
		promptBuf.WriteString("\n\nORIGINAL REQUEST:\n")
		promptBuf.WriteString(req.Proposal)
		for name, input := range req.Inputs {
			promptBuf.WriteString("\n\nINPUT ")
			promptBuf.WriteString(name)
			promptBuf.WriteString(" (")
			promptBuf.WriteString(input.Type)
			promptBuf.WriteString("):\n")
			promptBuf.Write(input.Content)
		}
		prompt := promptBuf.String()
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
