# Proposal: the Go WFE opens DB1 directly, and it is now the last one that does

- **State:** rejected
- **Date:** 2026-08 (rejected 2026-12-11)

## Rejection rationale (2026-12-11)

Already resolved and superseded by the Go PostgreSQL store architecture ([`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md), [`../../DB.md`](../../DB.md)):

- The proposal itself recorded `State: RESOLVED` after moving `aimee-wfe` onto the DB1 bus client and unifying schema ownership in the store module.
- `server-go/internal/db1/` and SQLite access are completely removed; the workflow engine now uses `server-go/internal/workflowstore` and `server-go/aimee` over the event bus to `server-go/modules/aimee` and `server-go/modules/postgres`, verified by the `workflow-db-e2e` live PostgreSQL gate documented in [`../../DB.md`](../../DB.md).

## Preserved summary

Documented that `aimee-wfe` was the last process opening `aimee.db` directly via `server-go/internal/db1/store.go` (splitting schema authority and transaction atomicity with the DB1 module), evaluated ownership options, and moved the WFE's 45 lifecycle/delegation operations and schema columns into the DB1 module behind a generated Go bus client.
