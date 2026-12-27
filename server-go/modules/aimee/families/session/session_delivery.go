package session

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

const (
	personaClaimSQL = `UPDATE server_sessions
	                      SET persona_delivery_state = 2, last_activity_at = now()
	                    WHERE id = $1 AND persona_delivery_state = 0`

	personaStateSQL = `SELECT persona_delivery_state FROM server_sessions WHERE id = $1`

	personaFinishSQL = `UPDATE server_sessions
	                       SET persona_delivery_state = $2, last_activity_at = now()
	                     WHERE id = $1 AND persona_delivery_state = 2`

	primaryGetLatestSQL = `SELECT session_id,agent_name,provider,
 to_char(created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS'),
 to_char(updated_at AT TIME ZONE 'UTC', 'YYYY-MM-DD HH24:MI:SS')
 FROM primary_sessions WHERE session_id=$1
 ORDER BY updated_at DESC,agent_name,provider LIMIT 1 FOR SHARE`

	// seq is allocated from the current maximum so the caller does not track a
	// per-session counter. The primary key makes a duplicate impossible.
	writePathRecordSQL = `INSERT INTO session_state_write_paths (session_id, seq, path)
	                      VALUES ($1,
	                              coalesce((SELECT max(seq) + 1 FROM session_state_write_paths
	                                         WHERE session_id = $1), 0),
	                              $2)`

	// DISTINCT because both sides can repeat a path across sequences.
	staleReadsSQL = `SELECT DISTINCT r.path
	                   FROM session_state_read_paths r
	                   JOIN session_state_write_paths w ON r.path = w.path
	                  WHERE r.session_id = $1 AND w.session_id = $2
	                  ORDER BY r.path
	                  LIMIT $3`

	webchatLiveSetSQL = `INSERT INTO webchat_live (session_id, turn_id, rev, text, status)
	                     VALUES ($1, $2, 1, $3, $4)
	                     ON CONFLICT (session_id) DO UPDATE SET
	                         turn_id = EXCLUDED.turn_id,
	                         rev = webchat_live.rev + 1,
	                         text = EXCLUDED.text,
	                         status = EXCLUDED.status,
	                         updated_at = now()`

	webchatLiveGetSQL = `SELECT turn_id, text, status, rev FROM webchat_live
	                      WHERE session_id = $1 AND rev > $2`
)

// --- persona delivery ----------------------------------------------------------

// personaDeliveryClaim is op 23: take the right to deliver the persona once.
//
// The claim is a guarded UPDATE, not a read then a write. Two connections
// opening at the same instant both pass a read; only one of them changes a row.
//
// 1 means this caller holds the claim. 0 means somebody else already holds or
// completed it. A session that does not exist is neither, and is a failure.
func personaDeliveryClaim(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, personaClaimSQL, f[0])
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() == 1 {
		return store.StatusOK, []string{"1"}, nil
	}
	var state int
	switch err := q.QueryRow(ctx, personaStateSQL, f[0]).Scan(&state); {
	case store.IsNoRows(err):
		// No such session: not "already handled".
		return store.StatusFailed, nil, nil
	case err != nil:
		return 0, nil, err
	}
	if state >= personaDelivered {
		return store.StatusOK, []string{"0"}, nil
	}
	return store.StatusFailed, nil, nil
}

// personaDeliveryFinish is op 24: release a claim.
//
// delivered == 0 returns the session to unclaimed so a later request retries,
// rather than the persona being lost because one request failed after claiming.
func personaDeliveryFinish(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	delivered, ok := store.Atoi(f[1])
	if f[0] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	state := personaUnclaimed
	if delivered != 0 {
		state = personaDelivered
	}
	tag, err := q.Exec(ctx, personaFinishSQL, f[0], state)
	if err != nil {
		return 0, nil, err
	}
	if tag.RowsAffected() != 1 {
		// The session was not in flight, so this caller did not hold the claim.
		return store.StatusFailed, nil, nil
	}
	return store.StatusOK, nil, nil
}

// --- primary sessions ----------------------------------------------------------

func primarySessionGetLatest(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var session, agent, provider, created, updated string
	err := q.QueryRow(ctx, primaryGetLatestSQL, f[0]).Scan(&session, &agent, &provider, &created, &updated)
	switch {
	case store.IsNoRows(err):
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	messages, err := legacyPrimaryTextBounded(ctx, q, session, agent, provider, legacyPrimaryReplyCapacity(session, agent, provider, created, updated))
	if err == errLegacyPrimaryReplyTooLong {
		return store.StatusTooLong, nil, nil
	}
	if err != nil {
		return 0, nil, err
	}
	cells := []string{session, agent, provider, created, updated, messages}
	return store.StatusOK, cells, nil
}

// --- write paths ----------------------------------------------------------------

func sessionWritePathRecord(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" || f[1] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, writePathRecordSQL, f[0], f[1]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// sessionStaleReads is op 17: paths the parent read that the child has written.
func sessionStaleReads(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := boundedMax(f[2])
	if f[0] == "" || f[1] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	return collect(ctx, q, staleReadsSQL, 1,
		func(scan func(...any) error) ([]string, error) {
			var path string
			if err := scan(&path); err != nil {
				return nil, err
			}
			return []string{path}, nil
		}, f[0], f[1], max)
}

// --- webchat ---------------------------------------------------------------------

func webchatLiveSet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, webchatLiveSetSQL, f[0], f[1], f[2], f[3]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}

// webchatLiveGet is op 22: the live turn, but only if it has advanced past the
// revision the poller already has.
func webchatLiveGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	sinceRev, ok := store.Atoi64(f[1])
	if f[0] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	var turnID, text, status string
	var rev int64
	switch err := q.QueryRow(ctx, webchatLiveGetSQL, f[0], sinceRev).
		Scan(&turnID, &text, &status, &rev); {
	case store.IsNoRows(err):
		// Nothing new. Not a failure: the poller asked whether the row had
		// moved and it had not.
		return store.StatusMissing, nil, nil
	case err != nil:
		return 0, nil, err
	}
	return store.StatusOK, []string{turnID, text, status, store.I64toa(rev)}, nil
}
