package session

import (
	"context"

	store "github.com/RakuenSoftware/aimee/server-go/modules/aimee"
)

// Harness handles cannot be adopted by another session. The canonical session
// owner authorizes the caller before invoking this runtime-metadata contract.
const sessionHarnessGetSQL = `SELECT native_id FROM session_harness_handles WHERE session_id=$1 AND harness=$2 AND EXISTS(SELECT 1 FROM server_sessions WHERE id=$1 AND principal=$3)`
const sessionHarnessBindSQL = `INSERT INTO session_harness_handles(session_id,harness,native_id)
 VALUES($1,$2,$3) ON CONFLICT(session_id,harness) DO UPDATE SET native_id=excluded.native_id`

func validHarnessIdentity(f []string) bool {
	for _, value := range f {
		if value == "" || len(value) > 1024 {
			return false
		}
	}
	return len(f[1]) <= 128
}

func sessionHarnessGet(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if !validHarnessIdentity(f) {
		return store.StatusInvalid, nil, nil
	}
	var id string
	if err := q.QueryRow(ctx, sessionHarnessGetSQL, f[0], f[1], f[2]).Scan(&id); err != nil {
		if store.IsNoRows(err) {
			return store.StatusMissing, nil, nil
		}
		return 0, nil, err
	}
	return store.StatusOK, []string{id}, nil
}

func sessionHarnessBind(ctx context.Context, q store.Queryer, f []string) (uint32, []string, error) {
	if !validHarnessIdentity(f) {
		return store.StatusInvalid, nil, nil
	}
	var id string
	if err := q.QueryRow(ctx, sessionIRLockSQL, f[0]).Scan(&id); err != nil {
		if store.IsNoRows(err) {
			return store.StatusMissing, nil, nil
		}
		return 0, nil, err
	}
	if id != f[3] {
		return store.StatusInvalid, nil, nil
	}
	if _, err := q.Exec(ctx, sessionHarnessBindSQL, f[0], f[1], f[2]); err != nil {
		return 0, nil, err
	}
	return store.StatusOK, nil, nil
}
