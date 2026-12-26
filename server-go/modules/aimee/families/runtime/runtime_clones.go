package runtime

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

// --- project clones ---------------------------------------------------------------

const projectCloneColumns = `clone_path, project_uuid, canonical_url, origin_url, upstream_url,
                             to_char(last_seen_at AT TIME ZONE 'utc', 'YYYY-MM-DD HH24:MI:SS')`

const (
	// last_seen_at moves on every upsert: seeing a clone again is the whole
	// point of recording it, so this timestamp is freshness rather than a
	// creation time to preserve.
	projectCloneUpsertSQL = `INSERT INTO project_clones
	                             (clone_path, project_uuid, canonical_url, origin_url,
	                              upstream_url, last_seen_at)
	                         VALUES ($1, $2, $3, $4, $5, now())
	                         ON CONFLICT (clone_path) DO UPDATE SET
	                             project_uuid  = EXCLUDED.project_uuid,
	                             canonical_url = EXCLUDED.canonical_url,
	                             origin_url    = EXCLUDED.origin_url,
	                             upstream_url  = EXCLUDED.upstream_url,
	                             last_seen_at  = now()`

	projectCloneGetSQL = `SELECT ` + projectCloneColumns + `
	                        FROM project_clones WHERE clone_path = $1`

	projectCloneDeleteSQL = `DELETE FROM project_clones WHERE clone_path = $1`

	projectCloneListSQL = `SELECT ` + projectCloneColumns + `
	                         FROM project_clones
	                         ORDER BY last_seen_at DESC, clone_path LIMIT $1`

	projectCloneListByProjectSQL = `SELECT ` + projectCloneColumns + `
	                                  FROM project_clones WHERE project_uuid = $1
	                                  ORDER BY last_seen_at DESC, clone_path LIMIT $2`
)

func projectCloneRow(scan func(...any) error) ([]string, error) {
	var clonePath, projectUUID, canonical, origin, upstream, lastSeen string
	if err := scan(&clonePath, &projectUUID, &canonical, &origin, &upstream, &lastSeen); err != nil {
		return nil, err
	}
	return []string{clonePath, projectUUID, canonical, origin, upstream, lastSeen}, nil
}

func projectCloneUpsert(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" || f[1] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, projectCloneUpsertSQL, f[0], f[1], f[2], f[3], f[4]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

func projectCloneGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	reply, err := projectCloneRow(func(dest ...any) error {
		return q.QueryRow(ctx, projectCloneGetSQL, f[0]).Scan(dest...)
	})
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, reply, nil
}

func projectCloneDelete(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return famutil.TouchedOrMissing(ctx, q, projectCloneDeleteSQL, f[0])
}

func projectCloneList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := famutil.BoundedMax(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Collect(ctx, q, projectCloneListSQL, projectCloneCells, projectCloneRow, max)
}

func projectCloneListByProject(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := famutil.BoundedMax(f[1])
	if f[0] == "" || !ok {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Collect(ctx, q, projectCloneListByProjectSQL, projectCloneCells,
		projectCloneRow, f[0], max)
}

// --- the local operator -------------------------------------------------------------

const localOperatorColumns = `secret_ref, operator_uuid, active, display_hint,
                              to_char(created_at AT TIME ZONE 'utc', 'YYYY-MM-DD HH24:MI:SS')`

const (
	// Deactivating everything else, then storing this one.
	//
	// The C did the same two things, but a failure between them left nobody
	// active. Here they are one transaction and the constraint in the schema is
	// what makes "at most one active" a rule rather than a convention -- it is
	// DEFERRABLE precisely so the moment in between, where two rows look
	// active, is allowed to exist and is checked at commit.
	//
	// This is deliberately NOT a data-modifying CTE. The sub-statements of one
	// of those all see the same snapshot and their effects are not ordered with
	// respect to each other, so the deactivation and the activation would race
	// against the uniqueness check within a single statement.
	localOperatorDeactivateOthersSQL = `UPDATE local_operator
	                                       SET active = false
	                                     WHERE active AND secret_ref <> $1`

	localOperatorUpsertSQL = `INSERT INTO local_operator
	                              (secret_ref, operator_uuid, active, display_hint)
	                          VALUES ($1, $2, $3, $4)
	                          ON CONFLICT (secret_ref) DO UPDATE SET
	                              operator_uuid = EXCLUDED.operator_uuid,
	                              active        = EXCLUDED.active,
	                              display_hint  = EXCLUDED.display_hint
	                          RETURNING (xmax = 0)`

	localOperatorGetSQL = `SELECT ` + localOperatorColumns + `
	                         FROM local_operator WHERE secret_ref = $1`

	localOperatorGetActiveSQL = `SELECT ` + localOperatorColumns + `
	                               FROM local_operator WHERE active LIMIT 1`

	localOperatorSetActiveSQL = `UPDATE local_operator SET active = true WHERE secret_ref = $1`

	localOperatorDeleteSQL = `DELETE FROM local_operator WHERE secret_ref = $1`

	localOperatorListSQL = `SELECT ` + localOperatorColumns + `
	                          FROM local_operator
	                          ORDER BY active DESC, created_at DESC, secret_ref LIMIT $1`
)

func localOperatorRow(scan func(...any) error) ([]string, error) {
	var secretRef, operatorUUID, displayHint, createdAt string
	var active bool
	if err := scan(&secretRef, &operatorUUID, &active, &displayHint, &createdAt); err != nil {
		return nil, err
	}
	return []string{
		secretRef, operatorUUID, store.Btoa(active), displayHint, createdAt,
	}, nil
}

func localOperatorUpsert(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" || f[1] == "" {
		return store.StatusInvalid, nil, nil
	}
	active, ok := store.Atob(f[2])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	// Making this one active means the others are not. Both writes are in the
	// operation's transaction, and the constraint is checked when it commits.
	if active {
		if _, err := q.Exec(ctx, localOperatorDeactivateOthersSQL, f[0]); err != nil {
			return store.StatusFailed, nil, err
		}
	}
	var inserted bool
	if err := q.QueryRow(ctx, localOperatorUpsertSQL,
		f[0], f[1], active, f[3]).Scan(&inserted); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{store.Btoa(inserted)}, nil
}

func localOperatorGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	reply, err := localOperatorRow(func(dest ...any) error {
		return q.QueryRow(ctx, localOperatorGetSQL, f[0]).Scan(dest...)
	})
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, reply, nil
}

func localOperatorGetActive(ctx context.Context, q store.Queryer, _ []string) (uint32, []string, error) {
	reply, err := localOperatorRow(func(dest ...any) error {
		return q.QueryRow(ctx, localOperatorGetActiveSQL).Scan(dest...)
	})
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, reply, nil
}

func localOperatorSetActive(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, localOperatorDeactivateOthersSQL, f[0]); err != nil {
		return store.StatusFailed, nil, err
	}
	tag, err := q.Exec(ctx, localOperatorSetActiveSQL, f[0])
	if err != nil {
		return store.StatusFailed, nil, err
	}
	if tag.RowsAffected() == 0 {
		return store.StatusMissing, nil, nil
	}
	return store.StatusOK, []string{store.I64toa(tag.RowsAffected())}, nil
}

func localOperatorDelete(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	return famutil.TouchedOrMissing(ctx, q, localOperatorDeleteSQL, f[0])
}

func localOperatorList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := famutil.BoundedMax(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Collect(ctx, q, localOperatorListSQL, localOperatorCells, localOperatorRow, max)
}
