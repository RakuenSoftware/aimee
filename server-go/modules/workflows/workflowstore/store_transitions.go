package workflowstore

import (
	"context"
	"errors"
	"time"
)

// ---------------------------------------------------------------------------
// Transitions

func (s *Store) Move(ctx context.Context, workItemID, fromStage, toStage, kind, detail,
	contentHash string, costUSD float64) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeMove(ctx, workItemID, fromStage, toStage, kind, detail, contentHash, costUSD)
}

func (s *Store) RecordRetry(ctx context.Context, workItemID, stage, toStage, detail string,
	maxAttempts int, costUSD float64) (bool, error) {
	if err := s.ready(); err != nil {
		return false, err
	}
	if maxAttempts < 1 {
		return false, errors.New("retry limit must be positive")
	}
	parked, err := s.client.WfeRecordRetry(ctx, workItemID, stage, toStage, detail, maxAttempts,
		costUSD)
	if err != nil {
		return false, err
	}
	return parked == 1, nil
}

// Park records the stable pause reason as both item state and event detail.
// Call ParkWithDetail when an operator-safe diagnostic should accompany it.
func (s *Store) Park(ctx context.Context, workItemID, stage, reason string, costUSD float64) error {
	return s.ParkWithDetail(ctx, workItemID, stage, reason, reason, costUSD)
}

func (s *Store) ParkWithDetail(ctx context.Context, workItemID, stage, reason, detail string,
	costUSD float64) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeParkWithDetail(ctx, workItemID, stage, reason, detail, costUSD)
}

func (s *Store) Resume(ctx context.Context, workItemID string) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeResume(ctx, workItemID)
}

func (s *Store) Pause(ctx context.Context, workItemID string) error {
	item, err := s.WorkItem(ctx, workItemID)
	if err != nil {
		return err
	}
	return s.Park(ctx, workItemID, item.Stage, "manual", 0)
}

func (s *Store) Stop(ctx context.Context, workItemID string) error {
	_, err := s.StopTree(ctx, workItemID)
	return err
}

func (s *Store) StopTree(ctx context.Context, workItemID string) ([]string, error) {
	if err := s.ready(); err != nil {
		return nil, err
	}
	return s.client.WfeStopTree(ctx, workItemID, listCeiling)
}

func (s *Store) ReconcileOrphanedDescendants(ctx context.Context) ([]string, error) {
	if err := s.ready(); err != nil {
		return nil, err
	}
	return s.client.WfeReconcileOrphans(ctx, listCeiling)
}

func (s *Store) ResolveGate(ctx context.Context, workItemID, fromStage, toStage, decision,
	contentHash string) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeResolveGate(ctx, workItemID, fromStage, toStage, decision, contentHash)
}

func (s *Store) RejectGate(ctx context.Context, workItemID, stage, contentHash string) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeRejectGate(ctx, workItemID, stage, contentHash)
}

func (s *Store) Finish(ctx context.Context, workItemID, stage, state, detail,
	contentHash string, costUSD float64) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeFinish(ctx, workItemID, stage, state, detail, contentHash, costUSD)
}

func (s *Store) RecordRequestedChanges(ctx context.Context, workItemID, gate, planStage,
	planHash, feedbackHash, unresolved string, maxIterations, maxIdentical int,
	costUSD float64) (ReviewOutcome, error) {
	if err := s.ready(); err != nil {
		return ReviewOutcome{}, err
	}
	if maxIterations < 1 || maxIdentical < 1 {
		return ReviewOutcome{}, errors.New("review limits must be positive")
	}
	got, err := s.client.WfeRecordRequestedChanges(ctx, workItemID, gate, planStage, planHash,
		feedbackHash, unresolved, maxIterations, maxIdentical, costUSD)
	if err != nil {
		return ReviewOutcome{}, err
	}
	return ReviewOutcome{
		Attempts:         got.Attempts,
		IdenticalRepeats: got.IdenticalRepeats,
		Parked:           got.Parked == 1,
		PauseReason:      got.PauseReason,
	}, nil
}

// ---------------------------------------------------------------------------
// Sweeps

func (s *Store) ResumeTransient(ctx context.Context, reason string,
	olderThan time.Duration) (int64, error) {
	if err := s.ready(); err != nil {
		return 0, err
	}
	return s.client.WfeResumeTransient(ctx, reason, int(olderThan.Seconds()))
}

func (s *Store) ResumeReadyParents(ctx context.Context) (int64, error) {
	if err := s.ready(); err != nil {
		return 0, err
	}
	return s.client.WfeResumeReadyParents(ctx)
}

func (s *Store) ResumeWallCaps(ctx context.Context, maxResumes int) (int64, error) {
	if err := s.ready(); err != nil {
		return 0, err
	}
	return s.client.WfeResumeWallCaps(ctx, maxResumes)
}

func (s *Store) AbandonExhaustedWallCaps(ctx context.Context, maxResumes int,
	grace time.Duration) (int64, error) {
	if err := s.ready(); err != nil {
		return 0, err
	}
	return s.client.WfeAbandonExhaustedWallCaps(ctx, maxResumes, int(grace.Seconds()))
}

// ---------------------------------------------------------------------------
// Delegate jobs

func (s *Store) SaveWorkflowDelegateJob(ctx context.Context, key, workItemID string, id int,
	participant string) error {
	if err := s.ready(); err != nil {
		return err
	}
	return s.client.WfeDelegateJobSave(ctx, key, workItemID, int64(id), participant)
}

// TerminalDelegateJobs returns durable resource-plane jobs owned by workflow
// items that can no longer execute, and claims them in the same operation.
// Retaining the mapping until remote cancellation is acknowledged makes a crash
// between lifecycle commit and cancellation recoverable on the next fill.
func (s *Store) TerminalDelegateJobs(ctx context.Context) ([]DelegateJobMapping, error) {
	if err := s.ready(); err != nil {
		return nil, err
	}
	rows, err := s.client.WfeDelegateJobsTerminalClaim(ctx, terminalCancellationBatchSize)
	if err != nil {
		return nil, err
	}
	out := make([]DelegateJobMapping, 0, len(rows))
	for _, row := range rows {
		out = append(out, DelegateJobMapping{ExecutionKey: row.ExecutionKey, JobID: int(row.JobID)})
	}
	return out, nil
}
