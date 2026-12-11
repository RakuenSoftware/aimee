# Proposal: `/v1/server/health` reports the store from a heartbeat, so it is wrong for about half a minute after the module dies

- **State:** rejected
- **Date:** 2026-08 (rejected 2026-12-11)

## Rejection rationale (2026-12-11)

Already resolved and shipped in the codebase:

- The proposal itself recorded `State: RESOLVED` via a dedicated cached store probe scoped to health/readiness checks (reducing outage detection from ~37s heartbeat staleness to ~1s).
- `db1_store_probe()` is implemented in `src/db1_store_probe.c` (declared in `src/db1_client/db1.h`) and called by `src/server/server.c`, `src/server/server_ready.c`, and `src/server/server_http.c`.

## Preserved summary

Documented that `/v1/server/health` previously inferred DB1 readiness from `db1_store_ready()` (which checked bus slot occupancy and lagged ~37s behind a dead module until the heartbeat reaper fired), and implemented `db1_store_probe()` to issue a cheap cached round-trip query to the store module for health/readiness endpoints.
