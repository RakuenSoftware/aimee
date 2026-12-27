package delegation

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

// --- agent jobs --------------------------------------------------------------------

// agentJobColumns is the sixteen-cell row a job read answers with.
const agentJobColumns = `id, role, prompt, agent_name, participant_token, status, result,
	    cursor, lease_owner,
	    coalesce(to_char(heartbeat_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS'), ''),
	    current_tool, api_call_count, cost_usd, cost_known,
	    to_char(created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS'),
	    to_char(updated_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS')`

// agentJobLightColumns is agentJobColumns with prompt and result blanked. Same
// arity, so the reply decodes identically -- the caller that passed
// include_heavy = 0 simply reads empty strings there, which is what the C did.
const agentJobLightColumns = `id, role, '' AS prompt, agent_name, participant_token, status,
	    '' AS result, cursor, lease_owner,
	    coalesce(to_char(heartbeat_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS'), ''),
	    current_tool, api_call_count, cost_usd, cost_known,
	    to_char(created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS'),
	    to_char(updated_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS')`

var agentJobCols = []col{
	num("id", false), text("role", false), text("prompt", false), text("agent_name", false),
	text("participant_token", false), text("status", false), text("result", false),
	text("cursor", false), text("lease_owner", false),
	{Name: "heartbeat_at", Kind: kNullStamp}, text("current_tool", false),
	num("api_call_count", false), real_("cost_usd", false), num("cost_known", false),
	{Name: "created_at", Kind: kStamp}, {Name: "updated_at", Kind: kStamp},
}

const (
	// The participant token is minted here, not supplied: it is a bearer
	// capability -- db1_agent_job_get_by_participant() returns the job to
	// whoever presents it -- so it has to be unguessable, and it carries a
	// unique index that a caller-supplied string would collide on.
	agentJobCreateSQL = `INSERT INTO agent_jobs (role, prompt, agent_name, participant_token, status)
	                     VALUES ($1, $2, $3, replace(gen_random_uuid()::text || gen_random_uuid()::text, '-', ''), 'pending')
	                     RETURNING id`

	agentJobUpdateSQL = `UPDATE agent_jobs
	                        SET status = $2, cursor = $3, result = $4, updated_at = now()
	                      WHERE id = $1`

	agentJobCompleteSQL = `UPDATE agent_jobs
	                          SET status = $2, cursor = $3, result = $4,
	                              cost_known = $5, cost_usd = $6, updated_at = now()
	                        WHERE id = $1`

	agentJobSetAgentSQL = `UPDATE agent_jobs SET agent_name = $2, updated_at = now() WHERE id = $1`

	agentJobHeartbeatSQL = `UPDATE agent_jobs
	                           SET heartbeat_at = now(), updated_at = now() WHERE id = $1`

	agentJobHeartbeatExtSQL = `UPDATE agent_jobs
	                              SET heartbeat_at = now(), current_tool = $2,
	                                  api_call_count = $3, updated_at = now()
	                            WHERE id = $1`

	agentJobStatusSQL = `SELECT status FROM agent_jobs WHERE id = $1`

	agentJobGetSQL = `SELECT ` + agentJobColumns + ` FROM agent_jobs WHERE id = $1`

	agentJobByParticipantSQL = `SELECT ` + agentJobColumns + `
	                              FROM agent_jobs WHERE participant_token = $1`

	agentJobListRecentSQL = `SELECT ` + agentJobColumns + `
	                           FROM agent_jobs ORDER BY created_at DESC, id DESC LIMIT $1`

	agentJobListRecentLightSQL = `SELECT ` + agentJobLightColumns + `
	                           FROM agent_jobs ORDER BY created_at DESC, id DESC LIMIT $1`

	agentJobListRunningSQL = `SELECT id FROM agent_jobs
	                           WHERE status = 'running' ORDER BY id LIMIT $1`

	// RETURNING rather than a row count. On the C's process-wide connection
	// sqlite3_changes() was connection-global, so another worker could replace
	// the count between the step and the read -- making a successful claim
	// report failure. Reading the returned row keeps the decision tied to this
	// statement, and that reasoning holds here too.
	agentJobTakeLeaseSQL = `UPDATE agent_jobs
	                           SET status = 'running', lease_owner = $2,
	                               heartbeat_at = now(), updated_at = now()
	                         WHERE id = $1 AND status = 'pending'
	                     RETURNING id`

	agentJobCancelByIDSQL = `UPDATE agent_jobs
	                            SET status = 'cancelled', cancelled_at = now(),
	                                cancel_reason = $2,
	                                result = CASE WHEN result = '' THEN $3 ELSE result END,
	                                updated_at = now()
	                          WHERE id = $1 AND status = ANY($4)`

	// The other half of the lease race, and RETURNING for the same reason.
	agentJobCancelUnassignedSQL = `UPDATE agent_jobs
	                                  SET status = 'cancelled', cancelled_at = now(),
	                                      cancel_reason = $2, updated_at = now()
	                                WHERE id = $1
	                                  AND (status = 'pending'
	                                       OR (status = 'running' AND btrim(agent_name) = ''))
	                                  AND coalesce(heartbeat_at, created_at)
	                                      <= now() - make_interval(secs => $3)
	                            RETURNING id`

	agentJobCancelNonterminalSQL = `UPDATE agent_jobs
	                                   SET status = 'cancelled', cancelled_at = now(),
	                                       cancel_reason = $1,
	                                       result = CASE WHEN result = ''
	                                                     THEN 'cancelled: ' || $1
	                                                     ELSE result END,
	                                       updated_at = now()
	                                 WHERE status = ANY($2)`

	agentJobCancelStaleSQL = `UPDATE agent_jobs
	                             SET status = 'cancelled', cancelled_at = now(),
	                                 cancel_reason = $1,
	                                 result = CASE WHEN result = '' THEN $2 ELSE result END,
	                                 updated_at = now()
	                           WHERE status = 'running'
	                             AND created_at < now() - make_interval(secs => $3)`

	// The caller supplies the heartbeat as text and an age in minutes, so the
	// comparison is done in the database against its own clock. The C built
	// this statement with snprintf because a TEXT column gave it no interval.
	heartbeatIsStaleSQL = `SELECT $1::timestamptz + make_interval(mins => $2) < now()`
)

func agentJobCreate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	// f[3] is the caller's lease owner. The C ignored it here and so does this:
	// a lease is taken through agent_job_take_lease, which is what writes the
	// lease_owner column.
	var id int64
	if err := q.QueryRow(ctx, agentJobCreateSQL, f[0], f[1], f[2]).Scan(&id); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(id)}, nil
}

func agentJobUpdate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, agentJobUpdateSQL, id, f[1], f[2], f[3]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func agentJobComplete(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, okID := store.Atoi64(f[0])
	// Match the native db1-fields-v2 contract: id, status, cursor, result,
	// has_cost, cost_usd. Result is arbitrary text, never an API-call count.
	cursor, okCursor := store.Atoi64(f[2])
	costKnown, okKnown := store.Atoi64(f[4])
	cost, okCost := store.Atof(f[5])
	if !okID || id <= 0 || !okCursor || cursor < 0 || !okCost || cost < 0 || !okKnown || (costKnown != 0 && costKnown != 1) {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, agentJobCompleteSQL, id, f[1], f[2], f[3], costKnown, cost); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func agentJobSetAgent(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, agentJobSetAgentSQL, id, f[1]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func agentJobHeartbeat(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, agentJobHeartbeatSQL, id); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func agentJobHeartbeatExt(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, okID := store.Atoi64(f[0])
	apiCalls, okCalls := store.Atoi64(f[2])
	if !okID || id <= 0 || !okCalls {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, agentJobHeartbeatExtSQL, id, f[1], apiCalls); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func agentJobIsCancelled(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	var status string
	switch err := q.QueryRow(ctx, agentJobStatusSQL, id).Scan(&status); {
	case store.IsNoRows(err):
		return store.StatusOK, []string{"0"}, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{store.Btoa(status == "cancelled")}, nil
}

// agentJobClassifyStale is op 31: is this job's heartbeat older than the age.
// Final-response turns are model waits, not external tool calls: keep them
// long enough for a slow completion even under an aggressive idle threshold.
// A review role gets a shorter in-tool threshold than the caller's default.
const (
	finalResponseMinStaleSecs = 300
	reviewInToolStaleSecs     = 240
)

const agentJobClassifyStaleSQL = `SELECT role, current_tool,
                                         COALESCE(EXTRACT(EPOCH FROM (now() - heartbeat_at)), 0)
                                  FROM agent_jobs WHERE id = $1`

// staleThresholdSecs mirrors the C: which threshold applies depends on what the
// job is waiting for, not only on how long it has waited.
func staleThresholdSecs(role, tool string, idleSecs, inToolSecs int) int {
	switch {
	case tool == "":
		return idleSecs
	case tool == "final_response":
		return max(idleSecs, finalResponseMinStaleSecs)
	case tool == "model":
		return idleSecs
	case role == "review" && inToolSecs > reviewInToolStaleSecs:
		return reviewInToolStaleSecs
	}
	return inToolSecs
}

// agentJobClassifyStale replies with the state NAME and, as the rc cell, 1 when
// that state is stale. A job that is absent, or has never beaten, reads as
// fresh with an empty name -- as it did in C, where a NULL heartbeat produced
// an age of zero.
func agentJobClassifyStale(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	jobID, ok := store.Atoi64(f[0])
	if !ok || jobID <= 0 {
		return store.StatusOK, []string{"", "0"}, nil
	}
	idleSecs, idleOK := store.Atoi(f[1])
	inToolSecs, toolOK := store.Atoi(f[2])
	if !idleOK || !toolOK {
		return store.StatusOK, []string{"", "0"}, nil
	}

	var role, tool string
	var ageSecs float64
	switch err := q.QueryRow(ctx, agentJobClassifyStaleSQL, jobID).Scan(&role, &tool, &ageSecs); {
	case store.IsNoRows(err):
		return store.StatusOK, []string{"", "0"}, nil
	case err != nil:
		return store.StatusOK, []string{"", "0"}, nil
	}

	if ageSecs <= float64(staleThresholdSecs(role, tool, idleSecs, inToolSecs)) {
		return store.StatusOK, []string{"fresh", "0"}, nil
	}
	switch {
	case tool == "final_response":
		return store.StatusOK, []string{"final_response", "1"}, nil
	case tool == "model":
		return store.StatusOK, []string{"model", "1"}, nil
	case tool != "":
		return store.StatusOK, []string{"in_tool", "1"}, nil
	}
	return store.StatusOK, []string{"idle", "1"}, nil
}

func agentJobHeartbeatIsStale(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	return heartbeatStale(ctx, q, f[0], f[1])
}

// heartbeatStale answers whether a heartbeat plus an age has already passed.
//
// An absent heartbeat is NOT stale: a job that has never beaten has not gone
// quiet, it has not started, and cancelling it here would race the worker that
// is about to take its lease.
func heartbeatStale(ctx context.Context, q store.Queryer, heartbeat, minutes string) (uint32, []string, error) {
	staleMinutes, ok := store.Atoi(minutes)
	if heartbeat == "" || !ok || staleMinutes < 0 {
		return store.StatusOK, []string{"0"}, nil
	}
	var stale bool
	if err := q.QueryRow(ctx, heartbeatIsStaleSQL, heartbeat, staleMinutes).Scan(&stale); err != nil {
		// A heartbeat that will not parse is not a staleness verdict.
		return store.StatusOK, []string{"0"}, nil
	}
	return store.StatusOK, []string{store.Btoa(stale)}, nil
}

func agentJobGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	return readOne(ctx, q, agentJobGetSQL, agentJobCols, id)
}

func agentJobGetByParticipant(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return readOne(ctx, q, agentJobByParticipantSQL, agentJobCols, f[0])
}

// agentJobTakeLease is op 35: claim a pending job.
func agentJobTakeLease(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	var claimed int64
	switch err := q.QueryRow(ctx, agentJobTakeLeaseSQL, id, f[1]).Scan(&claimed); {
	case store.IsNoRows(err):
		// Someone else holds it, or it is not pending.
		return store.StatusFailed, nil, nil
	case err != nil:
		return 0, nil, err
	}
	if claimed != id {
		return store.StatusFailed, nil, nil
	}
	return store.StatusOK, nil, nil
}

func agentJobListRecent(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := store.Atoi(f[0])
	if !ok || max <= 0 || max > delegationListMax {
		return store.StatusInvalid, nil, nil
	}
	// prompt and result are the heavy columns. A caller that does not need them
	// says so, and gets empty strings rather than a reply that can overrun the
	// operation's 1 MiB cap.
	heavy, ok := store.Atoi(f[1])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	sql := agentJobListRecentLightSQL
	if heavy != 0 {
		sql = agentJobListRecentSQL
	}
	return readMany(ctx, q, sql, agentJobCols, max)
}

func agentJobListRunningIDs(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := store.Atoi(f[0])
	if !ok || max <= 0 || max > delegationListMax {
		return store.StatusInvalid, nil, nil
	}
	return famutil.CollectIDs(ctx, q, agentJobListRunningSQL, max)
}

func agentJobCancelByID(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusOK, []string{"0"}, nil
	}
	reason := f[1]
	if reason == "" {
		reason = "cancelled"
	}
	tag, err := q.Exec(ctx, agentJobCancelByIDSQL, id, f[1], "cancelled: "+reason, liveJobStates)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

// agentJobCancelUnassigned is op 39: cancel a job nobody has picked up.
//
// 1 means this call cancelled it, 0 means it did not. The distinction matters:
// the caller uses it to decide whether the job is still someone else's to run.
func agentJobCancelUnassigned(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, okID := store.Atoi64(f[0])
	minAge, okAge := store.Atoi(f[2])
	if !okID || id <= 0 || !okAge || minAge < 0 {
		return store.StatusInvalid, nil, nil
	}
	reason := f[1]
	if reason == "" {
		reason = "unassigned delegate lease expired"
	}
	var cancelled int64
	switch err := q.QueryRow(ctx, agentJobCancelUnassignedSQL, id, reason, minAge).Scan(&cancelled); {
	case store.IsNoRows(err):
		return store.StatusOK, []string{"0"}, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{store.Btoa(cancelled == id)}, nil
}

func agentJobCancelNonterminal(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	reason := f[0]
	if reason == "" {
		reason = "orphaned by server restart"
	}
	tag, err := q.Exec(ctx, agentJobCancelNonterminalSQL, reason, liveJobStates)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

func agentJobCancelStale(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	threshold, ok := store.Atoi(f[0])
	if !ok || threshold < 0 {
		return store.StatusOK, []string{"0"}, nil
	}
	reason := f[1]
	if reason == "" {
		reason = "orphan cleanup"
	}
	tag, err := q.Exec(ctx, agentJobCancelStaleSQL, reason, "cancelled: "+reason, threshold)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}
