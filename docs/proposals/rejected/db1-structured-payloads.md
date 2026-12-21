# Proposal: DB1 structured payloads are two changes, not a redesign

- **State:** rejected
- **Date:** 2026-08 (rejected 2026-12-11)

## Rejection rationale (2026-12-11)

Already implemented and superseded by the completed Go `aimee` + `postgres` migration ([`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md)):

- All wire milestones described in this proposal — `db1-fields-v2` counted replies, struct-to-member flattening, repeated row replies, and text columns — shipped and completed the DB1 bus migration.
- All 19 DB1 families (463+ operations) are now served in pure Go by `server-go/modules/aimee` from `server-go/modules/aimee/operations.json`, with generated C clients in `src/db1_client/`, and the C/SQLite `src/db1` and `src/modules/db1` trees are deleted.

## Preserved summary

Designed the `T3` structured-payload extension for the DB1 event-bus wire (`db1-fields-v2`), replacing a bespoke struct serialization redesign with two mechanisms: flattening struct parameters into declared member lists in the operation catalog and adding counted reply frames (`status | count | (len | bytes) * count`) for single rows, row arrays, and callee-allocated outputs.
