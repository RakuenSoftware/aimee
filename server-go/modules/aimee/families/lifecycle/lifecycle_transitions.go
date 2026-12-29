package lifecycle

import (
	"context"
	"math"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// A run's transitions. Each one is a guarded UPDATE plus its audit event in one
// transaction: recording history for a transition that did not happen is worse
// than recording nothing.
const (
	opWFEMove                   uint32 = 52
	opWFERecordRetry            uint32 = 53
	opWFEParkWithDetail         uint32 = 54
	opWFEResume                 uint32 = 55
	opWFEFinish                 uint32 = 56
	opWFEResolveGate            uint32 = 61
	opWFERejectGate             uint32 = 62
	opWFEParkRunnerFailure      uint32 = 63
	opWFERecoverLostReplay      uint32 = 64
	opWFERecordRequestedChanges uint32 = 65
	opWFEClaimFrozenCreates     uint32 = 66
	opWFECreateWorkItem         uint32 = 67
)

// The frozen-create wire is fixed-width: two identifiers, sixty-four
// (path, hash) slots, and a count.
const (
	frozenMax        = 64
	offFrozenCreates = 2
	offFrozenCount   = offFrozenCreates + frozenMax*2 // 130
	frozenFields     = offFrozenCount + 1             // 131
)

// operatorResumable are the pauses a human may release by hand.
//
// The list is the point. Most pauses are lifecycle-owned: the engine parked the
// run and the engine unparks it when the condition clears, and a human clearing
// it instead skips the check that was about to run. These are different -- they
// exist BECAUSE a human has to decide something, so a human is the only thing
// that can release them.
var operatorResumable = map[string]bool{
	"manual": true, "wall_cap": true, "turn_cap": true, "retry_limit": true,
	"convergence_limit": true, "convergence_no_progress": true, "budget_cap": true,
	"fanout_limit": true, "workflow_definition_invalid": true,
	"workflow_block_unavailable": true, "delegate_failed": true,
	"replay_unrecoverable": true, "base_integration_conflict": true,
	"request_unimplementable": true,
	// An explicit operator retry re-enters the same guard before dispatch; these
	// permanent refusals remain excluded from automatic scheduler resumption.
	"cost_limit_unsupported": true, "delegate_output_limit": true,
	// External conversation runners recheck the bound run and required input on
	// retry. Releasing these waits never skips a gate or advances a stage.
	"conversation_input": true, "binding_pending": true,
	// Bounded pending-poll timeouts stop automatic polling and wait for an operator.
	"ci_timeout": true, "merge_timeout": true,
}

// clearReservation is what every transition clears: the reservation is spent
// once the invocation it authorised has ended.
const clearReservation = `reserved_cost_usd = 0, reservation_state = '',
	    reservation_owner = '', reservation_lease_until = NULL`

const (
	wfeMoveSQL = `UPDATE lifecycle_work_item
	                 SET current_stage = $1, content_hash = $2, pause_reason = '',
	                     paused_state = '', cum_cost_usd = cum_cost_usd + $3,
	                     ` + clearReservation + `, updated_at = now()
	               WHERE work_item_id = $4 AND current_stage = $5
	                 AND state = 'active' AND pause_reason = ''`

	wfeRetryMoveSQL = `UPDATE lifecycle_work_item
	                      SET current_stage = $1, pause_reason = $2, paused_state = $3,
	                          cum_cost_usd = cum_cost_usd + $4,
	                          ` + clearReservation + `, updated_at = now()
	                    WHERE work_item_id = $5 AND current_stage = $6
	                      AND state = 'active' AND pause_reason = ''`

	wfeParkWithDetailSQL = `UPDATE lifecycle_work_item
	                           SET pause_reason = $1, paused_state = $2,
	                               cum_cost_usd = cum_cost_usd + $3,
	                               ` + clearReservation + `, updated_at = now()
	                         WHERE work_item_id = $4 AND current_stage = $5
	                           AND state = 'active' AND pause_reason = ''`

	wfeResumeReadSQL = `SELECT current_stage, pause_reason FROM lifecycle_work_item
	                     WHERE work_item_id = $1 AND state = 'active'`

	wfeResumeClearSQL = `UPDATE lifecycle_work_item
	                        SET pause_reason = '', paused_state = '', updated_at = now()
	                      WHERE work_item_id = $1 AND state = 'active'`

	// Active and in the expected stage, but NOT "unpaused": a run parked for a
	// human is still finishable by the decision that unparks it.
	wfeFinishSQL = `UPDATE lifecycle_work_item
	                   SET state = $1, pause_reason = '', paused_state = '', content_hash = $2,
	                       cum_cost_usd = cum_cost_usd + $3,
	                       ` + clearReservation + `, updated_at = now()
	                 WHERE work_item_id = $4 AND current_stage = $5 AND state = 'active'`

	wfeResolveGateSQL = `UPDATE lifecycle_work_item
	                        SET current_stage = $1, pause_reason = '', paused_state = '',
	                            content_hash = $2, updated_at = now()
	                      WHERE work_item_id = $3 AND current_stage = $4
	                        AND state = 'active' AND pause_reason = 'human_gate'`

	wfeRejectGateSQL = `UPDATE lifecycle_work_item
	                       SET state = 'rejected', pause_reason = '', paused_state = '',
	                           content_hash = $1, updated_at = now()
	                     WHERE work_item_id = $2 AND current_stage = $3
	                       AND state = 'active' AND pause_reason = 'human_gate'`

	wfeConvergenceSeenSQL = `SELECT artifact_hash, feedback_hash, identical_repeats, blocker_set
	                           FROM wfe_convergence WHERE work_item_id = $1 AND gate = $2`

	wfeConvergenceObserveSQL = `INSERT INTO wfe_convergence
	        (work_item_id, gate, artifact_hash, feedback_hash, identical_repeats, blocker_set)
	    VALUES ($1, $2, $3, $4, $5, $6)
	    ON CONFLICT (work_item_id, gate) DO UPDATE SET
	        artifact_hash = EXCLUDED.artifact_hash,
	        feedback_hash = EXCLUDED.feedback_hash,
	        identical_repeats = EXCLUDED.identical_repeats,
	        blocker_set = EXCLUDED.blocker_set,
	        updated_at = now()`

	wfeConvergenceParkSQL = `UPDATE lifecycle_work_item
	                            SET current_stage = $1, pause_reason = $2, paused_state = $3,
	                                content_hash = $4, cum_cost_usd = cum_cost_usd + $5,
	                                ` + clearReservation + `, updated_at = now()
	                          WHERE work_item_id = $6`

	wfeConvergenceLoopSQL = `UPDATE lifecycle_work_item
	                            SET current_stage = $1, pause_reason = '', paused_state = '',
	                                content_hash = $2, cum_cost_usd = cum_cost_usd + $3,
	                                ` + clearReservation + `, updated_at = now()
	                          WHERE work_item_id = $4`

	// Only an active child of this parent may freeze. The family transaction
	// lock serializes sibling claims; locking different child rows alone cannot
	// prevent both siblings from observing an empty claim set.
	wfeFrozenOwnerLockSQL = `SELECT 1 FROM lifecycle_work_item
	                          WHERE work_item_id = $1 AND parent_id = $2 AND state = 'active'
	                          FOR UPDATE`

	// A sibling that froze this path with DIFFERENT content. Identical content
	// is two slices agreeing, and is allowed to coexist.
	wfeFrozenClashSQL = `SELECT u.path, fc.work_item_id
	                       FROM unnest($2::text[], $3::text[]) WITH ORDINALITY AS u(path, content_hash, ord)
	                       JOIN wfe_frozen_create fc
	                         ON fc.parent_id = $1
	                        AND fc.path = u.path
	                        AND fc.work_item_id <> $4
	                        AND fc.content_hash <> u.content_hash
	                      ORDER BY u.ord, fc.work_item_id
	                      LIMIT 1`

	wfeFrozenInsertSQL = `INSERT INTO wfe_frozen_create
	                          (parent_id, path, work_item_id, content_hash)
	                      SELECT $1, u.path, $4, u.content_hash
	                        FROM unnest($2::text[], $3::text[]) AS u(path, content_hash)
	                      ON CONFLICT (parent_id, path, work_item_id)
	                      DO UPDATE SET content_hash = EXCLUDED.content_hash, updated_at = now()`

	wfeCreateRootSQL = `INSERT INTO lifecycle_work_item
	        (work_item_id, repo, proposal_path, workflow_name, workflow_version,
	         current_stage, mode, submitter, parent_id, source_path, work_item_max_cost_usd)
	    VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11)`

	// Parent eligibility spelled as INSERT..SELECT FROM the parent rather than
	// a check followed by an insert: a concurrent StopTree either includes this
	// child or wins first and makes the SELECT yield nothing. There is no
	// window in which a child is created under a parent that has just stopped.
	wfeCreateChildSQL = `INSERT INTO lifecycle_work_item
	        (work_item_id, repo, proposal_path, workflow_name, workflow_version,
	         current_stage, mode, submitter, parent_id, source_path, work_item_max_cost_usd)
	    SELECT $1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11
	      FROM lifecycle_work_item parent
	     WHERE parent.work_item_id = $12 AND parent.state = 'active'`

	wfeEventSQL = `INSERT INTO lifecycle_event
	        (work_item_id, stage, kind, actor, detail, content_hash, cost_usd)
	    VALUES ($1, $2, $3, $4, $5, $6, $7)`
)

// costIsSane refuses a non-finite or negative cost at the durable boundary: a
// NaN in a cost column makes every later budget comparison fail.
func costIsSane(v float64) bool {
	return v >= 0 && !math.IsNaN(v) && !math.IsInf(v, 0)
}

// dropStageAttempts clears a stage's attempt counter.
func dropStageAttempts(ctx context.Context, tx store.Tx, workItemID, stage string) error {
	_, err := tx.Exec(ctx, stageAttemptResetSQL, workItemID, stage)
	return err
}

// wfeMove is op 52: advance or loop a run to another stage.
func wfeMove(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, fromStage, toStage, kind := f[0], f[1], f[2], f[3]
	detail, contentHash := f[4], f[5]
	cost, okCost := store.Atof(f[6])
	if workItemID == "" || fromStage == "" || toStage == "" || kind == "" ||
		!okCost || !costIsSane(cost) {
		return store.StatusInvalid, nil, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	tag, err := tx.Exec(ctx, wfeMoveSQL, toStage, contentHash, cost, workItemID, fromStage)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		// Someone else moved it, or it is paused or terminal. Recording the
		// event anyway would write history for a transition that did not
		// happen.
		return store.StatusFailed, nil, nil
	}
	if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, fromStage, kind, "go-wfe",
		detail, contentHash, cost); err != nil {
		return 0, nil, err
	}

	if kind != "loop" {
		// Clear the stage being LEFT, not the one being entered. The stage
		// completed, so a later revisit starts with a fresh budget. Clearing
		// the one being entered resets the counter that bounds a refinement
		// loop: a gate that loops back to its author is re-entered by the
		// author's own advance, and that advance was wiping the gate's
		// accumulated attempts, so the cap could never be reached. Observed
		// before the fix: a plan gate at 63 loops against a cap of 20.
		if err := dropStageAttempts(ctx, tx, workItemID, fromStage); err != nil {
			return 0, nil, err
		}
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// wfeRecordRetry is op 53: another attempt at a stage, or a park if it has run
// out of them. 1 means parked.
func wfeRecordRetry(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, stage, toStage, detail := f[0], f[1], f[2], f[3]
	maxAttempts, okMax := store.Atoi(f[4])
	cost, okCost := store.Atof(f[5])
	if workItemID == "" || stage == "" || !okMax || maxAttempts < 1 ||
		!okCost || !costIsSane(cost) {
		return store.StatusInvalid, nil, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	var attempts int64
	if err := tx.QueryRow(ctx, stageAttemptIncSQL, workItemID, stage).Scan(&attempts); err != nil {
		return 0, nil, err
	}

	// Out of attempts: park in place rather than advancing, and say why.
	parked := attempts >= int64(maxAttempts)
	reason, pausedState, target := "", "", toStage
	if parked {
		reason, pausedState, target = "retry_limit", stage, stage
	}
	if target == "" {
		target = stage
	}

	tag, err := tx.Exec(ctx, wfeRetryMoveSQL, target, reason, pausedState, cost, workItemID, stage)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		return store.StatusFailed, nil, nil
	}

	kind := "loop"
	if parked {
		kind = "pause"
	}
	if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, stage, kind, "go-wfe",
		detail, "", cost); err != nil {
		return 0, nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.Btoa(parked)}, nil
}

// wfeParkWithDetail is op 54.
func wfeParkWithDetail(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, stage, reason, detail := f[0], f[1], f[2], f[3]
	cost, okCost := store.Atof(f[4])
	if workItemID == "" || !okCost || !costIsSane(cost) {
		return store.StatusInvalid, nil, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	tag, err := tx.Exec(ctx, wfeParkWithDetailSQL, reason, stage, cost, workItemID, stage)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		return store.StatusFailed, nil, nil
	}
	if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, stage, "pause", "go-wfe",
		detail, "", cost); err != nil {
		return 0, nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// wfeResume is op 55: an operator releases a park by hand.
func wfeResume(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID := f[0]
	if workItemID == "" {
		return store.StatusInvalid, nil, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	// The stage it is parked in and why, read INSIDE the transaction: the event
	// this records names the reason being cleared, and reading it outside would
	// let it change underneath.
	var stage, reason string
	switch err := tx.QueryRow(ctx, wfeResumeReadSQL, workItemID).Scan(&stage, &reason); {
	case store.IsNoRows(err):
		return store.StatusFailed, nil, nil
	case err != nil:
		return 0, nil, err
	}

	if reason == "" {
		// Not paused. Clearing nothing and recording a resume would put a
		// resume event in the history of a run that never stopped.
		return store.StatusFailed, nil, nil
	}
	if !operatorResumable[reason] {
		return store.StatusFailed, nil, nil
	}

	tag, err := tx.Exec(ctx, wfeResumeClearSQL, workItemID)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		return store.StatusFailed, nil, nil
	}

	// Only a retry_limit resume starts the stage over. A human resume there is
	// an explicit request for another bounded repair cycle; keeping the
	// exhausted count made the very next failed repair park again, reducing
	// recovery to one attempt per manual resume. Other reasons keep their
	// counts, because nothing about them says the attempts should be forgiven.
	if reason == "retry_limit" {
		if err := dropStageAttempts(ctx, tx, workItemID, stage); err != nil {
			return 0, nil, err
		}
	}
	if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, stage, "resume", "operator",
		reason, "", 0.0); err != nil {
		return 0, nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// wfeFinish is op 56.
func wfeFinish(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, stage, state, detail, contentHash := f[0], f[1], f[2], f[3], f[4]
	cost, okCost := store.Atof(f[5])
	if workItemID == "" || state == "" || !okCost || !costIsSane(cost) {
		return store.StatusInvalid, nil, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	tag, err := tx.Exec(ctx, wfeFinishSQL, state, contentHash, cost, workItemID, stage)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		return store.StatusFailed, nil, nil
	}
	if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, stage, "terminal", "go-wfe",
		detail, contentHash, cost); err != nil {
		return 0, nil, err
	}
	// A finished run's frozen creates are spent: they exist to make a re-run
	// reuse the children it already made, and there will be no re-run.
	if _, err := tx.Exec(ctx,
		`DELETE FROM wfe_frozen_create WHERE work_item_id = $1`, workItemID); err != nil {
		return 0, nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// wfeResolveGate is op 61: a human sends a gated run onward.
func wfeResolveGate(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, fromStage, toStage, decision, contentHash := f[0], f[1], f[2], f[3], f[4]
	if workItemID == "" || toStage == "" {
		return store.StatusInvalid, nil, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	tag, err := tx.Exec(ctx, wfeResolveGateSQL, toStage, contentHash, workItemID, fromStage)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		return store.StatusFailed, nil, nil
	}
	if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, fromStage, "gate", "operator",
		decision, contentHash, 0.0); err != nil {
		return 0, nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// wfeRejectGate is op 62.
func wfeRejectGate(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, stage, contentHash := f[0], f[1], f[2]
	if workItemID == "" {
		return store.StatusInvalid, nil, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	tag, err := tx.Exec(ctx, wfeRejectGateSQL, contentHash, workItemID, stage)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		return store.StatusFailed, nil, nil
	}
	if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, stage, "terminal", "operator",
		"rejected", contentHash, 0.0); err != nil {
		return 0, nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// wfeParkRunnerFailure is op 63: a runner failed, parked with whatever is known
// about what it cost.
//
// Three cases, and the difference between them is money:
//
//	not dispatched          the invocation never left, so nothing was spent and
//	                        the reservation is dropped outright.
//	dispatched, cost known  the measured cost is committed and the reservation
//	                        is dropped: the story is complete.
//	dispatched, cost NOT    the invocation crossed the provider boundary and may
//	known                   have spent an unknown amount. The known prefix is
//	                        committed and the REST of the authorization is
//	                        retained as 'unresolved' -- releasing it would let
//	                        the tree hand out money that may already be gone.
func wfeParkRunnerFailure(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, stage, owner, reason, detail := f[0], f[1], f[2], f[3], f[4]
	dispatched, okDispatched := store.Atoi(f[5])
	costKnown, okKnown := store.Atoi(f[6])
	actual, okActual := store.Atof(f[7])
	if workItemID == "" || stage == "" || owner == "" || reason == "" ||
		!okDispatched || !okKnown || !okActual || !costIsSane(actual) {
		return store.StatusInvalid, nil, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	state := ""
	amount, eventCost := 0.0, 0.0
	switch {
	case dispatched != 0 && costKnown != 0:
		eventCost = actual
	case dispatched != 0:
		state = reservationUnresolved
		// Whatever is still authorised stays authorised.
		if err := tx.QueryRow(ctx,
			`SELECT reserved_cost_usd FROM lifecycle_work_item
			  WHERE work_item_id = $1 AND reservation_owner = $2
			    AND reservation_state = ANY($3)`,
			workItemID, owner, reservationReplaceable).Scan(&amount); err != nil &&
			!store.IsNoRows(err) {
			return 0, nil, err
		}
	}

	// Cancellation can arrive after an operator has paused or stopped the run.
	// Reconcile the runner's spend, but preserve the lifecycle decision that
	// won that race. Replacing a manual pause with a transient failure would
	// allow the scheduler to resume work without the operator's consent.
	if _, err := tx.Exec(ctx, `UPDATE lifecycle_work_item
	                              SET pause_reason = CASE WHEN state = 'active' AND pause_reason = ''
	                                                      THEN $1 ELSE pause_reason END,
	                                  paused_state = CASE WHEN state = 'active' AND pause_reason = ''
	                                                      THEN $2 ELSE paused_state END,
	                                  cum_cost_usd = cum_cost_usd + $3,
	                                  reserved_cost_usd = $4, reservation_state = $5,
	                                  reservation_owner = CASE WHEN $5 = '' THEN ''
	                                                           ELSE reservation_owner END,
	                                  reservation_lease_until = CASE WHEN $5 = '' THEN NULL
	                                                                 ELSE reservation_lease_until END,
	                                  updated_at = now()
	                            WHERE work_item_id = $6`,
		reason, stage, eventCost, amount, state, workItemID); err != nil {
		return 0, nil, err
	}
	if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, stage, "pause", "go-wfe",
		detail, "", eventCost); err != nil {
		return 0, nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// wfeRecoverLostReplay is op 64: the replay of an invocation lost its result.
//
// 1 means the caller may re-dispatch fresh. 0 means it may not: the cost was
// already reconciled, so re-dispatching would spend it twice, and the run parks
// for a human instead.
func wfeRecoverLostReplay(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, stage, owner := f[0], f[1], f[2]
	if workItemID == "" {
		return store.StatusInvalid, nil, nil
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	var state, holder string
	var amount float64
	switch err := tx.QueryRow(ctx, loadReservationSQL, workItemID).
		Scan(&amount, &state, &holder); {
	case store.IsNoRows(err):
		return store.StatusFailed, nil, nil
	case err != nil:
		return 0, nil, err
	}
	if holder != owner {
		// Someone else's invocation. Recovering it would decide the fate of
		// money this caller did not authorise.
		return store.StatusFailed, nil, nil
	}

	var updateSQL, eventKind, eventDetail string
	eventCost := 0.0
	redispatch := false
	switch state {
	case reservationUnresolved:
		updateSQL = `UPDATE lifecycle_work_item
		                SET ` + clearReservation + `, updated_at = now()
		              WHERE work_item_id = $1 AND reservation_owner = $2
		                AND reservation_state = 'unresolved'`
		eventKind, eventDetail = "redispatch", "replay result lost; re-dispatching fresh"
		redispatch = true
	case reservationActual:
		updateSQL = `UPDATE lifecycle_work_item
		                SET cum_cost_usd = cum_cost_usd + reserved_cost_usd,
		                    ` + clearReservation + `,
		                    pause_reason = 'replay_unrecoverable',
		                    paused_state = current_stage, updated_at = now()
		              WHERE work_item_id = $1 AND reservation_owner = $2
		                AND reservation_state = 'actual'`
		eventKind = "pause"
		eventDetail = "replay_unrecoverable: reconciled result lost, parked for human"
		eventCost = amount
	default:
		return store.StatusFailed, nil, nil
	}

	tag, err := tx.Exec(ctx, updateSQL, workItemID, owner)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		return store.StatusFailed, nil, nil
	}
	if _, err := tx.Exec(ctx, wfeEventSQL, workItemID, stage, eventKind, "go-wfe",
		eventDetail, "", eventCost); err != nil {
		return 0, nil, err
	}
	if err := tx.Commit(ctx); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.Btoa(redispatch)}, nil
}
