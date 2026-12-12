# Aimee core capability contract: cross-process residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Date:** 2026-08-04 (residual audit)
- **Archived source:** [`aimee-core-capability-contract.md`](../done/aimee-core-capability-contract.md)

## 1. Delivered baseline (current codebase)

The foundational cross-process module substrate is in place:

- **cgo-free Go process modules:** All required Go modules (`config`, `memory`, `learning`,
  `routing`, `delegates`, `tools`, `workspace`, `git`, `skills`, `response-composition`, `sandbox`,
  `execution-policy`, `postgres`, `aimee`, `egress`, `providers`, `server`, `kb`) build and run as
  separate Go processes via `server-go/cmd/aimee-module` with `CGO_ENABLED=0`
  (`scripts/check_bus_go_no_cgo.sh`, `scripts/validate_module_process_contracts.py`).
- **Contract & durability validation:** `src/modules/process-contracts.json`,
  `scripts/validate_module_descriptors.py`, `scripts/validate_module_process_contracts.py`, and
  `scripts/check_event_durability.py` validate descriptor/contract consistency and stage durability
  classifications at build time.
- **Liveness & isolated module E2E:** `tests/e2e/module-liveness-pg-e2e.sh`,
  `tests/e2e/learning-loops-pg-e2e.sh`, and `tests/e2e/self-learning-efficacy-pg-e2e.sh` exercise
  live Go modules against PostgreSQL.

## 2. Remaining gaps

The executable **core-profile round-trip proof** required by the parent capability contract is not
yet implemented as a single mechanically verified gate:

1. **No canonical cross-process MCP and ACP round-trip trace gate:**
   There is no end-to-end fixture that drives both an MCP and an ACP request through every
   required module-owned stage across the live event bus and fails if any stage executes via an
   in-process C shortcut instead of crossing the bus.
2. **Runtime trace vs. descriptor/manifest equality:**
   Static scripts verify `module.yaml` against `src/modules/process-contracts.json`, but no runtime
   conformance harness asserts exact equality among declared descriptor stages, generated runtime
   grants/manifests, live bus registration, and the observed trace of a core-profile round trip.
3. **Per-hop trust-kernel & identity provenance:**
   Capture and WORM records (`src/modules/audit/obs_bus.c`) do not yet emit a complete per-hop
   proof record binding publisher principal, server principal, event kind, `execution-policy`
   verdict (event `8449`), and stable input/output digests for every stage in the round trip
   (coordinating with [`event-bus-enforcement-and-attestation-residual.md`](event-bus-enforcement-and-attestation-residual.md)).
4. **Adaptive `skills` and `learning` effect under a strict core-only profile:**
   `tests/e2e/self-learning-efficacy-pg-e2e.sh` tests learning loops, but no core-profile fixture
   simultaneously proves that optional modules (`governance`, `workflows`, `roundtable`,
   `kb-synthesis`, `runtime-web`, `control-web`, `benchmarks`, `economizer`) are completely absent
   from both link closure and runtime grants while `skills` (principal `14`) and `learning`
   (principal `8`) measurably alter a live MCP/ACP round trip (rejecting no-op stubs).

## 3. Remaining deliverables

- **Core-profile executable harness:** Add an E2E harness (under `tests/e2e/`) that boots a strict
  core-only profile (required C core + required Go process modules only; zero optional modules
  installed, granted, or linked) backed by isolated PostgreSQL.
- **MCP and ACP full-stage round trips:** Drive canonical MCP and ACP requests through every
  required module-owned stage over the shared-memory event bus, capturing the ordered bus trace
  via `governance_tap` / `bus_capture_tap`.
- **Four-way stage parity check:** Assert exact equality across (1) module descriptors
  (`src/modules/*/module.yaml`), (2) `src/modules/process-contracts.json` and generated `.grant`
  manifests, (3) live `bus_host` stage registrations, and (4) the observed round-trip trace.
- **Per-hop provenance assertions:** Verify every hop in the round-trip trace records attested
  publisher principal, server principal, event kind, `execution-policy` verdict (for action-class
  hops), and deterministic input/output identity digests in the durable ledger.
- **Non-trivial `skills` and `learning` proof:** Demonstrate in the same core-only round trip that
  recording a learning preference/correction and matching a skill measurably changes the routed
  response/plan, and include a negative assertion that fails if either provider is replaced by a
  no-op stub.

## 4. Acceptance criteria

- Running the core-profile round-trip suite against live `aimee-server` and `aimee-module`
  processes passes for both MCP and ACP ingress with zero optional modules present in the runtime
  bundle or link closure.
- The suite **fails** if any required module stage is bypassed by an in-process C call, if an
  undeclared stage appears in runtime registration or trace, if a trust-kernel/ledger hop record is
  missing, or if `skills`/`learning` are stubbed to no-ops.
- `scripts/check_bus_go_no_cgo.sh`, `scripts/validate_module_process_contracts.py`, and
  `scripts/check_event_durability.py` pass alongside the round-trip suite in CI.
