package runtime

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

// Runtime state: key/value settings, project clones, the local operator,
// environment capabilities, maintenance bookkeeping, the model catalog and its
// prices, working-profile observations, and local tool availability.

// Reply widths, from the catalog.
const (
	projectCloneCells   = 6
	localOperatorCells  = 5
	envCapabilityCells  = 3
	modelCatalogCells   = 6
	workingProfileCells = 5
	toolAvailCells      = 4
)

// --- key/value state ------------------------------------------------------------

const (
	runtimeStateSetSQL = `INSERT INTO memory_runtime_state (state_key, state_value)
	                      VALUES ($1, $2)
	                      ON CONFLICT (state_key) DO UPDATE SET state_value = EXCLUDED.state_value`

	runtimeStateGetSQL = `SELECT state_value FROM memory_runtime_state WHERE state_key = $1`

	// Adding to a counter, as one statement.
	//
	// The C read the value, parsed it, added, and wrote it back -- three steps
	// with nothing holding the row, so two concurrent increments both read the
	// same number and one of them was lost. Doing the arithmetic in the
	// statement makes the read-modify-write atomic.
	//
	// A value that is not a number starts from zero rather than failing: this
	// is a counter, and the caller asking to add to it has said what it means.
	runtimeStateAddIntSQL = `INSERT INTO memory_runtime_state (state_key, state_value)
	                         VALUES ($1, $2::text)
	                         ON CONFLICT (state_key) DO UPDATE SET
	                             state_value = (
	                                 COALESCE(NULLIF(memory_runtime_state.state_value, '')::bigint,
	                                          0) + $2)::text
	                         RETURNING state_value::bigint`
)

func runtimeStateSet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, runtimeStateSetSQL, f[0], f[1]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

func runtimeStateGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var value string
	err := q.QueryRow(ctx, runtimeStateGetSQL, f[0]).Scan(&value)
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{value, "0"}, nil
}

func runtimeStateAddInt(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	delta, ok := store.Atoi64(f[1])
	if f[0] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	var value int64
	if err := q.QueryRow(ctx, runtimeStateAddIntSQL, f[0], delta).Scan(&value); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.I64toa(value)}, nil
}

// --- environment capabilities ---------------------------------------------------------

const (
	envCapabilitySetSQL = `INSERT INTO env_capabilities (key, value, detected_at)
	                       VALUES ($1, $2, now())
	                       ON CONFLICT (key) DO UPDATE SET
	                           value = EXCLUDED.value, detected_at = now()`

	envCapabilityGetSQL = `SELECT value,
	                              to_char(detected_at AT TIME ZONE 'utc',
	                                      'YYYY-MM-DD HH24:MI:SS')
	                         FROM env_capabilities WHERE key = $1`

	envCapabilityListSQL = `SELECT key, value,
	                               to_char(detected_at AT TIME ZONE 'utc',
	                                       'YYYY-MM-DD HH24:MI:SS')
	                          FROM env_capabilities ORDER BY key LIMIT $1`
)

func envCapabilitySet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, envCapabilitySetSQL, f[0], f[1]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

func envCapabilityGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var value, detectedAt string
	err := q.QueryRow(ctx, envCapabilityGetSQL, f[0]).Scan(&value, &detectedAt)
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{value, detectedAt}, nil
}

func envCapabilityList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := famutil.BoundedMax(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Collect(ctx, q, envCapabilityListSQL, envCapabilityCells,
		func(scan func(...any) error) ([]string, error) {
			var key, value, detectedAt string
			if err := scan(&key, &value, &detectedAt); err != nil {
				return nil, err
			}
			return []string{key, value, detectedAt}, nil
		}, max)
}

// --- maintenance bookkeeping ----------------------------------------------------------

const (
	maintenanceLoadSQL = `SELECT COALESCE(to_char(last_run_at AT TIME ZONE 'utc',
	                                      'YYYY-MM-DD HH24:MI:SS'), ''),
	                             last_memory_count, last_changes, last_elapsed_ms,
	                             last_summary_json
	                        FROM maintenance_state WHERE key = $1`

	maintenanceSaveSQL = `INSERT INTO maintenance_state
	                          (key, last_run_at, last_memory_count, last_changes,
	                           last_elapsed_ms, last_summary_json)
	                      VALUES ($1, NULLIF($2, '')::timestamptz, $3, $4, $5, $6)
	                      ON CONFLICT (key) DO UPDATE SET
	                          last_run_at       = EXCLUDED.last_run_at,
	                          last_memory_count = EXCLUDED.last_memory_count,
	                          last_changes      = EXCLUDED.last_changes,
	                          last_elapsed_ms   = EXCLUDED.last_elapsed_ms,
	                          last_summary_json = EXCLUDED.last_summary_json`
)

// maintenanceStateLoad answers with a "present" flag and the state.
//
// The flag is the first cell rather than the status carrying it, because a
// caller that has never run maintenance asks this and gets zeros -- which is a
// legitimate starting state, not a miss.
func maintenanceStateLoad(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var (
		lastRunAt, summary   string
		memoryCount, changes int64
		elapsed              float64
	)
	err := q.QueryRow(ctx, maintenanceLoadSQL, f[0]).Scan(
		&lastRunAt, &memoryCount, &changes, &elapsed, &summary)
	if store.IsNoRows(err) {
		return store.StatusOK, []string{
			store.Btoa(false), "", "0", "0", "0", "",
		}, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{
		store.Btoa(true), lastRunAt,
		store.I64toa(memoryCount), store.I64toa(changes),
		store.Ftoa(elapsed), summary,
	}, nil
}

func maintenanceStateSave(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	memoryCount, ok := store.Atoi64(f[3])
	if !ok || memoryCount < 0 {
		return store.StatusInvalid, nil, nil
	}
	changes, ok := store.Atoi64(f[4])
	if !ok || changes < 0 {
		return store.StatusInvalid, nil, nil
	}
	elapsed, ok := store.Atof(f[5])
	if !ok || elapsed < 0 {
		return store.StatusInvalid, nil, nil
	}
	// f[1] is the caller's "present" flag, which the store does not need: a row
	// exists once it has been saved.
	if _, err := q.Exec(ctx, maintenanceSaveSQL,
		f[0], f[2], memoryCount, changes, elapsed, f[6]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}
