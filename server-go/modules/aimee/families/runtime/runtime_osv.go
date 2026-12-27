package runtime

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
	"github.com/RakuenSoftware/aimee/server-go/modules/aimee/families/famutil"
)

// --- the OSV advisory cache -------------------------------------------------------

// client_name is the first reply cell and is always empty: the C's row struct
// carried the field but no SELECT ever filled it, because the table has no such
// column. It is kept so the reply is the width the wire declares.
const osvColumns = `ecosystem, name, version, verdict, advisory_ids, checked_at`

const (
	osvCacheGetSQL = `SELECT ` + osvColumns + `
	                    FROM mcp_osv_cache
	                   WHERE ecosystem = $1 AND name = $2 AND version = $3
	                     AND checked_at > EXTRACT(EPOCH FROM now())::bigint - $4 * 3600`

	osvCacheUpsertSQL = `INSERT INTO mcp_osv_cache
	                         (ecosystem, name, version, verdict, advisory_ids, checked_at)
	                     VALUES ($1, $2, $3, $4, $5, EXTRACT(EPOCH FROM now())::bigint)
	                     ON CONFLICT (ecosystem, name, version) DO UPDATE SET
	                         verdict      = EXCLUDED.verdict,
	                         advisory_ids = EXCLUDED.advisory_ids,
	                         checked_at   = EXCLUDED.checked_at`

	osvCacheListSQL = `SELECT ` + osvColumns + `
	                     FROM mcp_osv_cache
	                     ORDER BY checked_at DESC, ecosystem, name, version
	                     LIMIT $1`
)

func osvRow(scan func(...any) error) ([]string, error) {
	var ecosystem, name, version, verdict, advisoryIDs string
	var checkedAt int64
	if err := scan(&ecosystem, &name, &version, &verdict, &advisoryIDs, &checkedAt); err != nil {
		return nil, err
	}
	return []string{
		"", // client_name: see the note above
		ecosystem, name, version, verdict, advisoryIDs,
		store.I64toa(checkedAt),
		// checked_at_text: the same instant, rendered.
		store.I64toa(checkedAt),
	}, nil
}

func osvCacheGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" || f[1] == "" {
		return store.StatusInvalid, nil, nil
	}
	ttl, ok := store.Atoi64(f[3])
	if !ok || ttl < 0 {
		return store.StatusInvalid, nil, nil
	}
	reply, err := osvRow(func(dest ...any) error {
		return q.QueryRow(ctx, osvCacheGetSQL, f[0], f[1], f[2], ttl).Scan(dest...)
	})
	if store.IsNoRows(err) {
		// Either nothing is cached or what is cached is too old. Both mean
		// "ask the advisory service", which is the only thing the caller does.
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, reply, nil
}

func osvCacheUpsert(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" || f[1] == "" || f[3] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, osvCacheUpsertSQL, f[0], f[1], f[2], f[3], f[4]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

func osvCacheList(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	max, ok := famutil.BoundedMax(f[0])
	if !ok {
		return store.StatusInvalid, nil, nil
	}
	return famutil.Collect(ctx, q, osvCacheListSQL, osvCells, osvRow, max)
}

// osvAuditSQL records the check as an interaction event.
const osvAuditSQL = `INSERT INTO interaction_events
                         (session_id, event_type, actor, payload, outcome)
                     VALUES ('', 'mcp_package_check', 'system',
                             json_build_object(
                                 'client', $1::text, 'ecosystem', $2::text,
                                 'name', $3::text, 'version', $4::text,
                                 'verdict', $5::text, 'action', $6::text,
                                 'advisory_ids', $7::text)::text,
                             CASE WHEN $6 = 'block' THEN 'blocked' ELSE 'ok' END)`

// osvAudit records that a dependency check happened and what was decided.
func osvAudit(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[1] == "" || f[2] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, osvAuditSQL,
		f[0], f[1], f[2], f[3], f[4], f[5], f[6]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}
