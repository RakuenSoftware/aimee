package lifecycle

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

// The lifecycle family: the work-item tree, its audit events, and the per-stage
// attempt counters.
const (
	EventLifecycle uint32 = 11792
	StageLifecycle uint32 = 16

	opWorkItemCreate                 uint32 = 1
	opWorkItemGet                    uint32 = 2
	opWorkItemIDByProposal           uint32 = 3
	opWorkItemIDByPRRef              uint32 = 4
	opWorkItemSetStage               uint32 = 5
	opWorkItemSetPRRef               uint32 = 6
	opWorkItemSetWorktree            uint32 = 7
	opWorkItemSetSubmitter           uint32 = 8
	opWorkItemSetParent              uint32 = 9
	opWorkItemAbandonChildren        uint32 = 10
	opWorkItemChildCounts            uint32 = 11
	opWorkItemCountActiveBySubmitter uint32 = 12
	opWorkItemCountRecentBySubmitter uint32 = 13
	opWorkItemSubmitCapped           uint32 = 14
	opWorkItemSetTerminal            uint32 = 15
	opWorkItemGateApply              uint32 = 16
	opWorkItemSetPause               uint32 = 17
	opWorkItemClearPause             uint32 = 18
	opWorkItemClearPauseIf           uint32 = 19
	opWorkItemAddCost                uint32 = 20
	opWorkItemSetCostCap             uint32 = 21
	opWorkItemIncOverride            uint32 = 22
	opWorkItemDelete                 uint32 = 23
	opWorkItemReapStaleParks         uint32 = 24
	opWorkItemList                   uint32 = 25
	opWorkItemListLRU                uint32 = 26
	opLifecycleEventAdd              uint32 = 27
	opLifecycleEventList             uint32 = 28
	opStageAttemptInc                uint32 = 29
	opStageAttemptReset              uint32 = 30
	opStageAttemptGet                uint32 = 31
	opWorkItemRecordOutcome          uint32 = 32
)

const lifecycleListMax = 512

// submitCapped outcomes. These ride in the reply field rather than the wire
// status: a cap is an answer, not a failure.
const (
	submitCreated        = 0
	submitConcurrencyCap = 1
	submitRateCap        = 2
)

// The dispositions a recorded outcome may carry.
const (
	outcomePause    = 0
	outcomeTerminal = 1
	outcomeAdvance  = 2
)

// terminalWorkItemStates are the states a work item does not come back from.
var terminalWorkItemStates = []string{"accepted", "rejected", "abandoned"}

// reapableParkReasons are the backstop parks a stale-park sweep may abandon.
//
// Human-review parks (pending_human) and operator_paused are LEGITIMATE waits --
// a person is expected to act -- and are never reaped. The self-clearing parks
// (ci_pending, merge_pending, panel_*) are left to their own sweeps.
var reapableParkReasons = []string{
	"stuck", "wall_cap_exceeded", "turn_cap_exceeded", "budget_exceeded",
}

// WorkItemCols is the twenty-two-cell row a work-item read answers with, in the
// order the C's WI_COLS macro fixed.
var WorkItemCols = []famutil.Col{
	famutil.Text("work_item_id", false), famutil.Text("repo", false), famutil.Text("proposal_path", false),
	famutil.Text("workflow_name", false), famutil.Text("workflow_version", false), famutil.Text("current_stage", false),
	famutil.Text("state", false), famutil.Text("mode", false), famutil.Text("pause_reason", false),
	famutil.Text("paused_state", false), famutil.Text("content_hash", false), famutil.Text("pr_ref", false),
	famutil.Text("worktree", false), famutil.Text("submitter", false), famutil.Text("parent_id", false),
	famutil.Real("cum_cost_usd", false), famutil.Real("work_item_max_cost_usd", false),
	famutil.Num("override_count", false), famutil.Real("reserved_cost_usd", false),
	famutil.Text("reservation_state", false),
	famutil.Text("source_path", false), {Name: "updated_at", Kind: famutil.KStamp},
}

// LifecycleEventCols is the eight-cell audit row.
var LifecycleEventCols = []famutil.Col{
	famutil.Num("id", false), famutil.Text("stage", false), famutil.Text("kind", false), famutil.Text("actor", false),
	famutil.Text("detail", false), famutil.Text("content_hash", false), famutil.Real("cost_usd", false),
	{Name: "created_at", Kind: famutil.KStamp},
}

const (
	workItemCreateSQL = `INSERT INTO lifecycle_work_item
	        (work_item_id, repo, proposal_path, workflow_name, workflow_version,
	         current_stage, mode)
	    VALUES ($1, $2, $3, $4, $5, $6, $7)`

	workItemIDByProposalSQL = `SELECT work_item_id FROM lifecycle_work_item
	                            WHERE repo = $1 AND proposal_path = $2`

	workItemIDByPRRefSQL = `SELECT work_item_id FROM lifecycle_work_item
	                         WHERE pr_ref = $1 ORDER BY id LIMIT 1`

	workItemSetStageSQL = `UPDATE lifecycle_work_item
	                          SET current_stage = $2, content_hash = $3, updated_at = now()
	                        WHERE work_item_id = $1`

	workItemSetPRRefSQL = `UPDATE lifecycle_work_item
	                          SET pr_ref = $2, updated_at = now() WHERE work_item_id = $1`

	workItemSetWorktreeSQL = `UPDATE lifecycle_work_item
	                             SET worktree = $2, updated_at = now() WHERE work_item_id = $1`

	workItemSetSubmitterSQL = `UPDATE lifecycle_work_item
	                              SET submitter = $2, updated_at = now() WHERE work_item_id = $1`

	workItemSetParentSQL = `UPDATE lifecycle_work_item
	                           SET parent_id = $2, updated_at = now() WHERE work_item_id = $1`

	// One level suffices: slices are leaf runs. An orphaned non-terminal child
	// keeps being scheduled and re-dispatches delegates forever -- observed
	// live, an abandoned parent whose slice looped leaking a container a round.
	workItemAbandonChildrenSQL = `UPDATE lifecycle_work_item
	                                 SET state = 'abandoned', pause_reason = '',
	                                     paused_state = '', updated_at = now()
	                               WHERE parent_id = $1 AND state <> ALL($2)`

	// One aggregate pass: total children, those terminal-accepted, and those
	// terminal NOT accepted. The foreach gate advances only when every slice
	// merged; any failed child means one never will, so the parent parks.
	workItemChildCountsSQL = `SELECT count(*),
	                                 count(*) FILTER (WHERE state = 'accepted'),
	                                 count(*) FILTER (WHERE state IN ('rejected', 'abandoned'))
	                            FROM lifecycle_work_item WHERE parent_id = $1`

	countActiveBySubmitterSQL = `SELECT count(*) FROM lifecycle_work_item
	                              WHERE submitter = $1 AND state = 'active'`

	// The window is a bound interval. The C spliced the seconds into the
	// statement text with snprintf, because a TEXT timestamp gave it no
	// interval arithmetic.
	countRecentBySubmitterSQL = `SELECT count(*) FROM lifecycle_work_item
	                              WHERE submitter = $1
	                                AND created_at >= now() - make_interval(secs => $2)`

	workItemSetTerminalSQL = `UPDATE lifecycle_work_item
	                             SET state = $2, pause_reason = '', paused_state = '',
	                                 updated_at = now()
	                           WHERE work_item_id = $1`

	workItemSetPauseSQL = `UPDATE lifecycle_work_item
	                          SET pause_reason = $2, paused_state = $3, updated_at = now()
	                        WHERE work_item_id = $1`

	workItemClearPauseSQL = `UPDATE lifecycle_work_item
	                            SET pause_reason = '', paused_state = '', updated_at = now()
	                          WHERE work_item_id = $1`

	// Compare-and-clear: clear the pause ONLY while the row still shows the
	// (pause_reason, current_stage) the caller observed, so two drivers of the
	// same parked item cannot both win.
	workItemClearPauseIfSQL = `UPDATE lifecycle_work_item
	                              SET pause_reason = '', paused_state = '', updated_at = now()
	                            WHERE work_item_id = $1 AND pause_reason = $2
	                              AND current_stage = $3`

	workItemAddCostSQL = `UPDATE lifecycle_work_item
	                         SET cum_cost_usd = cum_cost_usd + $2, updated_at = now()
	                       WHERE work_item_id = $1`

	workItemSetCostCapSQL = `UPDATE lifecycle_work_item
	                            SET work_item_max_cost_usd = $2, updated_at = now()
	                          WHERE work_item_id = $1`

	// RETURNING rather than an update-then-read: the incremented value is the
	// answer, and reading it back separately could report another writer's.
	workItemIncOverrideSQL = `UPDATE lifecycle_work_item
	                             SET override_count = override_count + 1, updated_at = now()
	                           WHERE work_item_id = $1
	                       RETURNING override_count`

	// The backstop reaper. Only autonomous runs in a runaway/failure park are
	// eligible; a human-review park is a legitimate wait.
	workItemReapStaleParksSQL = `UPDATE lifecycle_work_item
	                                SET state = 'abandoned', updated_at = now()
	                              WHERE state = 'active' AND mode = 'autonomous'
	                                AND pause_reason = ANY($1)
	                                AND updated_at < now() - make_interval(secs => $2)`

	lifecycleEventAddSQL = `INSERT INTO lifecycle_event
	        (work_item_id, stage, kind, actor, detail, content_hash, cost_usd)
	    VALUES ($1, $2, $3, $4, $5, $6, $7)`

	stageAttemptIncSQL = `INSERT INTO lifecycle_stage_attempt (work_item_id, stage, attempts)
	                      VALUES ($1, $2, 1)
	                      ON CONFLICT (work_item_id, stage)
	                      DO UPDATE SET attempts = lifecycle_stage_attempt.attempts + 1
	                RETURNING attempts`

	stageAttemptResetSQL = `DELETE FROM lifecycle_stage_attempt
	                         WHERE work_item_id = $1 AND stage = $2`

	stageAttemptGetSQL = `SELECT attempts FROM lifecycle_stage_attempt
	                       WHERE work_item_id = $1 AND stage = $2`
)

// gateApplySQL is three statements sharing one guard.
//
// The SET clause varies by decision; the WHERE guard is identical in all three
// -- the row must still be parked exactly as the caller observed -- so it is
// written once.
const gateGuard = ` updated_at = now()
	              WHERE work_item_id = $2 AND current_stage = $3 AND content_hash = $4
	                AND pause_reason = 'pending_human'`

const (
	gateLoopbackSQL = `UPDATE lifecycle_work_item
	                      SET current_stage = $1, pause_reason = '', paused_state = '',` + gateGuard
	gateTerminalSQL = `UPDATE lifecycle_work_item
	                      SET state = $1, pause_reason = '', paused_state = '',` + gateGuard
	// Approve clears the pause only; the stage is unchanged. $1 is still bound
	// so the three statements take the same arguments.
	gateApproveSQL = `UPDATE lifecycle_work_item
	                     SET pause_reason = '', paused_state = '', content_hash = content_hash,` +
		gateGuard
)

func workItemCreate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	workflow := f[3]
	if workflow == "" {
		workflow = "build"
	}
	mode := f[6]
	if mode == "" {
		mode = "interactive"
	}
	if _, err := q.Exec(ctx, workItemCreateSQL, f[0], f[1], f[2], workflow, f[4], f[5], mode); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func workItemGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return famutil.ReadOne(ctx, q,
		`SELECT `+famutil.SelectList(WorkItemCols)+` FROM lifecycle_work_item WHERE work_item_id = $1`,
		WorkItemCols, f[0])
}

func lookupID(ctx context.Context, q store.Queryer, sql string, args ...any) (uint32, []string, error) {
	var id string
	switch err := q.QueryRow(ctx, sql, args...).Scan(&id); {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{id}, nil
}

func workItemIDByProposal(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	return lookupID(ctx, q, workItemIDByProposalSQL, f[0], f[1])
}

func workItemIDByPRRef(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return lookupID(ctx, q, workItemIDByPRRefSQL, f[0])
}

// setField is the shape of the seven simple setters.
func setField(ctx context.Context, q store.Queryer, sql string, args ...any) (uint32, []string, error) {
	if _, err := q.Exec(ctx, sql, args...); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func workItemSetStage(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return setField(ctx, q, workItemSetStageSQL, f[0], f[1], f[2])
}

func workItemSetPRRef(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return setField(ctx, q, workItemSetPRRefSQL, f[0], f[1])
}

func workItemSetWorktree(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return setField(ctx, q, workItemSetWorktreeSQL, f[0], f[1])
}

// workItemSetSubmitter fails closed on a row that does not exist: an update
// matching nothing would leave the item unattributed while reporting success.
func workItemSetSubmitter(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, workItemSetSubmitterSQL, f[0], f[1])
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		return store.StatusFailed, nil, nil
	}
	return store.StatusOK, nil, nil
}

// workItemSetParent refuses a self-parent before the store does.
//
// The column carries a CHECK against it, so this is belt and braces -- but a
// constraint violation is an error the caller cannot act on, and "invalid" is.
func workItemSetParent(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" || f[0] == f[1] {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, workItemSetParentSQL, f[0], f[1])
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		return store.StatusFailed, nil, nil
	}
	return store.StatusOK, nil, nil
}
