package delegation

import (
	"context"
	"strings"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// The delegation family: the spawn tree, the agent-job queue, the replay
// reservation, the retry checkpoint and the learning store.
const (
	EventDelegation uint32 = 11781
	StageDelegation uint32 = 5

	opDelegationMessageRecord            uint32 = 1
	opDelegationSpawnRecord              uint32 = 2
	opDelegationSpawnComplete            uint32 = 3
	opDelegationSpawnPreempt             uint32 = 4
	opDelegationSpawnStatus              uint32 = 5
	opDelegationSpawnStopReason          uint32 = 6
	opDelegationSpawnIsStopped           uint32 = 7
	opDelegationSpawnIsCancelled         uint32 = 8
	opDelegationSpawnIsActive            uint32 = 9
	opDelegationSpawnCountTotal          uint32 = 10
	opDelegationSpawnFindRoot            uint32 = 11
	opDelegationSpawnCountDescendants    uint32 = 12
	opDelegationSpawnListActive          uint32 = 13
	opDelegationSpawnCancelByID          uint32 = 14
	opDelegationSpawnCancelRecursive     uint32 = 15
	opDelegationSpawnCancelStale         uint32 = 16
	opDelegateReservationGet             uint32 = 17
	opDelegateReservationAdopt           uint32 = 18
	opDelegateReservationSave            uint32 = 19
	opDelegateReservationForget          uint32 = 20
	opDelegateReservationForgetIfMatches uint32 = 21
	opDelegationCheckpointSave           uint32 = 22
	opDelegationCheckpointLoad           uint32 = 23
	opAgentJobCreate                     uint32 = 24
	opAgentJobUpdate                     uint32 = 25
	opAgentJobComplete                   uint32 = 26
	opAgentJobSetAgent                   uint32 = 27
	opAgentJobHeartbeat                  uint32 = 28
	opAgentJobHeartbeatExt               uint32 = 29
	opAgentJobIsCancelled                uint32 = 30
	opAgentJobClassifyStale              uint32 = 31
	opAgentJobGet                        uint32 = 32
	opAgentJobGetByParticipant           uint32 = 33
	opAgentJobHeartbeatIsStale           uint32 = 34
	opAgentJobTakeLease                  uint32 = 35
	opAgentJobListRecent                 uint32 = 36
	opAgentJobListRunningIDs             uint32 = 37
	opAgentJobCancelByID                 uint32 = 38
	opAgentJobCancelUnassigned           uint32 = 39
	opAgentJobCancelNonterminal          uint32 = 40
	opAgentJobCancelStale                uint32 = 41
	opAgentLogEntryList                  uint32 = 42
	opDelegateLearningRecord             uint32 = 43
	opDelegateLearningInjectPrompt       uint32 = 44
	opAgentJobCanonicalObservation       uint32 = 45
)

const (
	delegationListMax = 512
	// spawnStaleHours is how long a spawn may sit active before the sweep
	// cancels it.
	spawnStaleHours = 24
	// Bound retained exit observations; these are not automatic prompt authority.
	learningCap = 200
	// treeDepthMax bounds both recursive walks. The C had no bound: a cycle in
	// parent_delegation_id -- which nothing prevents on write -- made the CTE
	// recurse until the process gave up. A delegation tree is never remotely
	// this deep, so the cap only ever fires on corruption.
	treeDepthMax = 64
)

// liveSpawnStates are the spawn statuses a cancel or completion may act on.
var liveSpawnStates = []string{"active", "running"}

// liveJobStates are the agent-job statuses a cancel may act on.
var liveJobStates = []string{"pending", "running"}

const (
	spawnRecordSQL = `INSERT INTO delegation_spawns
	                      (delegation_id, parent_delegation_id, session_id, depth, role, status)
	                  VALUES ($1, $2, $3, $4, $5, 'running')`

	messageRecordSQL = `INSERT INTO delegation_messages (delegation_id, direction, content)
	                    VALUES ($1, $2, $3)`

	spawnCompleteSQL = `UPDATE delegation_spawns
	                       SET status = 'done', completed_at = now(), updated_at = now()
	                     WHERE delegation_id = $1 AND status = ANY($2)`

	spawnPreemptSQL = `UPDATE delegation_spawns
	                      SET status = 'preempted', completed_at = now(), updated_at = now()
	                    WHERE delegation_id = $1 AND status = ANY($2)`

	spawnStatusSQL = `SELECT status FROM delegation_spawns
	                   WHERE delegation_id = $1 ORDER BY id DESC LIMIT 1`

	spawnCountTotalSQL = `SELECT count(*) FROM delegation_spawns WHERE session_id = $1`

	// This one genuinely needs the depth guard, unlike the walks that collect
	// only ids. It carries an incrementing depth for the ORDER BY, so its rows
	// never repeat and UNION cannot dedupe a cycle away -- the bound is the only
	// thing that stops it.
	spawnFindRootSQL = `WITH RECURSIVE ancestors(delegation_id, parent_delegation_id, depth) AS (
	        SELECT delegation_id, parent_delegation_id, 0
	          FROM delegation_spawns WHERE delegation_id = $1
	        UNION ALL
	        SELECT s.delegation_id, s.parent_delegation_id, a.depth + 1
	          FROM delegation_spawns s
	          JOIN ancestors a ON s.delegation_id = a.parent_delegation_id
	         WHERE a.parent_delegation_id <> '' AND a.depth < $2
	    )
	    SELECT delegation_id FROM ancestors
	     ORDER BY (parent_delegation_id = '') DESC, depth DESC
	     LIMIT 1`

	// UNION rather than UNION ALL: on a tree the two are identical, and on a
	// cycle only one of them stops. The depth guard bounds it as well.
	spawnCountDescendantsSQL = `WITH RECURSIVE descendants(delegation_id, depth) AS (
	        SELECT delegation_id, 0 FROM delegation_spawns WHERE parent_delegation_id = $1
	        UNION
	        SELECT s.delegation_id, d.depth + 1
	          FROM delegation_spawns s
	          JOIN descendants d ON s.parent_delegation_id = d.delegation_id
	         WHERE d.depth < $2
	    )
	    SELECT count(*) FROM descendants`

	spawnListActiveSQL = `SELECT id FROM delegation_spawns
	                       WHERE status = ANY($1) ORDER BY id LIMIT $2`

	spawnCancelByIDSQL = `UPDATE delegation_spawns
	                         SET status = 'cancelled', completed_at = now(), updated_at = now()
	                       WHERE id = $1 AND status = ANY($2)`

	spawnCancelRecursiveSQL = `WITH RECURSIVE descendants(id, delegation_id, depth) AS (
	        SELECT id, delegation_id, 0 FROM delegation_spawns WHERE id = $1
	        UNION
	        SELECT s.id, s.delegation_id, d.depth + 1
	          FROM delegation_spawns s
	          JOIN descendants d ON s.parent_delegation_id = d.delegation_id
	         WHERE d.depth < $2
	    )
	    UPDATE delegation_spawns
	       SET status = 'cancelled', completed_at = now(), updated_at = now()
	     WHERE id IN (SELECT id FROM descendants) AND status = ANY($3)`

	spawnCancelStaleSQL = `UPDATE delegation_spawns
	                          SET status = 'cancelled', completed_at = now(), updated_at = now()
	                        WHERE status = ANY($1)
	                          AND created_at < now() - make_interval(hours => $2)`
)

// spawnFlag answers a yes/no question about a spawn's status as a 0/1 cell.
func spawnFlag(ctx context.Context, q store.Queryer, delegationID string,
	match func(string) bool) (uint32, []string, error) {
	if delegationID == "" {
		return store.StatusInvalid, nil, nil
	}
	var status string
	switch err := q.QueryRow(ctx, spawnStatusSQL, delegationID).Scan(&status); {
	case store.IsNoRows(err):
		// No spawn is not a stopped, cancelled or active spawn.
		return store.StatusOK, []string{"0"}, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{store.Btoa(match(status))}, nil
}

func isTerminalSpawn(status string) bool {
	switch status {
	case "done", "cancelled", "preempted", "failed":
		return true
	}
	return false
}

func delegationMessageRecord(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, messageRecordSQL, f[0], f[1], f[2]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func delegationSpawnRecord(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	depth, ok := store.Atoi64(f[3])
	if f[0] == "" || !ok || depth < 0 {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, spawnRecordSQL, f[0], f[1], f[2], depth, f[4]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func delegationSpawnComplete(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, spawnCompleteSQL, f[0], liveSpawnStates); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// delegationSpawnPreempt is op 4 and reports how many rows it moved.
func delegationSpawnPreempt(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, spawnPreemptSQL, f[0], liveSpawnStates)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

func delegationSpawnStatus(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var status string
	switch err := q.QueryRow(ctx, spawnStatusSQL, f[0]).Scan(&status); {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{status, "0"}, nil
}

// delegationSpawnStopReason is op 6: the status, but only when it is a stop.
func delegationSpawnStopReason(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var status string
	switch err := q.QueryRow(ctx, spawnStatusSQL, f[0]).Scan(&status); {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	if !isTerminalSpawn(status) {
		// Still running: there is no stop to give a reason for.
		return store.StatusMissing, nil, nil
	}
	return store.StatusOK, []string{status, "0"}, nil
}

func delegationSpawnCountTotal(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return scalar(ctx, q, spawnCountTotalSQL, f[0])
}

// delegationSpawnFindRoot is op 11: climb to the top of the spawn tree.
func delegationSpawnFindRoot(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var root string
	switch err := q.QueryRow(ctx, spawnFindRootSQL, f[0], treeDepthMax).Scan(&root); {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	if root == "" {
		return store.StatusMissing, nil, nil
	}
	return store.StatusOK, []string{root, "0"}, nil
}

func delegationSpawnCountDescendants(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusOK, []string{"0"}, nil
	}
	return scalar(ctx, q, spawnCountDescendantsSQL, f[0], treeDepthMax)
}

func delegationSpawnListActive(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := store.Atoi(f[0])
	if !ok || max <= 0 || max > delegationListMax {
		return store.StatusInvalid, nil, nil
	}
	return collectIDs(ctx, q, spawnListActiveSQL, liveSpawnStates, max)
}

func delegationSpawnCancelByID(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, spawnCancelByIDSQL, id, liveSpawnStates)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

// delegationSpawnCancelRecursive is op 15: cancel a spawn and everything under
// it, in one statement.
//
// The CTE collects the subtree by walking parent_delegation_id down from the
// requested row, and the outer UPDATE flips every collected row that is still
// live. One round trip and no application-side recursion.
func delegationSpawnCancelRecursive(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, spawnCancelRecursiveSQL, id, treeDepthMax, liveSpawnStates)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

func delegationSpawnCancelStale(ctx context.Context, q store.Queryer, _ []string) (uint32, []string, error) {
	tag, err := q.Exec(ctx, spawnCancelStaleSQL, liveSpawnStates, spawnStaleHours)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

// collectIDs runs a query returning one bigint column and flattens it.
func collectIDs(ctx context.Context, q store.Queryer, sql string, args ...any) (uint32, []string, error) {
	rows, err := q.Query(ctx, sql, args...)
	if err != nil {
		return 0, nil, err
	}
	defer rows.Close()
	var cells []string
	for rows.Next() {
		var id int64
		if err := rows.Scan(&id); err != nil {
			return 0, nil, err
		}
		cells = append(cells, store.I64toa(id))
	}
	if err := rows.Err(); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, cells, nil
}

// --- the replay reservation -------------------------------------------------------

const (
	// The reservation table is created by the Go control plane's migrations. A
	// server running without that plane still launches delegates; it just
	// cannot replay them. Reporting a miss keeps that degradation quiet and
	// safe rather than failing every launch, which is why the presence check
	// survives the port -- as a catalog lookup rather than a sqlite_master one.
	reservationPresentSQL = `SELECT to_regclass('lifecycle_delegate_job') IS NOT NULL`

	// job_id is stored NULL for an empty seat and rendered as the wire's 0.
	reservationGetSQL = `SELECT COALESCE(job_id, 0), participant_token
	                       FROM lifecycle_delegate_job
	                      WHERE execution_key = $1`

	// One UPDATE owns both the cardinality check and the key move, so there is
	// no read-then-write window in which a second seat can appear.
	reservationAdoptSQL = `UPDATE lifecycle_delegate_job
	                          SET execution_key = $1, updated_at = now()
	                        WHERE execution_key = (
	                                SELECT execution_key FROM lifecycle_delegate_job
	                                 WHERE work_item_id = $2 AND left(execution_key, $3) = $4
	                                   AND job_id IS NOT NULL
	                                 LIMIT 1)
	                          AND 1 = (
	                                SELECT count(*) FROM lifecycle_delegate_job
	                                 WHERE work_item_id = $2 AND left(execution_key, $3) = $4
	                                   AND job_id IS NOT NULL)
	                          AND NOT EXISTS (
	                                SELECT 1 FROM lifecycle_delegate_job WHERE execution_key = $1)
	                    RETURNING COALESCE(job_id, 0), participant_token`

	reservationSaveSQL = `INSERT INTO lifecycle_delegate_job
	                          (execution_key, job_id, work_item_id, participant_token)
	                      VALUES ($1, NULLIF($2::bigint, 0), $3, $4)
	                      ON CONFLICT (execution_key) DO UPDATE SET
	                          job_id = EXCLUDED.job_id,
	                          work_item_id = EXCLUDED.work_item_id,
	                          participant_token = EXCLUDED.participant_token,
	                          updated_at = now()`

	reservationForgetSQL = `DELETE FROM lifecycle_delegate_job WHERE execution_key = $1`

	// IS NOT DISTINCT FROM rather than =, because the caller may be forgetting
	// an EMPTY seat: it sends 0, the column holds NULL, and = is never true of a
	// null. Equality here would silently decline to forget exactly the seats
	// that most need clearing.
	reservationForgetIfMatchesSQL = `DELETE FROM lifecycle_delegate_job
	                                  WHERE execution_key = $1
	                                    AND job_id IS NOT DISTINCT FROM NULLIF($2::bigint, 0)`
)

func reservationPresent(ctx context.Context, q store.Queryer) (bool, error) {
	var present bool
	if err := q.QueryRow(ctx, reservationPresentSQL).Scan(&present); err != nil {
		return false, err
	}
	return present, nil
}

func delegateReservationGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	present, err := reservationPresent(ctx, q)
	if err != nil {
		return 0, nil, err
	}
	if !present {
		return store.StatusMissing, nil, nil
	}
	var jobID int64
	var token string
	switch err := q.QueryRow(ctx, reservationGetSQL, f[0]).Scan(&jobID, &token); {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	if jobID <= 0 {
		// A row whose job id is unusable is worse than no row: it would replay
		// a launch that can never be polled. Report a miss so the caller
		// launches and overwrites it.
		return store.StatusMissing, nil, nil
	}
	return store.StatusOK, []string{store.I64toa(jobID), token}, nil
}

// delegateReservationAdopt is op 18: take over the one legacy seat for a work
// item, if there is exactly one.
//
// The prefix is the execution key up to and including its last ':' -- the key
// without its content hash. Adoption only happens when that prefix matches
// EXACTLY ONE usable seat, so a grouped seat can never be guessed at.
func delegateReservationAdopt(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	executionKey, workItemID := f[0], f[1]
	if executionKey == "" || workItemID == "" {
		return store.StatusInvalid, nil, nil
	}
	sep := strings.LastIndex(executionKey, ":")
	if sep <= 0 || sep == len(executionKey)-1 {
		return store.StatusInvalid, nil, nil
	}
	prefix := executionKey[:sep+1]

	present, err := reservationPresent(ctx, q)
	if err != nil {
		return 0, nil, err
	}
	if !present {
		return store.StatusMissing, nil, nil
	}

	var jobID int64
	var token string
	switch err := q.QueryRow(ctx, reservationAdoptSQL,
		executionKey, workItemID, len(prefix), prefix).Scan(&jobID, &token); {
	case store.IsNoRows(err):
		// Either there was no seat, or there was more than one. Both mean
		// "do not adopt".
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	if jobID <= 0 {
		return store.StatusMissing, nil, nil
	}
	return store.StatusOK, []string{store.I64toa(jobID), token}, nil
}

func delegateReservationSave(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	jobID, ok := store.Atoi64(f[1])
	if f[0] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, reservationSaveSQL, f[0], jobID, f[2], f[3]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func delegateReservationForget(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, reservationForgetSQL, f[0]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// delegateReservationForgetIfMatches is op 21: drop the reservation only if it
// still points at the job the caller thinks it does.
func delegateReservationForgetIfMatches(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	jobID, ok := store.Atoi64(f[1])
	if f[0] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, reservationForgetIfMatchesSQL, f[0], jobID)
	if err != nil {
		return 0, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

// --- the retry checkpoint ----------------------------------------------------------

const (
	checkpointSaveSQL = `INSERT INTO delegation_checkpoint
	        (delegation_id, job_id, steps_completed, last_output, error, attempt)
	    VALUES ($1, $2, $3, $4, $5, $6)
	    ON CONFLICT (delegation_id) DO UPDATE SET
	        job_id = EXCLUDED.job_id,
	        steps_completed = EXCLUDED.steps_completed,
	        last_output = EXCLUDED.last_output,
	        error = EXCLUDED.error,
	        attempt = EXCLUDED.attempt`

	checkpointLoadSQL = `SELECT steps_completed, error, last_output
	                       FROM delegation_checkpoint WHERE delegation_id = $1`
)

func delegationCheckpointSave(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	attempt, ok := store.Atoi64(f[5])
	if f[0] == "" || !ok || attempt < 0 {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, checkpointSaveSQL, f[0], f[1], f[2], f[3], f[4], attempt); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

func delegationCheckpointLoad(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var steps, failure, lastOutput string
	switch err := q.QueryRow(ctx, checkpointLoadSQL, f[0]).Scan(&steps, &failure, &lastOutput); {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{steps, failure, lastOutput}, nil
}
