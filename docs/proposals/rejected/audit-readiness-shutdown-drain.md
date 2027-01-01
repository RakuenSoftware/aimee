# Proposal: audit and readiness shutdown draining

- **State:** rejected
- **Updated for current system:** 2026-12-11
- **Origin:** Removed from the IR/browser migration as separate work (see [`IR_MIGRATION_HANDOFF.md`](../../IR_MIGRATION_HANDOFF.md)); preserved at pre-removal commit `9d257322da116facd5c9590d531dbd781d633916` on branch `proposal/deferred-execution-and-accounting`.

## Problem

During daemon exit, pending audit/guardrail records and background readiness sampling can either be dropped or block shutdown indefinitely if handoff and cancellation deadlines are not explicitly bounded:

- In `src/modules/audit/obs_bus.c`, `obs_bus_stop()` stops embedded services, sets `g.emitting = 0`, drains in-flight publishers, runs the consumer's final drain, calls `guardrail_writer_finish()`, joins `g.thread`, stops `ouro_runtime`, and waits for `g.module_callers == 0`. Several of those loops (`publishers > 0`, `!drain_done`, `module_callers > 0`) spin-sleep without an explicit shutdown deadline or cancellation bound.
- In `src/server/server_ready.c`, `server_ready_register()` starts `g_ready_thread` and immediately detaches it (`pthread_detach(g_ready_thread)`); there is no coordinated readiness shutdown/join path to cancel in-flight probes cleanly before tearing down bus/DB dependencies.

The IR migration branch originally included changes to audit writer handoff, bounded event draining, and readiness shutdown, which were removed because they alter daemon lifecycle behavior beyond model-message conversion.

## Ownership and Module Doctrine alignment

- **`src/modules/audit/obs_bus.c`** owns the host pump, observability consumer, guardrail writer queue, and durability sink handoff during `obs_bus_stop()`.
- **`src/server/server_ready.c`** owns the demand-driven readiness sampler thread (`ready_sampler_main`) and snapshot lifecycle.
- Any revised patch must reuse these existing audit/event-bus and readiness owners rather than adding a parallel shutdown coordinator, and must preserve the existing `obs_bus_module_service_*` APIs and editor fixes separately.

## Deliverables

1. **Failure-case & durability specification:** Document the exact durability guarantee required during graceful vs forced shutdown (which queued `ledger` and guardrail records must flush before exit vs when bounded timeout drops and logs remaining records).
2. **Bounded audit drain & writer handoff:** Add explicit shutdown deadlines and cancellation semantics to `obs_bus_stop()` (`src/modules/audit/obs_bus.c`) so pending audit/guardrail records drain deterministically under concurrent writes without stalling daemon exit indefinitely.
3. **Coordinated readiness shutdown:** Replace detached thread fire-and-forget in `src/server/server_ready.c` with an explicit stop/wake/join hook invoked before bus teardown so readiness sampling cannot race shutdown or hold stale pointers.

## Acceptance criteria

- Deterministic C concurrency tests demonstrate lossless delivery of queued audit/guardrail records under concurrent writers during normal shutdown, and bounded-deadline exit (with explicit dropped-record accounting) when a sink is wedged.
- Readiness shutdown tests verify `g_ready_thread` wakes and exits cleanly before `obs_bus_stop()` tears down the bus.
- Earlier tests from commit `9d257322da116facd5c9590d531dbd781d633916` do not qualify a future revised patch; fresh CI and sanitizer runs are required.

## Rejection note (2027-01-01)

- **State:** rejected
- **Reason:** Requires repository-owner durability policy decision (graceful vs forced drop semantics) and fresh CI sanitizer concurrency runs outside standalone triage scope.
