package lifecycle

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

func workItemAbandonChildren(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, workItemAbandonChildrenSQL, f[0], terminalWorkItemStates)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

func workItemChildCounts(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var total, accepted, failed int64
	if err := q.QueryRow(ctx, workItemChildCountsSQL, f[0]).
		Scan(&total, &accepted, &failed); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{
		store.I64toa(total), store.I64toa(accepted), store.I64toa(failed),
	}, nil
}

func workItemList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := store.Atoi(f[0])
	if !ok || max <= 0 || max > lifecycleListMax {
		return store.StatusInvalid, nil, nil
	}
	return famutil.ReadMany(ctx, q,
		`SELECT `+famutil.SelectList(WorkItemCols)+` FROM lifecycle_work_item
		  ORDER BY id DESC LIMIT $1`, WorkItemCols, max)
}

// workItemListLRU is op 26: staleness first.
//
// work_item_id breaks the tie on updated_at, which keeps the order total: a
// fresh fan-out stamps every child in one batch, so same-instant rows are the
// normal case rather than the exception.
func workItemListLRU(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := store.Atoi(f[0])
	if !ok || max <= 0 || max > lifecycleListMax {
		return store.StatusInvalid, nil, nil
	}
	return famutil.ReadMany(ctx, q,
		`SELECT `+famutil.SelectList(WorkItemCols)+` FROM lifecycle_work_item
		  ORDER BY updated_at ASC, work_item_id ASC LIMIT $1`, WorkItemCols, max)
}

func lifecycleEventAdd(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	cost, ok := store.Atof(f[6])
	if f[0] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	return setField(ctx, q, lifecycleEventAddSQL, f[0], f[1], f[2], f[3], f[4], f[5], cost)
}

func lifecycleEventList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := store.Atoi(f[1])
	if f[0] == "" || !ok || max <= 0 || max > lifecycleListMax {
		return store.StatusInvalid, nil, nil
	}
	return famutil.ReadMany(ctx, q,
		`SELECT `+famutil.SelectList(LifecycleEventCols)+` FROM lifecycle_event
		  WHERE work_item_id = $1 ORDER BY id ASC LIMIT $2`,
		LifecycleEventCols, f[0], max)
}

func stageAttemptInc(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" || f[1] == "" {
		return store.StatusInvalid, nil, nil
	}
	var attempts int64
	if err := q.QueryRow(ctx, stageAttemptIncSQL, f[0], f[1]).Scan(&attempts); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(attempts)}, nil
}

func stageAttemptReset(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" || f[1] == "" {
		return store.StatusInvalid, nil, nil
	}
	return setField(ctx, q, stageAttemptResetSQL, f[0], f[1])
}

// stageAttemptGet answers 0 for a stage never attempted: the caller compares it
// against a limit, and "no row" is zero attempts.
func stageAttemptGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" || f[1] == "" {
		return store.StatusInvalid, nil, nil
	}
	var attempts int64
	switch err := q.QueryRow(ctx, stageAttemptGetSQL, f[0], f[1]).Scan(&attempts); {
	case store.IsNoRows(err):
		return store.StatusOK, []string{"0"}, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(attempts)}, nil
}
