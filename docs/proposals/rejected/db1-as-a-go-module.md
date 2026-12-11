# Proposal: DB1 as a Go module on the event bus

- **State:** rejected
- **Date:** 2026-08-15 (rejected 2026-12-11)
- **Charter roles:** Constrain-Verify / Gate-Promote

## Rejection rationale (2026-12-11)

Superseded and completed by the Go PostgreSQL storage architecture documented in [`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md), [`../../DB.md`](../../DB.md), [`../../DB1.md`](../../DB1.md), [`../../modules/aimee.md`](../../modules/aimee.md), and [`../../modules/postgres.md`](../../modules/postgres.md):

- The legacy C/SQLite `src/db1/` tree and `src/modules/db1/` C module no longer exist in the repository.
- DB1 was not ported to a pure-Go SQLite driver (`modernc.org/sqlite`) as proposed here; instead, server runtime state moved to PostgreSQL split cleanly between two Go process modules on the event bus:
  - `server-go/modules/aimee` (principal `30`, events `11777`–`11795`) owns all 19 typed DB1 domain families and migrations.
  - `server-go/modules/postgres` (principal `28`, events `11265`–`11267`) owns PostgreSQL pools, transactions, and bounded SQL transport via the shared caller contract `server-go/db`.
- C callers reach DB1 exclusively through generated typed bus clients under `src/db1_client/`.

## Preserved summary

Originally proposed moving `src/db1/` (63 C translation units, 409 exported symbols) behind a module boundary on the event bus in three phases: (A) wrap the C/SQLite implementation in a C process module under `src/modules/db1/`, (B) cut callers over domain by domain (starting with economizer reducer state), and (C) port each domain to Go using a pure-Go SQLite driver (`modernc.org/sqlite`).
