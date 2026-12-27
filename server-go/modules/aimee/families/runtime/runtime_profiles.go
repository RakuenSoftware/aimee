package runtime

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

// --- working profile observations ----------------------------------------------------

const (
	// One observation, and the running state it updates, in one statement each
	// inside one transaction.
	workingProfileObserveSQL = `INSERT INTO working_profile_observations_local
	                                (working_profile_key, session_id, signal, payload_json)
	                            VALUES ($1, $2, $3, $4)`

	// The score is a running average weighted by how many observations there
	// are, so one confident observation does not overturn a settled profile.
	workingProfileStateSQL = `INSERT INTO working_profile_state_local
	                              (working_profile_key, score, observation_count,
	                               last_observation_at, updated_at)
	                          VALUES ($1, $2, 1, now(), now())
	                          ON CONFLICT (working_profile_key) DO UPDATE SET
	                              score = (working_profile_state_local.score
	                                       * working_profile_state_local.observation_count
	                                       + EXCLUDED.score)
	                                      / (working_profile_state_local.observation_count + 1),
	                              observation_count =
	                                  working_profile_state_local.observation_count + 1,
	                              last_observation_at = now(),
	                              updated_at = now()
	                          RETURNING score`

	workingProfileListSQL = `SELECT s.working_profile_key,
	                                COALESCE(MAX(o.signal), ''),
	                                s.observation_count, s.score,
	                                to_char(s.updated_at AT TIME ZONE 'utc',
	                                        'YYYY-MM-DD HH24:MI:SS')
	                           FROM working_profile_state_local s
	                           LEFT JOIN working_profile_observations_local o
	                                  ON o.working_profile_key = s.working_profile_key
	                          GROUP BY s.working_profile_key
	                          ORDER BY s.score DESC, s.working_profile_key
	                          LIMIT $1`

	workingProfileGetSQL = `SELECT s.working_profile_key,
	                               COALESCE(MAX(o.signal), ''),
	                               s.observation_count, s.score,
	                               to_char(s.updated_at AT TIME ZONE 'utc',
	                                       'YYYY-MM-DD HH24:MI:SS')
	                          FROM working_profile_state_local s
	                          LEFT JOIN working_profile_observations_local o
	                                 ON o.working_profile_key = s.working_profile_key
	                         WHERE s.working_profile_key = $1
	                         GROUP BY s.working_profile_key`

	// Resetting a field drops its state AND its observations: leaving the
	// observations would have the next one recompute an average against a
	// history the caller just asked to forget.
	workingProfileResetStateSQL = `DELETE FROM working_profile_state_local
	                                WHERE working_profile_key = $1`
	workingProfileResetObsSQL = `DELETE FROM working_profile_observations_local
	                              WHERE working_profile_key = $1`
)

func workingProfileRow(scan func(...any) error) ([]string, error) {
	var field, signal, updatedAt string
	var count int64
	var score float64
	if err := scan(&field, &signal, &count, &score, &updatedAt); err != nil {
		return nil, err
	}
	return []string{
		field, signal, store.I64toa(count), store.Ftoa(score), updatedAt,
	}, nil
}

// workingProfileLocalObserve records an observation and says whether the field
// has now crossed the caller's promotion threshold.
func workingProfileLocalObserve(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	confidence, ok := store.Atof(f[2])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	threshold, ok := store.Atof(f[4])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, workingProfileObserveSQL, f[0], f[3], f[1], "{}"); err != nil {
		return store.StatusFailed, nil, err
	}
	var score float64
	if err := q.QueryRow(ctx, workingProfileStateSQL, f[0], confidence).Scan(&score); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.Btoa(score >= threshold)}, nil
}

func workingProfileLocalList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := famutil.BoundedMax(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Collect(ctx, q, workingProfileListSQL, workingProfileCells, workingProfileRow, max)
}

func workingProfileLocalGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	reply, err := workingProfileRow(func(dest ...any) error {
		return q.QueryRow(ctx, workingProfileGetSQL, f[0]).Scan(dest...)
	})
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, reply, nil
}

func workingProfileLocalResetField(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, workingProfileResetObsSQL, f[0]); err != nil {
		return store.StatusFailed, nil, err
	}
	if _, err := q.Exec(ctx, workingProfileResetStateSQL, f[0]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

// --- local tool availability -------------------------------------------------------

const toolAvailColumns = `tool_uuid, usable, binary_path,
                          to_char(checked_at AT TIME ZONE 'utc', 'YYYY-MM-DD HH24:MI:SS')`

const (
	toolAvailSetSQL = `INSERT INTO tool_local_availability
	                       (tool_uuid, usable, binary_path, checked_at)
	                   VALUES ($1, $2, $3, now())
	                   ON CONFLICT (tool_uuid) DO UPDATE SET
	                       usable      = EXCLUDED.usable,
	                       binary_path = EXCLUDED.binary_path,
	                       checked_at  = now()`

	toolAvailGetSQL = `SELECT ` + toolAvailColumns + `
	                     FROM tool_local_availability WHERE tool_uuid = $1`

	toolAvailDeleteSQL = `DELETE FROM tool_local_availability WHERE tool_uuid = $1`

	toolAvailListSQL = `SELECT ` + toolAvailColumns + `
	                      FROM tool_local_availability ORDER BY tool_uuid LIMIT $1`
)

func toolAvailRow(scan func(...any) error) ([]string, error) {
	var toolUUID, binaryPath, checkedAt string
	var usable bool
	if err := scan(&toolUUID, &usable, &binaryPath, &checkedAt); err != nil {
		return nil, err
	}
	return []string{toolUUID, store.Btoa(usable), binaryPath, checkedAt}, nil
}

func toolAvailabilitySet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	usable, ok := store.Atob(f[1])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, toolAvailSetSQL, f[0], usable, f[2]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

func toolAvailabilityGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	reply, err := toolAvailRow(func(dest ...any) error {
		return q.QueryRow(ctx, toolAvailGetSQL, f[0]).Scan(dest...)
	})
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, reply, nil
}

func toolAvailabilityDelete(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return famutil.TouchedOrMissing(ctx, q, toolAvailDeleteSQL, f[0])
}

func toolAvailabilityList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := famutil.BoundedMax(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Collect(ctx, q, toolAvailListSQL, toolAvailCells, toolAvailRow, max)
}
