package lifecycle

import (
	"context"
	"encoding/json"
	"strings"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// wfeRecordRequestedChanges is op 65: a reviewer asked for changes, and the
// question is whether the loop is still making progress.
type convergencePayloadV1 struct {
	Version    int    `json:"version"`
	Mode       string `json:"mode"`
	Summary    string `json:"summary"`
	BlockerSet string `json:"blocker_set"`
}

// convergenceFields accepts the versioned payload emitted by the workflow
// engine while preserving the old plain-text field for every other client.
func convergenceFields(raw string) (summary, blockerSet, mode string) {
	var payload convergencePayloadV1
	if json.Unmarshal([]byte(raw), &payload) != nil || payload.Version != 1 {
		return raw, "", "legacy"
	}
	if canonicalBlockerSet(payload.BlockerSet) {
		blockerSet = payload.BlockerSet
	}
	mode = strings.ToLower(strings.TrimSpace(payload.Mode))
	if mode != "enforce" {
		mode = "observe"
	}
	return payload.Summary, blockerSet, mode
}

func canonicalBlockerSet(raw string) bool {
	if raw == "" || len(raw) > 4160 {
		return false
	}
	parts := strings.Split(raw, ",")
	if len(parts) > 64 {
		return false
	}
	previous := ""
	for _, part := range parts {
		if len(part) != 64 || (previous != "" && part <= previous) {
			return false
		}
		for _, c := range part {
			if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
				return false
			}
		}
		previous = part
	}
	return true
}

func blockerSetRelationship(previous, current string) string {
	prior := make(map[string]struct{})
	for _, fingerprint := range strings.Split(previous, ",") {
		prior[fingerprint] = struct{}{}
	}
	present := make(map[string]struct{})
	for _, fingerprint := range strings.Split(current, ",") {
		present[fingerprint] = struct{}{}
	}
	currentInsidePrior := true
	for fingerprint := range present {
		if _, ok := prior[fingerprint]; !ok {
			currentInsidePrior = false
			break
		}
	}
	priorInsideCurrent := true
	for fingerprint := range prior {
		if _, ok := present[fingerprint]; !ok {
			priorInsideCurrent = false
			break
		}
	}
	switch {
	case currentInsidePrior && len(present) < len(prior):
		return "progress"
	case currentInsidePrior && priorInsideCurrent:
		return "stalled"
	case priorInsideCurrent:
		return "regression"
	default:
		return "churn"
	}
}

// Two separate limits, because they catch different failures: max_iterations
// bounds how many rounds a gate may take at all, and max_identical catches
// consecutive rounds without demonstrated blocker-set shrinkage. Legacy callers
// without a structured blocker set retain exact artifact+feedback comparison.
func wfeRecordRequestedChanges(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, gate, planStage := f[0], f[1], f[2]
	planHash, feedbackHash := f[3], f[4]
	unresolved, blockerSet, convergenceMode := convergenceFields(f[5])
	maxIterations, okIter := store.Atoi(f[6])
	maxIdentical, okIdent := store.Atoi(f[7])
	cost, okCost := store.Atof(f[8])
	if workItemID == "" || gate == "" || !okIter || !okIdent || !okCost || !costIsSane(cost) {
		return store.StatusInvalid, nil, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	// Only an active run can be routed anywhere.
	var state string
	switch err := tx.QueryRow(ctx,
		`SELECT state FROM lifecycle_work_item WHERE work_item_id = $1`, workItemID).
		Scan(&state); {
	case store.IsNoRows(err):
		return store.StatusFailed, nil, nil
	case err != nil:
		return 0, nil, err
	}
	if state != "active" {
		return store.StatusFailed, nil, nil
	}

	var attempts int64
	if err := tx.QueryRow(ctx, stageAttemptIncSQL, workItemID, gate).Scan(&attempts); err != nil {
		return 0, nil, err
	}

	// Has this gate seen exactly this artifact against exactly this feedback
	// before? Missing is not an error: the first round has nothing to compare.
	repeats := int64(1)
	var oldPlan, oldFeedback, oldBlockerSet string
	var oldRepeats int64
	relationship := ""
	switch err := tx.QueryRow(ctx, wfeConvergenceSeenSQL, workItemID, gate).
		Scan(&oldPlan, &oldFeedback, &oldRepeats, &oldBlockerSet); {
	case err == nil:
		structuredComparison := convergenceMode == "enforce" && blockerSet != "" && oldBlockerSet != ""
		if blockerSet != "" && oldBlockerSet != "" {
			relationship = blockerSetRelationship(oldBlockerSet, blockerSet)
			if structuredComparison && relationship != "progress" {
				repeats = oldRepeats + 1
			}
		}
		// Enforced structured comparison is authoritative only when both rounds
		// supplied a valid set. A producer outage or rollout gap must retain the
		// pre-existing exact-hash safety rule instead of silently resetting the
		// no-progress counter.
		if !structuredComparison && oldPlan == planHash && oldFeedback == feedbackHash {
			repeats = oldRepeats + 1
		}
	case !store.IsNoRows(err):
		return 0, nil, err
	}

	if _, err := tx.Exec(ctx, wfeConvergenceObserveSQL, workItemID, gate,
		planHash, feedbackHash, repeats, blockerSet); err != nil {
		return 0, nil, err
	}

	parked, pauseReason := false, ""
	switch {
	case repeats >= int64(maxIdentical):
		parked, pauseReason = true, "convergence_no_progress"
	case attempts >= int64(maxIterations):
		parked, pauseReason = true, "convergence_limit"
	}

	if parked {
		if _, err := tx.Exec(ctx, wfeConvergenceParkSQL, planStage, pauseReason, gate,
			planHash, cost, workItemID); err != nil {
			return 0, nil, err
		}
		// The detail names what is still unresolved when the reviewer said so:
		// the person reading this event is deciding whether to intervene, and
		// "convergence_limit" alone does not tell them what to look at.
		detail := pauseReason
		if unresolved != "" {
			detail = pauseReason + " after " + store.I64toa(attempts) +
				" rounds; still unresolved: " + unresolved
		}
		if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, gate, "pause", "go-wfe",
			detail, planHash, cost); err != nil {
			return 0, nil, err
		}
	} else {
		if _, err := tx.Exec(ctx, wfeConvergenceLoopSQL, planStage, planHash, cost,
			workItemID); err != nil {
			return 0, nil, err
		}
		detail := "requested_changes"
		if relationship != "" {
			detail += ": blocker_set_" + relationship + " mode_" + convergenceMode
		} else if blockerSet == "" {
			detail += ": blocker_set_unavailable"
		}
		if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, gate, "loop", "go-wfe",
			detail, planHash, cost); err != nil {
			return 0, nil, err
		}
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{
		store.I64toa(attempts), store.I64toa(repeats),
		store.Btoa(parked), pauseReason,
	}, nil
}

// wfeClaimFrozenCreates is op 66: a slice claims the child paths it will create.
//
// A conflict answers with the clashing path rather than failing: the caller
// reports which two slices disagreed. The whole claim rolls back on one clash,
// because a partial path set would let the loser's earlier paths stand while
// its later ones were refused.
func wfeClaimFrozenCreates(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	parentID, workItemID := f[0], f[1]
	count, okCount := store.Atoi(f[offFrozenCount])
	if parentID == "" || workItemID == "" || !okCount || count < 0 || count > frozenMax {
		return store.StatusInvalid, nil, nil
	}
	noConflict := []string{"", "", ""}
	if count == 0 {
		return store.StatusOK, noConflict, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	var owned int
	switch err := tx.QueryRow(ctx, wfeFrozenOwnerLockSQL, workItemID, parentID).Scan(&owned); {
	case store.IsNoRows(err):
		// Not an active child of this parent, so not entitled to freeze.
		return store.StatusFailed, nil, nil
	case err != nil:
		return 0, nil, err
	}

	paths := make([]string, count)
	hashes := make([]string, count)
	for i := 0; i < count; i++ {
		path := f[offFrozenCreates+i*2]
		hash := f[offFrozenCreates+i*2+1]
		if path == "" || hash == "" {
			return store.StatusInvalid, nil, nil
		}
		paths[i] = path
		hashes[i] = hash
	}
	var clashPath, existing string
	switch err := tx.QueryRow(ctx, wfeFrozenClashSQL, parentID, paths, hashes, workItemID).
		Scan(&clashPath, &existing); {
	case err == nil:
		// Roll back by returning without committing.
		return store.StatusOK, []string{clashPath, existing, workItemID}, nil
	case !store.IsNoRows(err):
		return 0, nil, err
	}
	if _, err := tx.Exec(ctx, wfeFrozenInsertSQL, parentID, paths, hashes, workItemID); err != nil {
		return 0, nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, noConflict, nil
}

// wfeCreateWorkItem is op 67: the engine's create, which is not the daemon's.
//
// Three things happen here that the daemon's create does not do, and all three
// are in the same transaction as the insert:
//
//	the admission cap   counted over ACTIVE ROOTS, so a fan-out of slices does
//	                    not consume the operator's concurrency budget.
//	parent eligibility  an INSERT..SELECT from the parent rather than a check
//	                    then an insert, so there is no window in which a child
//	                    is created under a parent that has just stopped.
//	the create event    so a run's history starts at its creation rather than
//	                    at its first advance.
//
// 1 means the admission cap refused it -- backpressure the caller reports as
// such, not an error.
func wfeCreateWorkItem(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, repo, proposalPath := f[0], f[1], f[2]
	workflowName, workflowVersion, startStage := f[3], f[4], f[5]
	mode, submitter, parentID, sourcePath := f[6], f[7], f[8], f[9]
	maxCost, okCost := store.Atof(f[10])
	rootCap, okCap := store.Atoi(f[11])
	if workItemID == "" || proposalPath == "" || workflowName == "" || startStage == "" ||
		!okCost || !costIsSane(maxCost) || !okCap {
		return store.StatusInvalid, nil, nil
	}
	if mode == "" {
		mode = "autonomous"
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	if rootCap > 0 && parentID == "" {
		var activeRoots int64
		if err := tx.QueryRow(ctx, wfeActiveRootCountSQL).Scan(&activeRoots); err != nil {
			return 0, nil, err
		}
		if activeRoots >= int64(rootCap) {
			if err := tx.Commit(ctx); err != nil {
				return 0, nil, err
			}
			return store.StatusOK, []string{"1"}, nil
		}
	}

	args := []any{workItemID, repo, proposalPath, workflowName, workflowVersion,
		startStage, mode, submitter, parentID, sourcePath, maxCost}
	sql := wfeCreateRootSQL
	if parentID != "" {
		sql = wfeCreateChildSQL
		args = append(args, parentID)
	}
	tag, err := tx.Exec(ctx, sql, args...)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		// For a child, the parent stopped between the caller's decision and
		// this insert. For a root, the insert simply did not land.
		if parentID != "" {
			return store.StatusOK, []string{"2"}, nil
		}
		return store.StatusFailed, nil, nil
	}
	if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, startStage, "create", "go-wfe",
		workflowName, "", 0.0); err != nil {
		return 0, nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{"0"}, nil
}

// Lifecycle is the family, ready to be bound to kind 11792.
var Lifecycle = store.Family{
	Name:  "lifecycle",
	Event: EventLifecycle,
	Stage: StageLifecycle,
	// SQLite's old single-writer transactions implicitly serialized admission,
	// tree mutation and sibling claims. PostgreSQL READ COMMITTED does not.
	// Scope this invariant to the lifecycle schema, across all module processes,
	// before their first read; neither memory traffic nor other schemas wait.
	TransactionLockSQL: "SELECT pg_catalog.pg_advisory_xact_lock(pg_catalog.hashtext(current_schema()), pg_catalog.hashtext('aimee:lifecycle'))",
	Ops: map[uint32]store.Op{
		opWorkItemCreate:                 {Name: "work_item_create", Args: 7, Tx: true, Run: workItemCreate},
		opWorkItemGet:                    {Name: "work_item_get", Cells: 22, Args: 1, Run: workItemGet},
		opWorkItemIDByProposal:           {Name: "work_item_id_by_proposal", Args: 2, Run: workItemIDByProposal},
		opWorkItemIDByPRRef:              {Name: "work_item_id_by_pr_ref", Args: 1, Run: workItemIDByPRRef},
		opWorkItemSetStage:               {Name: "work_item_set_stage", Args: 3, Tx: true, Run: workItemSetStage},
		opWorkItemSetPRRef:               {Name: "work_item_set_pr_ref", Args: 2, Tx: true, Run: workItemSetPRRef},
		opWorkItemSetWorktree:            {Name: "work_item_set_worktree", Args: 2, Tx: true, Run: workItemSetWorktree},
		opWorkItemSetSubmitter:           {Name: "work_item_set_submitter", Args: 2, Tx: true, Run: workItemSetSubmitter},
		opWorkItemSetParent:              {Name: "work_item_set_parent", Args: 2, Tx: true, Run: workItemSetParent},
		opWorkItemAbandonChildren:        {Name: "work_item_abandon_children", Args: 1, Tx: true, Run: workItemAbandonChildren},
		opWorkItemChildCounts:            {Name: "work_item_child_counts", Cells: 3, Args: 1, Run: workItemChildCounts},
		opWorkItemCountActiveBySubmitter: {Name: "work_item_count_active_by_submitter", Args: 1, Run: workItemCountActive},
		opWorkItemCountRecentBySubmitter: {Name: "work_item_count_recent_by_submitter", Args: 2, Run: workItemCountRecent},
		opWorkItemSubmitCapped:           {Name: "work_item_submit_capped", Args: 10, RunDB: workItemSubmitCapped},
		opWorkItemSetTerminal:            {Name: "work_item_set_terminal", Args: 2, Tx: true, Run: workItemSetTerminal},
		opWorkItemGateApply:              {Name: "work_item_gate_apply", Args: 5, Tx: true, Run: workItemGateApply},
		opWorkItemSetPause:               {Name: "work_item_set_pause", Args: 3, Tx: true, Run: workItemSetPause},
		opWorkItemClearPause:             {Name: "work_item_clear_pause", Args: 1, Tx: true, Run: workItemClearPause},
		opWorkItemClearPauseIf:           {Name: "work_item_clear_pause_if", Args: 3, Tx: true, Run: workItemClearPauseIf},
		opWorkItemAddCost:                {Name: "work_item_add_cost", Args: 2, Tx: true, Run: workItemAddCost},
		opWorkItemSetCostCap:             {Name: "work_item_set_cost_cap", Args: 2, Tx: true, Run: workItemSetCostCap},
		opWorkItemIncOverride:            {Name: "work_item_inc_override", Args: 1, Tx: true, Run: workItemIncOverride},
		opWorkItemDelete:                 {Name: "work_item_delete", Args: 1, Tx: true, Run: workItemDelete},
		opWorkItemReapStaleParks:         {Name: "work_item_reap_stale_parks", Args: 1, Tx: true, Run: workItemReapStaleParks},
		opWorkItemList:                   {Name: "work_item_list", Cells: len(WorkItemCols), Args: 1, Run: workItemList},
		opWorkItemListLRU:                {Name: "work_item_list_lru", Cells: len(WorkItemCols), Args: 1, Run: workItemListLRU},
		opLifecycleEventAdd:              {Name: "lifecycle_event_add", Args: 7, Tx: true, Run: lifecycleEventAdd},
		opLifecycleEventList:             {Name: "lifecycle_event_list", Cells: len(LifecycleEventCols), Args: 2, Run: lifecycleEventList},
		opStageAttemptInc:                {Name: "stage_attempt_inc", Args: 2, Tx: true, Run: stageAttemptInc},
		opStageAttemptReset:              {Name: "stage_attempt_reset", Args: 2, Tx: true, Run: stageAttemptReset},
		opStageAttemptGet:                {Name: "stage_attempt_get", Args: 2, Run: stageAttemptGet},
		opWorkItemRecordOutcome:          {Name: "work_item_record_outcome", Args: 14, Tx: true, Run: workItemRecordOutcome},

		opWFEChildrenList:              {Name: "wfe_children_list", Cells: 1, Args: 2, Run: wfeChildrenList},
		opWFEActiveRootCount:           {Name: "wfe_active_root_count", Args: 0, Run: wfeActiveRootCount},
		opWFEWorkItemIDByGitProposal:   {Name: "wfe_work_item_id_by_git_proposal", Args: 3, Run: wfeIDByGitProposal},
		opWFEExecutedTurnCount:         {Name: "wfe_executed_turn_count", Args: 1, Run: wfeExecutedTurnCount},
		opWFEStageLoopCount:            {Name: "wfe_stage_loop_count", Args: 2, Run: wfeStageLoopCount},
		opWFERunnerFailuresSince:       {Name: "wfe_runner_failures_since_progress", Args: 2, Run: wfeRunnerFailuresSince},
		opWFECapacityWaitsSince:        {Name: "wfe_capacity_waits_since_progress", Args: 2, Run: wfeCapacityWaitsSince},
		opWFEDescendantIDs:             {Name: "wfe_descendant_ids", Cells: 1, Args: 2, Run: wfeDescendantIDs},
		opWFEResumeTransient:           {Name: "wfe_resume_transient", Args: 2, Tx: true, Run: wfeResumeTransient},
		opWFEResumeWallCaps:            {Name: "wfe_resume_wall_caps", Args: 1, Tx: true, Run: wfeResumeWallCaps},
		opWFEAbandonExhaustedWallCaps:  {Name: "wfe_abandon_exhausted_wall_caps", Args: 2, Tx: true, Run: wfeAbandonExhaustedWallCaps},
		opWFEResumeReadyParents:        {Name: "wfe_resume_ready_parents", Args: 0, Tx: true, Run: wfeResumeReadyParents},
		opWFEDelegateJobSave:           {Name: "wfe_delegate_job_save", Args: 4, Tx: true, Run: wfeDelegateJobSave},
		opWFEDelegateJobsTerminalClaim: {Name: "wfe_delegate_jobs_terminal_claim", Cells: 2, Args: 1, Tx: true, Run: wfeDelegateJobsTerminalClaim},

		opWFEBudgetReserve:   {Name: "wfe_budget_reserve", Cells: 6, Args: 2, RunDB: wfeBudgetReserve},
		opWFEBudgetTotals:    {Name: "wfe_budget_totals", Cells: 3, Args: 1, Run: wfeBudgetTotals},
		opWFEBudgetRelease:   {Name: "wfe_budget_release", Args: 2, Tx: true, Run: wfeBudgetRelease},
		opWFEBudgetHeartbeat: {Name: "wfe_budget_heartbeat", Args: 2, Tx: true, Run: wfeBudgetHeartbeat},
		opWFEBudgetReconcile: {Name: "wfe_budget_reconcile", Args: 3, RunDB: wfeBudgetReconcile},

		opWFEMove:                   {Name: "wfe_move", Args: 7, RunDB: wfeMove},
		opWFERecordRetry:            {Name: "wfe_record_retry", Args: 6, RunDB: wfeRecordRetry},
		opWFEParkWithDetail:         {Name: "wfe_park_with_detail", Args: 5, RunDB: wfeParkWithDetail},
		opWFEResume:                 {Name: "wfe_resume", Args: 1, RunDB: wfeResume},
		opWFEFinish:                 {Name: "wfe_finish", Args: 6, RunDB: wfeFinish},
		opWFEStopTree:               {Name: "wfe_stop_tree", Cells: 1, Args: 2, RunDB: wfeStopTree},
		opWFEReconcileOrphans:       {Name: "wfe_reconcile_orphans", Cells: 1, Args: 1, RunDB: wfeReconcileOrphans},
		opWFEParkBudgetTree:         {Name: "wfe_park_budget_tree", Args: 3, RunDB: wfeParkBudgetTree},
		opWFEDeleteTree:             {Name: "wfe_delete_tree", Args: 1, Tx: true, Run: wfeDeleteTree},
		opWFEResolveGate:            {Name: "wfe_resolve_gate", Args: 5, RunDB: wfeResolveGate},
		opWFERejectGate:             {Name: "wfe_reject_gate", Args: 3, RunDB: wfeRejectGate},
		opWFEParkRunnerFailure:      {Name: "wfe_park_runner_failure", Args: 8, RunDB: wfeParkRunnerFailure},
		opWFERecoverLostReplay:      {Name: "wfe_recover_lost_replay", Args: 3, RunDB: wfeRecoverLostReplay},
		opWFERecordRequestedChanges: {Name: "wfe_record_requested_changes", Cells: 4, Args: 9, RunDB: wfeRecordRequestedChanges},
		opWFEClaimFrozenCreates:     {Name: "wfe_claim_frozen_creates", Cells: 3, Args: frozenFields, RunDB: wfeClaimFrozenCreates},
		opWFECreateWorkItem:         {Name: "wfe_create_work_item", Args: 12, RunDB: wfeCreateWorkItem},
		opWFELatestStageRetryDetail: {Name: "wfe_latest_stage_retry_detail", Args: 2, Run: wfeLatestStageRetryDetail},
	},
}
