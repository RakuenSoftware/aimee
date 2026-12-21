# Proposal: what the identity family needs before it can migrate

- **State:** rejected
- **Date:** 2026-08 (rejected 2026-12-11)

## Rejection rationale (2026-12-11)

All blockers identified in this proposal are now resolved in the current codebase ([`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md)):

- **`remote_client_grant` / `identity`:** migrated and served in Go by `server-go/modules/aimee/families/identity.go` (event `11789`), with C client `src/db1_client/identity.c` and caller wrapper `src/remote_client_claim.c`.
- **`jti_replay`:** migrated and served in Go by `server-go/modules/aimee/families/jti_replay.go` (event `11791`, tests in `server-go/modules/aimee/families/jti_replay_test.go`), with C client `src/db1_client/jti_replay.c` and caller wrapper `src/jti_replay_consume.c`.
- **`secrets.c`:** confirmed not to be DB1 storage (lives at `src/secrets.c`); moving credential custody behind the event bus is tracked separately in [`../pending/vault-bus-only-access.md`](../pending/vault-bus-only-access.md).

## Preserved summary

Analyzed the three blockers for migrating the DB1 `identity` family: separating non-DB1 `secrets.c` from DB1 storage, handling enum-plus-struct return contracts for `remote_client_grant`, and resolving `db1_` naming and replay-vs-storage-error enum returns for `server_identity_jti_consume` and `server_management_jti_consume` (split into the `jti_replay` family).
