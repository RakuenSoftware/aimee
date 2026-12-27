package telemetry

import (
	"context"
	"encoding/json"
	"strconv"

	canonical "github.com/RakuenSoftware/aimee/server-go/ir"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// Cost folding, interaction events, guardrail events and evaluation results.

// --- cost folding ------------------------------------------------------------

const (
	// A child's cost folds into its parent exactly once. The UNIQUE constraint
	// is what makes a repeated fold an update rather than a second charge, and
	// the C relied on the same constraint -- so this is the same rule said in
	// the schema instead of hoped for.
	costFoldRecordSQL = `INSERT INTO cost_fold_log
	                         (parent_session_id, child_session_id, cost_usd, cost_source)
	                     VALUES ($1, $2, $3, $4)
	                     ON CONFLICT (parent_session_id, child_session_id) DO UPDATE
	                        SET cost_usd = EXCLUDED.cost_usd,
	                            cost_source = EXCLUDED.cost_source`

	costFoldTotalSQL = `SELECT COALESCE(SUM(cost_usd), 0)
	                      FROM cost_fold_log WHERE parent_session_id = $1`
)

func costFoldRecord(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	parent, child := f[0], f[1]
	if parent == "" || child == "" {
		return store.StatusInvalid, nil, nil
	}
	// A session folding into itself would double every total that reads it.
	// The schema refuses it too; refusing here names the mistake rather than
	// surfacing a constraint violation.
	if parent == child {
		return store.StatusInvalid, nil, nil
	}
	cost, ok := store.Atof(f[2])
	if !ok || cost < 0 {
		return store.StatusInvalid, nil, nil
	}
	tag, err := q.Exec(ctx, costFoldRecordSQL, parent, child, cost, f[3])
	if err != nil {
		return store.StatusFailed, nil, err
	}
	// One cell: whether the fold landed. A repeat updates the same row, so this
	// is 1 either way -- which is the point of the uniqueness constraint.
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

func costFoldTotal(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var total float64
	if err := q.QueryRow(ctx, costFoldTotalSQL, f[0]).Scan(&total); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.Ftoa(total)}, nil
}

// --- interaction events -------------------------------------------------------

// The reply carries seven cells. reflected_at and promoted_at are not among
// them: they are how the feeds SELECT, not something a reader of an event is
// told. The order here is the wire's, which is not the order the C's SELECT
// used -- it went through a struct on the way out.
const interactionColumns = `id,
                            to_char(created_at AT TIME ZONE 'utc', 'YYYY-MM-DD"T"HH24:MI:SS"Z"'),
                            session_id, event_type, actor, payload, outcome`

const (
	interactionRecordSQL = `INSERT INTO interaction_events
	                            (session_id, event_type, actor, payload, outcome)
	                        VALUES ($1, $2, $3, $4, $5) RETURNING id`

	// Scoped to a session: the caller reflects on one conversation, not on
	// everything the store has ever seen.
	interactionUnreflectedSQL = `SELECT ` + interactionColumns + `
	                               FROM interaction_events
	                              WHERE session_id = $1 AND reflected_at IS NULL
	                              ORDER BY created_at ASC, id ASC
	                              LIMIT $2`

	interactionForSessionSQL = `SELECT ` + interactionColumns + `
	                              FROM interaction_events
	                             WHERE session_id = $1
	                             ORDER BY id DESC LIMIT $2`

	interactionPromotionFeedSQL = `SELECT ` + interactionColumns + `
	                                 FROM interaction_events
	                                WHERE reflected_at IS NOT NULL AND promoted_at IS NULL
	                                ORDER BY id LIMIT $1`

	// One statement for the whole batch.
	//
	// The C prepared an UPDATE and stepped it once per id, so marking 500
	// events was 500 round trips -- and it stopped at the first failure with
	// the earlier ones already written and no way to say which.
	interactionMarkReflectedSQL = `UPDATE interaction_events
	                                  SET reflected_at = now()
	                                WHERE id = ANY ($1::bigint[])
	                                  AND reflected_at IS NULL`

	// Promotion follows reflection: an event is only promoted out of a feed it
	// was reflected into. The C would happily stamp promoted_at on an event
	// that had never been reflected, which the schema now refuses outright.
	interactionMarkPromotedSQL = `UPDATE interaction_events
	                                 SET promoted_at = now()
	                               WHERE id = ANY ($1::bigint[])
	                                 AND reflected_at IS NOT NULL
	                                 AND promoted_at IS NULL`

	// Keep the newest `max` events and drop the rest. Uses the primary-key
	// index directly (OFFSET $1 LIMIT 1 returns NULL when <= $1 rows exist,
	// making the delete a no-op without scanning the table).
	interactionEvictSQL = `DELETE FROM interaction_events
	                        WHERE id <= (SELECT id FROM interaction_events
	                                      ORDER BY id DESC OFFSET $1 LIMIT 1)`
)

// interactionTableCap is how many events the table keeps. Recording one trims
// to this, which is why recording answers with a count of what it evicted.
const interactionTableCap = 50000

func interactionRow(scan func(...any) error) ([]string, error) {
	var (
		id                                              int64
		createdAt, sessionID, eventType, actor, payload string
		outcome                                         string
	)
	if err := scan(&id, &createdAt, &sessionID, &eventType, &actor, &payload,
		&outcome); err != nil {
		return nil, err
	}
	return []string{
		store.I64toa(id), createdAt, sessionID, eventType, actor, payload, outcome,
	}, nil
}

// Execution observations are derived from the immutable canonical log. Serialize
// retries on its session row, including retries after a crash between append and
// observation. Learning still owns grading; this store checks source integrity.
func interactionExecutionRetry(ctx context.Context, q store.Queryer, f []string) (uint32, bool, error) {
	var observation struct {
		Schema       int    `json:"schema_version"`
		Verification string `json:"verification"`
		Status       string `json:"observed_status"`
		Error        string `json:"error,omitempty"`
		Source       struct {
			Kind     string `json:"kind"`
			Session  string `json:"session_id"`
			Sequence string `json:"sequence"`
			Event    string `json:"event_id"`
			Turn     string `json:"turn_id"`
			Actor    string `json:"actor"`
		} `json:"source"`
	}
	if !canonical.Decode([]byte(f[3]), &observation) || observation.Schema != 1 ||
		observation.Verification != "ungraded" || f[2] != "system" || f[4] != "observed" {
		return store.StatusInvalid, false, nil
	}
	source := observation.Source
	sequence, err := strconv.ParseInt(source.Sequence, 10, 64)
	if err != nil || sequence <= 0 || strconv.FormatInt(sequence, 10) != source.Sequence ||
		source.Kind != "canonical_session_log" || source.Session != f[0] || source.Event == "" || source.Turn == "" || source.Actor == "" {
		return store.StatusInvalid, false, nil
	}
	var owner string
	if err = q.QueryRow(ctx, sessionIRLockSQL, source.Session).Scan(&owner); err != nil {
		if store.IsNoRows(err) {
			return store.StatusMissing, false, nil
		}
		return store.StatusFailed, false, err
	}
	if owner != source.Actor {
		return store.StatusInvalid, false, nil
	}
	var payload string
	err = q.QueryRow(ctx, `SELECT payload FROM session_ir_events WHERE session_id=$1 AND sequence=$2 AND event_id=$3 AND turn_id=$4 AND actor=$5`,
		source.Session, sequence, source.Event, source.Turn, source.Actor).Scan(&payload)
	if err != nil {
		if store.IsNoRows(err) {
			return store.StatusMissing, false, nil
		}
		return store.StatusFailed, false, err
	}
	var event struct {
		Kind    string                     `json:"kind"`
		Payload canonical.ExecutionPayload `json:"payload"`
	}
	if json.Unmarshal([]byte(payload), &event) != nil || event.Kind != "execution" ||
		(event.Payload.Status != "completed" && event.Payload.Status != "failed" && event.Payload.Status != "cancelled") ||
		observation.Status != event.Payload.Status || observation.Error != event.Payload.Error {
		return store.StatusInvalid, false, nil
	}
	var identical bool
	err = q.QueryRow(ctx, `SELECT payload::jsonb=$3::jsonb FROM interaction_events WHERE session_id=$1 AND event_type='task_outcome' AND outcome='observed' AND payload::jsonb->'source'->>'sequence'=$2 ORDER BY id LIMIT 1`,
		source.Session, source.Sequence, f[3]).Scan(&identical)
	if store.IsNoRows(err) {
		return store.StatusOK, false, nil
	}
	if err != nil {
		return store.StatusFailed, false, err
	}
	if !identical {
		return store.StatusInvalid, false, nil
	}
	return store.StatusOK, true, nil
}

func interactionEventRecord(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[1] == "delegate_experience" {
		return store.StatusInvalid, nil, nil
	}
	if f[1] == "task_outcome" {
		status, duplicate, err := interactionExecutionRetry(ctx, q, f)
		if err != nil || status != store.StatusOK {
			return status, nil, err
		}
		if duplicate {
			return store.StatusOK, []string{"0"}, nil
		}
	}
	if f[1] == "" {
		return store.StatusInvalid, nil, nil
	}
	actor := f[2]
	if actor == "" {
		actor = "agent"
	}
	payload := f[3]
	if payload == "" {
		payload = "{}"
	}
	outcome := f[4]
	if outcome == "" {
		outcome = "ok"
	}
	var id int64
	if err := q.QueryRow(ctx, interactionRecordSQL,
		f[0], f[1], actor, payload, outcome).Scan(&id); err != nil {
		return store.StatusFailed, nil, err
	}
	// Recording trims the table, and the reply is how many events that dropped.
	// The two are one transaction here; in the C the insert committed and the
	// trim was a separate statement that could fail on its own, leaving the
	// caller told nothing was evicted while the table stayed over its cap.
	tag, err := q.Exec(ctx, interactionEvictSQL, interactionTableCap)
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

func interactionEventListUnreflected(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := boundedMax(f[1])
	if f[0] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	return collect(ctx, q, interactionUnreflectedSQL, 7, interactionRow, f[0], max)
}

func interactionEventListForSession(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := boundedMax(f[1])
	if f[0] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	return collect(ctx, q, interactionForSessionSQL, 7, interactionRow, f[0], max)
}

func interactionEventListPromotionFeed(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := boundedMax(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return collect(ctx, q, interactionPromotionFeedSQL, 7, interactionRow, max)
}

// interactionIDs reads a variadic id list off the wire.
//
// The wire carries up to 512 ids and no leading field. An id that is not a
// number is a malformed request rather than one to skip: skipping it would
// mark a different set than the caller asked for and report success.
func interactionIDs(f []string) ([]int64, bool) {
	if len(f) > 512 {
		return nil, false
	}
	ids := make([]int64, 0, len(f))
	for _, cell := range f {
		id, ok := store.Atoi64(cell)
		if !ok || id <= 0 {
			return nil, false
		}
		ids = append(ids, id)
	}
	return ids, true
}

// markInteraction is the body both marking operations share.
func markInteraction(sql string) store.OpFunc {
	return func(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
		ids, ok := interactionIDs(f)
		if !ok {
			return store.StatusInvalid, nil, nil
		}
		if len(ids) == 0 {
			// Marking nothing is not a failure; it is what was asked.
			return store.StatusOK, []string{"0"}, nil
		}
		tag, err := q.Exec(ctx, sql, ids)
		if err != nil {
			return store.StatusFailed, nil, err
		}
		return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
	}
}

func interactionEventEvictIfNeeded(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	keep, ok := store.Atoi64(f[0])
	if !ok || keep <= 0 {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, interactionEvictSQL, keep); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}
