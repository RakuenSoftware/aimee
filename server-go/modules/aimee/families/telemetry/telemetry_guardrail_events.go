package telemetry

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// Nine cells: the risks a reader acts on, not every score the guardrail
// computed. The detail columns stay in the table for anyone querying it
// directly.
const guardrailEventColumns = `id,
                               to_char(recorded_at AT TIME ZONE 'utc', 'YYYY-MM-DD HH24:MI:SS'),
                               session_id, tool_name, overall_risk, labels,
                               final_action, explanation, dry_run`

const guardrailEventCells = 9

const (
	guardrailEventInsertSQL = `INSERT INTO guardrail_events
	        (session_id, tool_name, overall_risk, action_risk, diff_risk, drift_risk,
	         antipattern_similarity, recommendation, labels, final_action, explanation, dry_run)
	    VALUES ($1, $2, $3, $4, $5, $6, $7, $8, $9, $10, $11, $12)`

	// Four named counts, not a grouping: how many the guardrail only observed,
	// then how many it actually warned, prompted or blocked on. An event that
	// was a dry run is counted ONLY in the first cell however it was labelled,
	// because a guardrail that did not act did not warn anyone.
	guardrailEventCounts7dSQL = `SELECT
	        COUNT(*) FILTER (WHERE dry_run),
	        COUNT(*) FILTER (WHERE NOT dry_run AND final_action = 'warn'),
	        COUNT(*) FILTER (WHERE NOT dry_run AND final_action = 'prompt'),
	        COUNT(*) FILTER (WHERE NOT dry_run AND final_action = 'block')
	      FROM guardrail_events
	     WHERE recorded_at >= now() - interval '7 days'`

	// An advisory is an event the guardrail did NOT act on. dry_run is what
	// says so, which is why it is a boolean rather than the C's integer: a
	// count that reads "not 0" would include any value someone wrote by
	// mistake.
	guardrailEventSessionAdvisorySQL = `SELECT COUNT(*) FROM guardrail_events
	                                     WHERE session_id = $1 AND dry_run`

	// only_advisory keeps the events the guardrail had something to say about.
	// The C wrote two statements and chose between them; one says it once.
	guardrailEventListSQL = `SELECT ` + guardrailEventColumns + `
	                           FROM guardrail_events
	                          WHERE (NOT $2 OR final_action IN ('warn', 'prompt', 'block'))
	                          ORDER BY recorded_at DESC, id DESC
	                          LIMIT $1`
)

func guardrailEventRow(scan func(...any) error) ([]string, error) {
	var (
		id                               int64
		recordedAt, sessionID, toolName  string
		overall                          float64
		labels, finalAction, explanation string
		dryRun                           bool
	)
	if err := scan(&id, &recordedAt, &sessionID, &toolName, &overall,
		&labels, &finalAction, &explanation, &dryRun); err != nil {
		return nil, err
	}
	return []string{
		store.I64toa(id), recordedAt, sessionID, toolName,
		store.Ftoa(overall), labels, finalAction, explanation,
		store.Btoa(dryRun),
	}, nil
}

func guardrailEventInsert(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	risks := make([]float64, 0, 5)
	for _, at := range []int{2, 3, 4, 5, 6} {
		v, ok := store.Atof(f[at])
		if !ok {
			return store.StatusInvalid, nil, nil
		}
		risks = append(risks, v)
	}
	dryRun, ok := store.Atob(f[11])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, guardrailEventInsertSQL,
		f[0], f[1], risks[0], risks[1], risks[2], risks[3], risks[4],
		f[7], f[8], f[9], f[10], dryRun); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

func guardrailEventCounts7d(ctx context.Context, q store.Queryer, _ []string) (uint32, []string, error) {
	var dryRun, warn, prompt, block int64
	if err := q.QueryRow(ctx, guardrailEventCounts7dSQL).Scan(
		&dryRun, &warn, &prompt, &block); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{
		store.I64toa(dryRun), store.I64toa(warn),
		store.I64toa(prompt), store.I64toa(block),
	}, nil
}

func guardrailEventSessionAdvisoryCount(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var count int64
	if err := q.QueryRow(ctx, guardrailEventSessionAdvisorySQL, f[0]).Scan(&count); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.I64toa(count)}, nil
}

func guardrailEventList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := boundedMax(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	onlyAdvisory, ok := store.Atob(f[1])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return collect(ctx, q, guardrailEventListSQL, guardrailEventCells,
		guardrailEventRow, max, onlyAdvisory)
}
