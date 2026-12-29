package engine

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"strings"

	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/wfe"
	"github.com/RakuenSoftware/aimee/server-go/modules/workflows/workflowstore"
)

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
		MergeableStatus(context.Context, string, string) (MergeableState, error)
	}); ok {
		state, checkErr := checker.MergeableStatus(ctx, workdir, prRef)
		if checkErr != nil {
			return StepResult{}, checkErr
		}
		switch state {
		case MergeableReady:
			return StepResult{Status: StepAdvanced, ArtifactType: "verdict", Artifact: "mergeable"}, nil
		case MergeableUnknown:
			return StepResult{Status: StepPending, PauseReason: "merge_pending", Detail: "github is still computing mergeability"}, nil
		default:
			return StepResult{Status: StepChanges, Detail: "pull request is not mergeable"}, nil
		}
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
