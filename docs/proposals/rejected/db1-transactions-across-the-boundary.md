# Proposal: what happens to a transaction that spans several calls

- **State:** rejected
- **Date:** 2026-08 (rejected 2026-12-11)

## Rejection rationale (2026-12-11)

Resolved and superseded by the Go `aimee` + `postgres` architecture ([`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md), [`../../DB.md`](../../DB.md)):

- The C `wfe_engine.c` / `wfe_store.c` direct-SQLite write paths and `db1_conn()` calls this proposal targeted are removed (`aimee-wfe` is Go-only, and C/SQLite DB1 is deleted).
- The `lifecycle` family (event `11792`, 68 operations) now lives in `server-go/modules/aimee/families/lifecycle*.go`, where each state-machine transition runs as a single atomic operation inside the module over `server-go/modules/postgres` with a schema-scoped PostgreSQL advisory lock (documented in [`../../DB.md`](../../DB.md)).
- The other daemon-side `BEGIN IMMEDIATE` tables mentioned (`pki`, `mgmt_nonce`, `mgmt_jwks`) are likewise migrated to `server-go/modules/aimee/families/`.

## Preserved summary

Analyzed how multi-call transactions in C `wfe_engine.c` (`db1_lifecycle_txn_begin` / `_commit` / `_rollback` over `wfe_store.c`) could cross the DB1 module boundary without holding open transactions across bus requests, recommending composite single-call operations (`db1_work_item_record_step_outcome`) that keep `BEGIN`/`COMMIT` inside the store module.
