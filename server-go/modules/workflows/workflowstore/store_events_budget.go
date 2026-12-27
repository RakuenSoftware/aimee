package workflowstore

import (
	"context"
	"errors"
	"fmt"
	"math"
)

// ---------------------------------------------------------------------------
// Events

func (s *Store) Events(ctx context.Context, workItemID string, after int64, limit int) ([]Event, error) {
	if err := s.ready(); err != nil {
		return nil, err
	}
	if limit <= 0 || limit > listCeiling {
		limit = listCeiling
	}
	// The module returns a run's events oldest-first; `after` is a cursor the
	// caller advances. Filtering here rather than in the operation keeps the
	// operation the same one the daemon's own API uses.
	rows, err := s.client.LifecycleEventList(ctx, workItemID, listCeiling)
	if err != nil {
		return nil, err
	}
	events := make([]Event, 0, len(rows))
	for _, row := range rows {
		if row.ID <= after {
			continue
		}
		events = append(events, Event{
			ID:          row.ID,
			WorkItemID:  workItemID,
			Stage:       row.Stage,
			Kind:        row.Kind,
			Actor:       row.Actor,
			Detail:      row.Detail,
			ContentHash: row.ContentHash,
			CostUSD:     row.CostUSD,
			CreatedAt:   row.CreatedAt,
		})
		if len(events) >= limit {
			break
		}
	}
	return events, nil
}

func (s *Store) ExecutedTurnCount(ctx context.Context, workItemID string) (int, error) {
	if err := s.ready(); err != nil {
		return 0, err
	}
	return s.client.WfeExecutedTurnCount(ctx, workItemID)
}

func (s *Store) StageLoopCount(ctx context.Context, workItemID, stage string) (int, error) {
	if err := s.ready(); err != nil {
		return 0, err
	}
	return s.client.WfeStageLoopCount(ctx, workItemID, stage)
}

func (s *Store) StageAttemptCount(ctx context.Context, workItemID, stage string) (int, error) {
	if err := s.ready(); err != nil {
		return 0, err
	}
	return s.client.StageAttemptGet(ctx, workItemID, stage)
}

func (s *Store) LatestStageRetryDetail(ctx context.Context, workItemID, stage string) (string, error) {
	if err := s.ready(); err != nil {
		return "", err
	}
	return s.client.WfeLatestStageRetryDetail(ctx, workItemID, stage)
}

func (s *Store) RunnerFailuresSinceProgress(ctx context.Context, workItemID, stage string) (int, error) {
	if err := s.ready(); err != nil {
		return 0, err
	}
	return s.client.WfeRunnerFailuresSinceProgress(ctx, workItemID, stage)
}

func (s *Store) CapacityWaitsSinceProgress(ctx context.Context, workItemID, stage string) (int, error) {
	if err := s.ready(); err != nil {
		return 0, err
	}
	return s.client.WfeCapacityWaitsSinceProgress(ctx, workItemID, stage)
}

// ---------------------------------------------------------------------------
// Budget

func (s *Store) WorkflowBudget(ctx context.Context, workItemID string) (rootID string, spent,
	max float64, err error) {
	if err := s.ready(); err != nil {
		return "", 0, 0, err
	}
	totals, err := s.client.WfeBudgetTotals(ctx, workItemID)
	if err != nil {
		return "", 0, 0, err
	}
	return totals.RootID, totals.Spent, totals.MaxUSD, nil
}

func (s *Store) ReserveWorkflowBudget(ctx context.Context, workItemID,
	owner string) (BudgetReservation, error) {
	if err := s.ready(); err != nil {
		return BudgetReservation{}, err
	}
	if owner == "" {
		return BudgetReservation{}, errors.New("workflow budget reservation owner is required")
	}
	// The retry loop that used to be here is inside the operation now: a lost
	// race is discovered by an UPDATE matching zero rows INSIDE the module's
	// transaction, and only the process holding that transaction can decide to
	// try again.
	got, err := s.client.WfeBudgetReserve(ctx, workItemID, owner)
	if err != nil {
		return BudgetReservation{}, err
	}
	return BudgetReservation{
		RootID:     got.RootID,
		Amount:     got.Amount,
		MaxUSD:     got.MaxUSD,
		Allowed:    got.Allowed == 1,
		Busy:       got.Busy == 1,
		ReplayOnly: got.ReplayOnly == 1,
	}, nil
}

func (s *Store) ReconcileWorkflowBudget(ctx context.Context, workItemID, owner string,
	actual float64) (bool, error) {
	if err := s.ready(); err != nil {
		return false, err
	}
	if actual < 0 || math.IsNaN(actual) || math.IsInf(actual, 0) {
		return false, errors.New("workflow cost must be finite and non-negative")
	}
	// The module answers with whether the tree can AFFORD this cost, not with
	// whether it wrote it. The caller parks the tree when the answer is no, so
	// conflating the two would let an overspend through as "already recorded".
	allowed, err := s.client.WfeBudgetReconcile(ctx, workItemID, owner, actual)
	if err != nil {
		return false, err
	}
	return allowed == 1, nil
}

func (s *Store) ReleaseWorkflowBudget(ctx context.Context, workItemID, owner string) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeBudgetRelease(ctx, workItemID, owner)
}

func (s *Store) HeartbeatWorkflowBudget(ctx context.Context, workItemID, owner string) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeBudgetHeartbeat(ctx, workItemID, owner)
}

func (s *Store) ParkBudgetTree(ctx context.Context, rootID, completedItemID string,
	addedCost float64) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeParkBudgetTree(ctx, rootID, completedItemID, addedCost)
}

func (s *Store) ParkRunnerFailure(ctx context.Context, workItemID, stage, owner, reason,
	detail string, dispatched, costKnown bool, actual float64) error {
	if err := s.ready(); err != nil {
		return err
	}
	if actual < 0 || math.IsNaN(actual) || math.IsInf(actual, 0) {
		return errors.New("runner failure cost must be finite and non-negative")
	}
	// The store refuses this when its UPDATE matches no row, which has one
	// cause: the reservation this invocation held is no longer the one on the
	// row -- a sweep or another transition moved it while the runner was still
	// out. That is a recognised outcome, not a fault, and it used to say so.
	// Crossing the module boundary it became "refused with status 4", which
	// tells an operator reading the log nothing at all, so name it again here.
	if err := s.client.WfeParkRunnerFailure(ctx, workItemID, stage, owner, reason, detail,
		boolToInt(dispatched), boolToInt(costKnown), actual); err != nil {
		return fmt.Errorf("runner failure reservation changed concurrently "+
			"(work item %s, stage %s): %w", workItemID, stage, err)
	}
	return nil
}

func (s *Store) RecoverLostReplay(ctx context.Context, workItemID, stage,
	owner string) (redispatch bool, err error) {
	if err := s.ready(); err != nil {
		return false, err
	}
	again, err := s.client.WfeRecoverLostReplay(ctx, workItemID, stage, owner)
	if err != nil {
		return false, err
	}
	return again == 1, nil
}

func boolToInt(v bool) int {
	if v {
		return 1
	}
	return 0
}
