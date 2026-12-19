# Memory and learning cross-process boundaries: residual work

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived source:** [`memory-learning-and-inference-boundaries.md`](../done/memory-learning-and-inference-boundaries.md)

## Delivered baseline

- **Memory** (`server-go/modules/memory/`) is pure Go, `CGO_ENABLED=0`, and runs as a supervised cross-process module in both `server` (`store=user`) and `kb` (`store=kb`) placements, reaching PostgreSQL exclusively through the Go `postgres` module over the event bus; see [the archived G0 closeout](../done/memory-reliability-g0-closeout.md) and [`docs/modules/memory.md`](../../modules/memory.md).
- **Learning** (`server-go/modules/learning/`) ships the supervised Go `aimee-module-learning` process for the pointer-free signal-observation stage (event `6145`, fail-closed) and `procedure_experience.go`. However, proposal persistence, evidence assembly, and the broader learning engine still live in C (`src/modules/learning/` and `src/modules/kb/c/kb_store_learning.h`; see [`docs/modules/learning.md`](../../modules/learning.md)).
- **Skills** (`server-go/modules/skills/`), **response-composition** (`server-go/modules/response-composition/`), and **kb-synthesis** (`server-go/modules/kb-synthesis/`) exist as Go modules with declared descriptors, but residual C callers and direct KB-table persistence remain to be retired.

## Remaining deliverables

1. **Migrate remaining C learning engine and persistence to Go:** Move proposal persistence, evidence bundle assembly, candidate synthesis orchestration, and metrics out of `src/modules/learning/` and `src/modules/kb/c/kb_store_learning.h` into `server-go/modules/learning/`, talking to PostgreSQL only via the Go `postgres` bus service and to memory only via the Go `memory` bus contract (zero direct SQL or libpq in feature modules, per Module Doctrine).
2. **Enforce strict bus-only boundaries for `skills` and `response-composition`:** Route all `learning`, `skills`, and `response-composition` interactions with `memory` and `postgres` exclusively through declared event-bus contracts, removing any direct in-process or cross-module table access.
3. **Prove cross-process lifecycle semantics:** Verify canonical-change invalidation, provenance propagation, readiness, fail-closed error handling, and clean process kill/restart recovery across the bus for `learning`, `skills`, and `response-composition` (matching the conformance bar established for `memory`).
4. **Measure and bound cross-process latency:** Profile memory-crossing round trips from `learning`, `skills`, and `response-composition`, apply batching/streaming over the bounded bus arena where needed, and publish the measured latency budget.
5. **Demonstrate production-shaped effect:** Show via paired evaluation that cross-process `learning` and procedural `skills` materially improve a production-shaped task round trip without violating authority or scope boundaries.

## Acceptance criteria

- Static boundary checks reject direct C/SQL or direct module-to-module calls from `learning`, `skills`, and `response-composition` into `memory` or `memories`/`user_memories` tables.
- Cross-process integration tests exercise kill/restart and malformed-response fail-closed behavior for `learning`, `skills`, and `response-composition` against the real C event bus and Go `postgres` provider.
- Cross-process outputs match accepted compatibility contracts on canonical IDs, provenance, and refusals, with published round-trip latency budgets and a paired production-shaped evaluation report.
