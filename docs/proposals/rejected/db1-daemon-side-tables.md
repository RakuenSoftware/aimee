# Proposal: the DB1 tables the daemon still opens directly

- **State:** rejected
- **Date:** 2026-08 (rejected 2026-12-11)

## Rejection rationale (2026-12-11)

Already resolved and superseded by the Go `aimee` and `postgres` modules ([`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md), [`../../DB1.md`](../../DB1.md)):

- The proposal itself recorded `State: RESOLVED` after migrating all three daemon-side tables (`pki_certs`/`pki_mtls_ramp`, `server_mgmt_nonce`/`server_mgmt_status_hwm`, and `server_management_jwks_cache`).
- All three families now live in Go under `server-go/modules/aimee/families/pki.go` (event `11795`), `server-go/modules/aimee/families/mgmt_nonce.go` (event `11794`), and `server-go/modules/aimee/families/mgmt_jwks.go` (event `11793`), reached from C through `src/db1_client/{pki,mgmt_nonce,mgmt_jwks}.c`.
- `db1_conn()` no longer exists anywhere in `src/` or `server-go/`, and the C/SQLite DB1 library is deleted.

## Preserved summary

Identified the final three `src/server/` files (`pki.c`, `server_mgmt_status.c`, `server_mgmt_jwks_cache.c`) that still called `db1_conn()` directly, analyzed binary/digest framing on `db1-fields-v2`, resolved the digest seam with lowercase hex encoding, and migrated all three families behind the bus boundary.
