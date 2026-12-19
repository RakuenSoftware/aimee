# Proposal: what the rest of DB1 needs from the wire

- **State:** rejected
- **Date:** 2026-08 (rejected 2026-12-11)

## Rejection rationale (2026-12-11)

Historical point-in-time migration measurement superseded by the completed Go `aimee` + `postgres` migration ([`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md), [`../../DB1.md`](../../DB1.md)):

- All 19 DB1 families and 463+ operations have completed migration to Go under `server-go/modules/aimee` (principal `30`, events `11777`–`11795`) backed by `server-go/modules/postgres`.
- `src/db1/`, `src/modules/db1/`, and the `DB1_SRCS` C-to-bus cutover queue surveyed by this document no longer exist.

## Preserved summary

Surveyed the remaining 281+ C DB1 operations across reserved families to prioritize wire capabilities (`T0`–`T3`, field sizing, optional fields, counted replies, struct flattening, row arrays, callee-allocated outputs) and track whole-source and whole-family cutover readiness from `DB1_SRCS` to generated bus clients.
