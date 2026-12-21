# Proposal: session_state wants the keyed-blob wire, not a flattened row

- **State:** rejected
- **Date:** 2026-08 (rejected 2026-12-11)

## Rejection rationale (2026-12-11)

Already resolved and superseded by the Go `aimee` module ([`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md)):

- The proposal itself recorded `State: RESOLVED` (decided in favor of the flattened `db1-fields-v2` row with structural struct-member validation and `uint64` wire support).
- The `guardrail_state` family is now implemented in Go at `server-go/modules/aimee/families/guardrail_state.go` (event `11785`) with tests in `server-go/modules/aimee/families/guardrail_state_test.go` and generated C client `src/db1_client/guardrail_state.c`.

## Preserved summary

Evaluated whether `session_state_t` (hook guardrail state with six child collections) should cross the DB1 wire as a keyed blob or a flattened `db1-fields-v2` row. Concluded that its save path was a single-call transaction, added structural header-member validation and `uint64` support to prevent silent truncation, and migrated the seven operations on `db1-fields-v2`.
