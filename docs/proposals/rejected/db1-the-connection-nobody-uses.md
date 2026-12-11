# Proposal: the DB1 connection the daemon opens and never uses

- **State:** rejected
- **Date:** 2026-08 (rejected 2026-12-11)

## Rejection rationale (2026-12-11)

Already resolved and superseded by the Go PostgreSQL architecture ([`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md), [`../../DB1.md`](../../DB1.md)):

- The proposal itself recorded `State: RESOLVED` after removing `db1_init()` from the daemon and switching readiness guards to `db1_store_ready()` / `db1_store_probe()`.
- The legacy C/SQLite `src/db1/` implementation and `db1_conn()` no longer exist anywhere in the codebase; `aimee-server` links only generated bus clients under `src/db1_client/` and never opens a database handle.

## Preserved summary

Identified that `aimee-server` still called `db1_init(config_db1_path())` and held an unused SQLite connection after all daemon storage calls moved onto the event bus; removed the daemon's `db1_init` calls, moved DB tuning to the store module, eliminated a forked-child bus-use hazard, and switched readiness checks to `db1_store_ready()`.
