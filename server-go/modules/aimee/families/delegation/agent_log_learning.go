package delegation

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// --- the agent log -------------------------------------------------------------------

var agentLogCols = []col{
	text("agent_name", false), text("role", false), num("turns", false),
	num("tool_calls", false), boolint("success", false), num("confidence", false),
	num("prompt_tokens", false), num("completion_tokens", false), num("latency_ms", false),
	{Name: "created_at", Kind: kStamp},
}

func agentLogEntryList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := store.Atoi(f[1])
	if !ok || max <= 0 || max > delegationListMax {
		return store.StatusInvalid, nil, nil
	}
	list := selectList(agentLogCols)
	if f[0] == "" {
		return readMany(ctx, q,
			`SELECT `+list+` FROM agent_log ORDER BY id DESC LIMIT $1`, agentLogCols, max)
	}
	return readMany(ctx, q,
		`SELECT `+list+` FROM agent_log WHERE agent_name = $1 ORDER BY id DESC LIMIT $2`,
		agentLogCols, f[0], max)
}

// --- the learning store ----------------------------------------------------------------

const (
	learningCountSQL = `SELECT count(*) FROM delegate_learnings`

	// Evict the oldest of a review status. Two passes: reviewed and rejected
	// entries go first because they have already been acted on; only if the
	// store is still over cap does a pending one -- which nobody has looked at
	// yet -- get dropped.
	learningEvictSQL = `DELETE FROM delegate_learnings WHERE id IN (
	        SELECT id FROM delegate_learnings
	         WHERE review_status = ANY($1)
	         ORDER BY created_at ASC, id ASC
	         LIMIT $2)`

	learningRecordSQL = `INSERT INTO delegate_learnings
	        (session_id, role, failure_mode, lesson, evidence_json, confidence,
	         auto_applied, review_status)
	    VALUES ($1, $2, $3, $4, $5, $6, 0, 'pending')`
)

var (
	learningActedOn = []string{"reviewed", "rejected"}
	learningPending = []string{"pending"}
)

// evictLearnings keeps the store under its cap.
func evictLearnings(ctx context.Context, q store.Queryer) error {
	var count int64
	if err := q.QueryRow(ctx, learningCountSQL).Scan(&count); err != nil {
		return err
	}
	if count <= learningCap {
		return nil
	}
	if _, err := q.Exec(ctx, learningEvictSQL, learningActedOn, count-learningCap); err != nil {
		return err
	}
	if err := q.QueryRow(ctx, learningCountSQL).Scan(&count); err != nil {
		return err
	}
	if count <= learningCap {
		return nil
	}
	_, err := q.Exec(ctx, learningEvictSQL, learningPending, count-learningCap)
	return err
}

func delegateLearningRecord(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	confidence, ok := store.Atof(f[5])
	if !ok || confidence < 0 || confidence > 1 {
		return store.StatusInvalid, nil, nil
	}
	evidence := f[4]
	if evidence == "" {
		evidence = "{}"
	}
	if err := evictLearnings(ctx, q); err != nil {
		return 0, nil, err
	}
	if _, err := q.Exec(ctx, learningRecordSQL, f[0], f[1], f[2], f[3], evidence, confidence); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// Op 44 is a wire-compatible tombstone. Its role-only query had neither owner
// nor project authority and promoted pending observations into instructions.
// Reviewed procedure reuse belongs to the canonical memory context owner.
func delegateLearningInjectPrompt(_ context.Context, _ store.Queryer, _ []string) (uint32, []string, error) {
	return store.StatusInvalid, nil, nil
}

// Delegation is the family, ready to be bound to kind 11781.
var Delegation = store.Family{
	Name:  "delegation",
	Event: EventDelegation,
	Stage: StageDelegation,
	Ops: map[uint32]store.Op{
		opDelegationMessageRecord:   {Name: "delegation_message_record", Args: 3, Tx: true, Run: delegationMessageRecord},
		opDelegationSpawnRecord:     {Name: "delegation_spawn_record", Args: 5, Tx: true, Run: delegationSpawnRecord},
		opDelegationSpawnComplete:   {Name: "delegation_spawn_complete", Args: 1, Tx: true, Run: delegationSpawnComplete},
		opDelegationSpawnPreempt:    {Name: "delegation_spawn_preempt", Args: 1, Tx: true, Run: delegationSpawnPreempt},
		opDelegationSpawnStatus:     {Name: "delegation_spawn_status", Cells: 2, Args: 1, Run: delegationSpawnStatus},
		opDelegationSpawnStopReason: {Name: "delegation_spawn_stop_reason", Cells: 2, Args: 1, Run: delegationSpawnStopReason},
		opDelegationSpawnIsStopped: {Name: "delegation_spawn_is_stopped", Args: 1,
			Run: func(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
				return spawnFlag(ctx, q, f[0], isTerminalSpawn)
			}},
		opDelegationSpawnIsCancelled: {Name: "delegation_spawn_is_cancelled", Args: 1,
			Run: func(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
				return spawnFlag(ctx, q, f[0], func(s string) bool { return s == "cancelled" })
			}},
		opDelegationSpawnIsActive: {Name: "delegation_spawn_is_active", Args: 1,
			Run: func(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
				return spawnFlag(ctx, q, f[0], func(s string) bool {
					return s == "active" || s == "running"
				})
			}},
		opDelegationSpawnCountTotal:          {Name: "delegation_spawn_count_total", Args: 1, Run: delegationSpawnCountTotal},
		opDelegationSpawnFindRoot:            {Name: "delegation_spawn_find_root", Cells: 2, Args: 1, Run: delegationSpawnFindRoot},
		opDelegationSpawnCountDescendants:    {Name: "delegation_spawn_count_descendants", Args: 1, Run: delegationSpawnCountDescendants},
		opDelegationSpawnListActive:          {Name: "delegation_spawn_list_active", Cells: 1, Args: 1, Run: delegationSpawnListActive},
		opDelegationSpawnCancelByID:          {Name: "delegation_spawn_cancel_by_id", Args: 1, Tx: true, Run: delegationSpawnCancelByID},
		opDelegationSpawnCancelRecursive:     {Name: "delegation_spawn_cancel_recursive", Args: 1, Tx: true, Run: delegationSpawnCancelRecursive},
		opDelegationSpawnCancelStale:         {Name: "delegation_spawn_cancel_stale", Args: 0, Tx: true, Run: delegationSpawnCancelStale},
		opDelegateReservationGet:             {Name: "delegate_reservation_get", Cells: 2, Args: 1, Run: delegateReservationGet},
		opDelegateReservationAdopt:           {Name: "delegate_reservation_adopt", Cells: 2, Args: 2, Tx: true, Run: delegateReservationAdopt},
		opDelegateReservationSave:            {Name: "delegate_reservation_save", Args: 4, Tx: true, Run: delegateReservationSave},
		opDelegateReservationForget:          {Name: "delegate_reservation_forget", Args: 1, Tx: true, Run: delegateReservationForget},
		opDelegateReservationForgetIfMatches: {Name: "delegate_reservation_forget_if_matches", Args: 2, Tx: true, Run: delegateReservationForgetIfMatches},
		opDelegationCheckpointSave:           {Name: "delegation_checkpoint_save", Args: 6, Tx: true, Run: delegationCheckpointSave},
		opDelegationCheckpointLoad:           {Name: "delegation_checkpoint_load", Cells: 3, Args: 1, Run: delegationCheckpointLoad},
		opAgentJobCanonicalObservation:       {Name: "agent_job_canonical_observation", Args: 2, Cells: 1, Tx: true, HostOnly: true, Timeout: store.CanonicalHistoryTimeout, Run: agentJobCanonicalObservation},
		opAgentJobCreate:                     {Name: "agent_job_create", Args: 4, Tx: true, Run: agentJobCreate},
		opAgentJobUpdate:                     {Name: "agent_job_update", Args: 4, Tx: true, Run: agentJobUpdate},
		opAgentJobComplete:                   {Name: "agent_job_complete", Args: 6, Tx: true, Run: agentJobComplete},
		opAgentJobSetAgent:                   {Name: "agent_job_set_agent", Args: 2, Tx: true, Run: agentJobSetAgent},
		opAgentJobHeartbeat:                  {Name: "agent_job_heartbeat", Args: 1, Tx: true, Run: agentJobHeartbeat},
		opAgentJobHeartbeatExt:               {Name: "agent_job_heartbeat_ext", Args: 3, Tx: true, Run: agentJobHeartbeatExt},
		opAgentJobIsCancelled:                {Name: "agent_job_is_cancelled", Args: 1, Run: agentJobIsCancelled},
		opAgentJobClassifyStale:              {Name: "agent_job_classify_stale", Cells: 2, Args: 3, Run: agentJobClassifyStale},
		opAgentJobGet:                        {Name: "agent_job_get", Cells: 16, Args: 1, Run: agentJobGet},
		opAgentJobGetByParticipant:           {Name: "agent_job_get_by_participant", Cells: 16, Args: 1, Run: agentJobGetByParticipant},
		opAgentJobHeartbeatIsStale:           {Name: "agent_job_heartbeat_is_stale", Args: 2, Run: agentJobHeartbeatIsStale},
		opAgentJobTakeLease:                  {Name: "agent_job_take_lease", Args: 2, Tx: true, Run: agentJobTakeLease},
		opAgentJobListRecent:                 {Name: "agent_job_list_recent", Cells: len(agentJobCols), Args: 2, Run: agentJobListRecent},
		opAgentJobListRunningIDs:             {Name: "agent_job_list_running_ids", Cells: 1, Args: 1, Run: agentJobListRunningIDs},
		opAgentJobCancelByID:                 {Name: "agent_job_cancel_by_id", Args: 2, Tx: true, Run: agentJobCancelByID},
		opAgentJobCancelUnassigned:           {Name: "agent_job_cancel_unassigned", Args: 3, Tx: true, Run: agentJobCancelUnassigned},
		opAgentJobCancelNonterminal:          {Name: "agent_job_cancel_nonterminal_on_restart", Args: 1, Tx: true, Run: agentJobCancelNonterminal},
		opAgentJobCancelStale:                {Name: "agent_job_cancel_stale", Args: 2, Tx: true, Run: agentJobCancelStale},
		opAgentLogEntryList:                  {Name: "agent_log_entry_list", Cells: len(agentLogCols), Args: 2, Run: agentLogEntryList},
		opDelegateLearningRecord:             {Name: "delegate_learning_record", Args: 6, Tx: true, Run: delegateLearningRecord},
		opDelegateLearningInjectPrompt:       {Name: "delegate_learning_inject_prompt", Args: 3, Run: delegateLearningInjectPrompt},
	},
}
