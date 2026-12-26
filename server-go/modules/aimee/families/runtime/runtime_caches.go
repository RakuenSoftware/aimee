package runtime

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// Caches and decisions. Web page cache, context/file snapshots, and the OSV
// advisory cache live in sibling files in this package.

// Reply widths, from the catalog.
const (
	fsnapCells = 6
	osvCells   = 8
)

// --- the context and agent caches --------------------------------------------------

const (
	contextCacheGetSQL = `SELECT output FROM context_cache WHERE hash = $1`

	// The hash IS the key, so re-putting it stores the same output; what moves
	// is created_at, which is this entry's freshness.
	contextCachePutSQL = `INSERT INTO context_cache (hash, output, created_at)
	                      VALUES ($1, $2, now())
	                      ON CONFLICT (hash) DO UPDATE SET
	                          output = EXCLUDED.output, created_at = now(), revision = context_cache.revision + 1`

	contextCacheInvalidateSQL = `DELETE FROM context_cache`

	agentCacheGetSQL = `SELECT result FROM agent_cache WHERE role = $1 AND prompt = $2`

	// The role and prompt together are the key.
	agentCachePutSQL = `INSERT INTO agent_cache (role, prompt, result, created_at)
	                    VALUES ($1, $2, $3, now())
	                    ON CONFLICT (role, prompt) DO UPDATE SET
	                        result = EXCLUDED.result, created_at = now()`
)

func contextCacheGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var output string
	err := q.QueryRow(ctx, contextCacheGetSQL, f[0]).Scan(&output)
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{output, "0"}, nil
}

func contextCachePut(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, contextCachePutSQL, f[0], f[1]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

// contextCacheInvalidate empties the cache. Emptying an empty cache is success:
// the caller asked for it to be empty and it is.
func contextCacheInvalidate(ctx context.Context, q store.Queryer, _ []string) (uint32, []string, error) {
	if _, err := q.Exec(ctx, contextCacheInvalidateSQL); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

func agentCacheGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	var result string
	err := q.QueryRow(ctx, agentCacheGetSQL, f[0], f[1]).Scan(&result)
	if store.IsNoRows(err) {
		return store.StatusMissing, nil, nil
	}
	if err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, []string{result}, nil
}

func agentCachePut(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if f[0] == "" {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, agentCachePutSQL, f[0], f[1], f[2]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}

// --- decisions --------------------------------------------------------------------

const decisionRecordSQL = `INSERT INTO decisions (window_id, description) VALUES ($1, $2)`

func decisionRecord(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	windowID, ok := store.Atoi64(f[0])
	if !ok || windowID <= 0 || f[1] == "" {
		return store.StatusInvalid, nil, nil
	}
	// f[2] is the caller's timestamp, which the store sets itself.
	if _, err := q.Exec(ctx, decisionRecordSQL, windowID, f[1]); err != nil {
		return store.StatusFailed, nil, err
	}
	return store.StatusOK, nil, nil
}
