package lifecycle

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

func workItemCountActive(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Scalar(ctx, q, countActiveBySubmitterSQL, f[0])
}

func workItemCountRecent(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	secs, ok := store.Atoi(f[1])
	if f[0] == "" || !ok || secs < 0 {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Scalar(ctx, q, countRecentBySubmitterSQL, f[0], secs)
}

// workItemSubmitCapped is op 14: create a work item, but only within the
// submitter's concurrency and rate caps.
//
// The cap check and the create are ONE transaction so concurrent submits from
// one principal serialise: the second blocks, and its count then sees the
// first's row. Otherwise a request burst exceeds the cap by its own size.
//
// Every step is fail-closed: a failed count or write rolls the whole thing
// back, so a partial, uncapped or unattributed run never escapes.
func workItemSubmitCapped(ctx context.Context, db store.DB, f []string) (uint32, []string, error) {
	workItemID, repo, proposalPath := f[0], f[1], f[2]
	workflowName, workflowVersion, startStage := f[3], f[4], f[5]
	submitter := f[6]
	maxActive, okMax := store.Atoi(f[7])
	rateMax, okRate := store.Atoi(f[8])
	rateSecs, okSecs := store.Atoi(f[9])
	if workItemID == "" || submitter == "" || !okMax || !okRate || !okSecs {
		return store.StatusInvalid, nil, nil
	}
	if startStage == "" {
		startStage = "intake"
	}

	tx, err := db.Begin(ctx)
	if err != nil {
		return 0, nil, err
	}
	defer func() { _ = tx.Rollback(ctx) }()

	capped := func(code int) (uint32, []string, error) {
		if err := tx.Commit(ctx); err != nil {
			return 0, nil, err
		}
		return store.StatusOK, []string{store.Itoa(code)}, nil
	}

	var active int64
	if err := tx.QueryRow(ctx, countActiveBySubmitterSQL, submitter).Scan(&active); err != nil {
		return 0, nil, err
	}
	if maxActive > 0 && active >= int64(maxActive) {
		return capped(submitConcurrencyCap)
	}
	if rateMax > 0 && rateSecs > 0 {
		var recent int64
		if err := tx.QueryRow(ctx, countRecentBySubmitterSQL, submitter, rateSecs).
			Scan(&recent); err != nil {
			return 0, nil, err
		}
		if recent >= int64(rateMax) {
			return capped(submitRateCap)
		}
	}

	workflow := workflowName
	if workflow == "" {
		workflow = "build"
	}
	if _, err := tx.Exec(ctx, workItemCreateSQL, workItemID, repo, proposalPath,
		workflow, workflowVersion, startStage, "autonomous"); err != nil {
		return 0, nil, err
	}
	tag, err := tx.Exec(ctx, workItemSetSubmitterSQL, workItemID, submitter)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		return store.StatusFailed, nil, nil
	}

	// A parity "create" event matching the interactive path, plus the
	// attributed, self-locating "submit" audit row.
	detail := "submit repo=" + repo + " proposal=" + proposalPath + " id=" + workItemID
	if _, err := tx.Exec(ctx, lifecycleEventAddSQL, workItemID, startStage, "create",
		submitter, workflowName, workflowVersion, 0.0); err != nil {
		return 0, nil, err
	}
	if _, err := tx.Exec(ctx, lifecycleEventAddSQL, workItemID, startStage, "submit",
		submitter, detail, "", 0.0); err != nil {
		return 0, nil, err
	}
	return capped(submitCreated)
}

func workItemSetTerminal(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return setField(ctx, q, workItemSetTerminalSQL, f[0], f[1])
}

// workItemGateApply is op 16: apply a human's gate decision.
//
// 1 means applied, 0 means the precondition no longer holds -- the row moved
// since the caller looked at it, which a caller turns into a 409 rather than an
// error.
func workItemGateApply(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	workItemID, expectStage, expectHash := f[0], f[1], f[2]
	newStage, terminalState := f[3], f[4]
	if workItemID == "" {
		return store.StatusInvalid, nil, nil
	}
	sql := gateApproveSQL
	variable := ""
	switch {
	case newStage != "":
		sql, variable = gateLoopbackSQL, newStage
	case terminalState != "":
		sql, variable = gateTerminalSQL, terminalState
	}
	tag, err := q.Exec(ctx, sql, variable, workItemID, expectStage, expectHash)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.Btoa(tag.RowsAffected() == 1)}, nil
}

func workItemSetPause(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return setField(ctx, q, workItemSetPauseSQL, f[0], f[1], f[2])
}

func workItemClearPause(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return setField(ctx, q, workItemClearPauseSQL, f[0])
}

func workItemClearPauseIf(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, workItemClearPauseIfSQL, f[0], f[1], f[2])
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.Btoa(tag.RowsAffected() == 1)}, nil
}

func workItemAddCost(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	cost, ok := store.Atof(f[1])
	if f[0] == "" || !ok || cost < 0 {
		return store.StatusInvalid, nil, nil
	}
	return setField(ctx, q, workItemAddCostSQL, f[0], cost)
}

func workItemSetCostCap(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	cap, ok := store.Atof(f[1])
	if f[0] == "" || !ok || cap < 0 {
		return store.StatusInvalid, nil, nil
	}
	return setField(ctx, q, workItemSetCostCapSQL, f[0], cap)
}

func workItemIncOverride(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var count int64
	switch err := q.QueryRow(ctx, workItemIncOverrideSQL, f[0]).Scan(&count); {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(count)}, nil
}

// workItemDelete removes the item and its history together.
//
// The three lifecycle tables have no foreign key between them, so this is three
// statements in one transaction: a partial failure must never leave an item row
// without its history, or history without its item.
func workItemDelete(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	for _, sql := range []string{
		`DELETE FROM lifecycle_event WHERE work_item_id = $1`,
		`DELETE FROM lifecycle_stage_attempt WHERE work_item_id = $1`,
		`DELETE FROM lifecycle_work_item WHERE work_item_id = $1`,
	} {
		if _, err := q.Exec(ctx, sql, f[0]); err != nil {
			return 0, nil, err
		}
	}
	return store.StatusOK, nil, nil
}

func workItemReapStaleParks(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	grace, ok := store.Atoi(f[0])
	if !ok || grace <= 0 {
		return store.StatusOK, []string{"0"}, nil
	}
	tag, err := q.Exec(ctx, workItemReapStaleParksSQL, reapableParkReasons, grace)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

// workItemRecordOutcome is op 32: everything one engine step decided, in one
// transaction.
//
// Every STATE write is checked and any failure abandons the whole outcome. The
// audit writes are not: an event that fails to append is a missing line in a
// log, where a state write that fails is a work item nobody can explain.
func workItemRecordOutcome(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	workItemID := f[0]
	disposition, okDisp := store.Atoi(f[1])
	cost, okCost := store.Atof(f[2])
	state, pauseReason, pauseStage := f[3], f[4], f[5]
	nextStage, prRef, parkReason := f[6], f[7], f[8]
	nodeID, eventKind, eventDetail, eventHash := f[9], f[10], f[11], f[12]
	abandonChildren, okAbandon := store.Atoi(f[13])
	if workItemID == "" || !okDisp || !okCost || !okAbandon {
		return store.StatusInvalid, nil, nil
	}
	switch disposition {
	case outcomePause, outcomeTerminal, outcomeAdvance:
	default:
		return store.StatusInvalid, nil, nil
	}

	if cost > 0 {
		if _, err := q.Exec(ctx, workItemAddCostSQL, workItemID, cost); err != nil {
			return 0, nil, err
		}
	}

	switch disposition {
	case outcomeTerminal:
		if _, err := q.Exec(ctx, workItemSetTerminalSQL, workItemID, state); err != nil {
			return 0, nil, err
		}
		if abandonChildren != 0 {
			// A no-op for a leaf slice, and not checked for the same reason:
			// having no children is not a failure.
			_, _ = q.Exec(ctx, workItemAbandonChildrenSQL, workItemID, terminalWorkItemStates)
		}
	case outcomePause:
		if _, err := q.Exec(ctx, workItemSetPauseSQL, workItemID, pauseReason, pauseStage); err != nil {
			return 0, nil, err
		}
	default:
		if _, err := q.Exec(ctx, workItemSetStageSQL, workItemID, nextStage, eventHash); err != nil {
			return 0, nil, err
		}
		if prRef != "" {
			if _, err := q.Exec(ctx, workItemSetPRRefSQL, workItemID, prRef); err != nil {
				return 0, nil, err
			}
		}
	}

	_, _ = q.Exec(ctx, lifecycleEventAddSQL, workItemID, nodeID, eventKind, "engine",
		eventDetail, eventHash, cost)

	if disposition == outcomeAdvance && parkReason != "" {
		// The step advanced and its own cost crossed the cap, so it parks
		// before the next stage and a human resumes with --budget-bump.
		if _, err := q.Exec(ctx, workItemSetPauseSQL, workItemID, parkReason, nextStage); err != nil {
			return 0, nil, err
		}
		_, _ = q.Exec(ctx, lifecycleEventAddSQL, workItemID, nextStage, "pause", "engine",
			parkReason, "", 0.0)
	}
	return store.StatusOK, nil, nil
}
