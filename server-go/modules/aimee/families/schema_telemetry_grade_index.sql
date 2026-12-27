-- Append-only migration 59: partial index for execution grade recall.
-- executionGradeRecallSQL scans only graded task_outcome receipts; without a
-- partial index it sequentially scans tens of thousands of advisory guardrail
-- and failover rows on every call.
CREATE INDEX IF NOT EXISTS interaction_events_task_outcome_grades
  ON interaction_events (id DESC)
  WHERE event_type = 'task_outcome' AND actor = 'system'
    AND outcome IN ('tests_passed', 'tests_failed');
