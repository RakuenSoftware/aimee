package runtime

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

// --- context snapshots ------------------------------------------------------------

const (
	contextSnapshotInsertSQL = `INSERT INTO context_snapshots
	                                (session_id, memory_id, relevance_score)
	                            VALUES ($1, $2, $3)`

	// How many memories have been sampled at least this many times.
	contextSnapshotCountMinSQL = `SELECT COUNT(*) FROM (
	                                  SELECT memory_id FROM context_snapshots
	                                   GROUP BY memory_id HAVING COUNT(*) >= $1) enough`

	contextSnapshotIDsMinSQL = `SELECT memory_id FROM context_snapshots
	                             GROUP BY memory_id HAVING COUNT(*) >= $1
	                             ORDER BY COUNT(*) DESC, memory_id
	                             LIMIT $2`

	contextSnapshotCountForMemorySQL = `SELECT COUNT(*) FROM context_snapshots
	                                     WHERE memory_id = $1`

	// The sessions a memory has been sampled in. DISTINCT with the ordering
	// column in the list, so it is a question PostgreSQL can answer.
	contextSnapshotSessionsSQL = `SELECT DISTINCT session_id FROM context_snapshots
	                               WHERE memory_id = $1
	                               ORDER BY session_id LIMIT $2`

	contextSnapshotHasMemorySQL = `SELECT EXISTS (
	                                   SELECT 1 FROM context_snapshots WHERE memory_id = $1)`

	contextSnapshotInsertTurnSQL = `INSERT INTO context_activation_events
	                                    (session_id, memory_id, relevance_score, turn_index)
	                                VALUES ($1, $2, $3, $4)`

	contextActivationAdvanceSQL = `INSERT INTO context_activation_turns (session_id, current_turn)
	                               VALUES ($1, 1)
	                               ON CONFLICT (session_id) DO UPDATE
	                                  SET current_turn = context_activation_turns.current_turn + 1
	                               RETURNING current_turn`

	// The activation state of one conversation: for each unit ever injected in
	// this session, the most recent turn it fired on.
	contextSnapshotActivationSQL = `SELECT memory_id, MAX(turn_index) AS last_turn
	                                  FROM context_activation_events
	                                 WHERE session_id = $1
	                                 GROUP BY memory_id
	                                 ORDER BY last_turn DESC, memory_id
	                                 LIMIT $2`
)

func contextSnapshotInsertTurn(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	memoryID, ok := store.Atoi64(f[1])
	if f[0] == "" || !ok || memoryID <= 0 {
		return store.StatusInvalid, nil, nil
	}
	score, ok := store.Atof(f[2])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	turn, ok := store.Atoi64(f[3])
	if !ok || turn <= 0 {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, contextSnapshotInsertTurnSQL, f[0], memoryID, score, turn); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

// contextSnapshotActivation answers one conversation's activation state as
// "<memory_id> <last_turn>" cells, which the caller reads into its gate.
func contextSnapshotActivation(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	max, ok := famutil.BoundedMax(f[1])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	var currentTurn int64
	if err := q.QueryRow(ctx, contextActivationAdvanceSQL, f[0]).Scan(&currentTurn); err != nil {
		return store.StatusFailed, nil, err
	}
	rows, err := q.Query(ctx, contextSnapshotActivationSQL, f[0], max-1)
	if err != nil {
		return store.StatusFailed, nil, err
	}
	defer rows.Close()
	out := make([]string, 0, 17)
	out = append(out, "0 "+store.I64toa(currentTurn))
	for rows.Next() {
		var memoryID, lastTurn int64
		if err := rows.Scan(&memoryID, &lastTurn); err != nil {
			return store.StatusFailed, nil, err
		}
		out = append(out, store.I64toa(memoryID)+" "+store.I64toa(lastTurn))
	}
	if err := rows.Err(); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, out, nil
}

func contextSnapshotInsert(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	memoryID, ok := store.Atoi64(f[1])
	if f[0] == "" || !ok || memoryID <= 0 {
		return store.StatusInvalid, nil, nil
	}
	score, ok := store.Atof(f[2])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, contextSnapshotInsertSQL, f[0], memoryID, score); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

// oneCount answers with a single count taken with one bigint argument.
func oneCount(sql string) store.OpFunc {
	return func(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
		n, ok := store.Atoi64(f[0])
		if !ok || n < 0 {
			return store.StatusInvalid, nil, nil
		}
		var count int64
		if err := q.QueryRow(ctx, sql, n).Scan(&count); err != nil {
			return store.StatusFailed, nil, err
		}
		return store.StatusOK, []string{store.I64toa(count)}, nil
	}
}

func contextSnapshotIDsMinSamples(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	min, ok := store.Atoi64(f[0])
	if !ok || min < 0 {
		return store.StatusInvalid, nil, nil
	}
	max, ok := famutil.BoundedMax(f[1])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return famutil.CollectIDs(ctx, q, contextSnapshotIDsMinSQL, min, max)
}

func contextSnapshotSessionsForMemory(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	memoryID, ok := store.Atoi64(f[0])
	if !ok || memoryID <= 0 {
		return store.StatusInvalid, nil, nil
	}
	max, ok := famutil.BoundedMax(f[1])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return famutil.CollectStrings(ctx, q, contextSnapshotSessionsSQL, memoryID, max)
}

func contextSnapshotHasMemory(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	memoryID, ok := store.Atoi64(f[0])
	if !ok || memoryID <= 0 {
		return store.StatusInvalid, nil, nil
	}
	var present bool
	if err := q.QueryRow(ctx, contextSnapshotHasMemorySQL, memoryID).Scan(&present); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.Btoa(present)}, nil
}

// --- file snapshots -----------------------------------------------------------------

const fsnapColumns = `s.id, s.turn, s.session_id,
                      to_char(s.created_at AT TIME ZONE 'utc', 'YYYY-MM-DD HH24:MI:SS'),
                      s.label, COUNT(e.id)`

const (
	fsnapCreateSQL = `INSERT INTO file_snapshots (session_id, turn, label)
	                  VALUES ($1, $2, $3) RETURNING id`

	fsnapGetOrCreateSQL = `INSERT INTO file_snapshots (session_id, turn, label)
	                       VALUES ($1, $2, $3)
	                       ON CONFLICT (session_id, turn, label) DO UPDATE
	                           SET session_id = EXCLUDED.session_id
	                       RETURNING id`

	fsnapListSQL = `SELECT ` + fsnapColumns + `
	                  FROM file_snapshots s
	                  LEFT JOIN file_snapshot_entries e ON e.snapshot_id = s.id
	                 WHERE s.session_id = $1
	                 GROUP BY s.id
	                 ORDER BY s.id DESC LIMIT $2`

	fsnapGetSQL = `SELECT ` + fsnapColumns + `
	                 FROM file_snapshots s
	                 LEFT JOIN file_snapshot_entries e ON e.snapshot_id = s.id
	                WHERE s.id = $1
	                GROUP BY s.id`

	fsnapPruneSQL = `DELETE FROM file_snapshots
	                  WHERE session_id = $1
	                    AND id NOT IN (SELECT id FROM file_snapshots
	                                    WHERE session_id = $1
	                                    ORDER BY id DESC LIMIT $2)`
)

func fsnapRow(scan func(...any) error) ([]string, error) {
	var id, turn, fileCount int64
	var sessionID, createdAt, label string
	if err := scan(&id, &turn, &sessionID, &createdAt, &label, &fileCount); err != nil {
		return nil, err
	}
	return []string{
		store.I64toa(id), store.I64toa(turn), sessionID, createdAt,
		label, store.I64toa(fileCount),
	}, nil
}

// fsnapTurnAndLabel reads the three fields both create operations take.
func fsnapTurnAndLabel(f []string) (sessionID string, turn int64, label string, ok bool) {
	if f[0] == "" {
		return "", 0, "", false
	}
	turn, ok = store.Atoi64(f[1])
	if !ok || turn < 0 {
		return "", 0, "", false
	}
	return f[0], turn, f[2], true
}

func fsnapCreate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	sessionID, turn, label, ok := fsnapTurnAndLabel(f)
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	var id int64
	if err := q.QueryRow(ctx, fsnapCreateSQL, sessionID, turn, label).Scan(&id); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.I64toa(id)}, nil
}

func fsnapGetOrCreate(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	sessionID, turn, label, ok := fsnapTurnAndLabel(f)
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	var id int64
	if err := q.QueryRow(ctx, fsnapGetOrCreateSQL, sessionID, turn, label).Scan(&id); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.I64toa(id)}, nil
}

func fsnapList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := famutil.BoundedMax(f[1])
	if f[0] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Collect(ctx, q, fsnapListSQL, fsnapCells, fsnapRow, f[0], max)
}

func fsnapGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	id, ok := store.Atoi64(f[0])
	if !ok || id <= 0 {
		return store.StatusInvalid, nil, nil
	}
	reply, err := fsnapRow(func(dest ...any) error {
		return q.QueryRow(ctx, fsnapGetSQL, id).Scan(dest...)
	})
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, reply, nil
}

func fsnapPrune(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	keep, ok := store.Atoi64(f[1])
	if f[0] == "" || !ok || keep <= 0 {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, fsnapPruneSQL, f[0], keep)
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}
