# Event-bus enforcement and attestation: residual work

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Date:** 2026-08-04 (residual audit)
- **Archived source:** [`event-bus-governance-and-capture.md`](../done/event-bus-governance-and-capture.md)

## 1. Delivered baseline (current codebase)

Significant portions of the parent governance/capture design have already shipped (see
[`../done/complete-record-of-bus-traffic.md`](../done/complete-record-of-bus-traffic.md)):

- **Ordered host tap:** `bus_host_set_tap(&g.host, governance_tap, NULL)` in
  `src/modules/audit/obs_bus.c` observes every seq-stamped bus frame from C and Go callers alike,
  writing diagnostic capture (`bus_capture_tap`) while suppressing sensitive credential-bearing
  transport payloads (e.g., `egress` events `12290`–`12294`).
- **Durable WORM ledger & loss facts:** Capture gaps (`bus.capture.gap`), pruning
  (`bus.capture.pruned`), bus overflow (`bus.overflow`), and producer reap (`bus.producer_reaped`)
  write directly to the daemon WORM sink (`src/modules/audit/audit_worm.c`) independently of
  capture health.
- **Declared durability contract:** Every stage in `src/modules/process-contracts.json` declares
  `durability` (`ledger`, `capture`, or `sampled`), enforced by `scripts/check_event_durability.py`.
  Ledger-classified module calls emit durable intent/reply metadata rows with response digests.
- **Go `execution-policy` module:** Final execution-policy evaluation runs as a required Go process
  module (`server-go/modules/execution-policy`, principal `17`, event `8449`) with fail-closed
  semantics and no local C policy fallback.

## 2. Remaining gaps

1. **No synchronous pre-delivery authorization gate in bus dispatch:**
   `bus_tap_fn` in `src/core/event_bus/include/aimee/core/event_bus/bus_host.h` / `src/core/event_bus/bus_route.c` is a `void` post-stamp observer,
   not an inline enforcement gate. Action-class module events are still authorized at individual
   caller sites before or outside bus routing rather than structurally gated by `execution-policy`
   before delivery.
2. **Uniform verdict + `policy_rev` chaining in the durable ledger:**
   Ledger rows emitted by `governance_tap` record event kind, stage, trace ID, body lengths, status,
   and response SHA-256, but do not yet uniformly chain the `execution-policy` verdict, attested
   actor/principal, and `policy_rev` onto every action-class bus event record.
3. **Remaining in-process `CORE` enforcers outside bus visibility:**
   Eight components remain `execution: core` in `src/modules/process-contracts.json`
   (`module-runtime`, `ir`, `translation`, `protocols`, `gateway`, `vault`, `audit`,
   `observability`). In-process calls between them (such as `vault` access or `gateway`/`protocols`
   enforcer hooks) do not cross the bus and therefore rely on bespoke audit bridges rather than a
   mechanical `uncovered_enforcers` check over declared event kinds.
4. **Uniform bus-stream attestation bundle:**
   `src/modules/audit/audit_worm.c` supports hash-chained WORM checkpoints and verification, and
   `scripts/sign_module_docs.py` attests module documentation, but there is no `aimee audit attest`
   bundle that packages and attests the uniform bus-enforced WORM stream (including action verdicts,
   `policy_rev`, and loss/gap markers) without weakening the WORM trust anchor.

## 3. Remaining deliverables

- **Action-class pre-delivery gating:** Declare an explicit `action_class` (or enforcement tier)
  attribute per stage in `src/modules/process-contracts.json` and enforce synchronous
  `execution-policy` (principal `17`, event `8449`) authorization before delivery for every
  action-class bus event, while keeping high-frequency non-action events (e.g., read/recall)
  observe-only within the bus latency budget (`scripts/check_bus_perf_gate.sh`).
- **Uniform durable ledger record:** Extend the durable bus ledger schema emitted by
  `src/modules/audit/obs_bus.c` to chain event kind, attested publisher/server principals,
  correlation/trace ID, `execution-policy` verdict, and `policy_rev` into the WORM chain for every
  action-class event.
- **Mechanical enforcer completeness:** Eliminate remaining uncovered enforcer sites by converting
  remaining action-bearing in-process enforcers (coordinating with
  [`vault-bus-only-access.md`](vault-bus-only-access.md) and
  [`core-process-separation-residual.md`](core-process-separation-residual.md)) into declared bus
  event kinds, and add a CI check that fails if any declared action-class kind or enforcer site
  lacks ledger/verdict chaining.
- **Attestation bundle integration:** Feed the uniform WORM bus ledger (including `bus.overflow`,
  `bus.producer_reaped`, `bus.capture.gap`, and action verdict/`policy_rev` records) into an
  exportable, verifiable audit attestation bundle without weakening existing WORM checkpoint
  verification (`audit_worm.c`).

## 4. Acceptance criteria

- A negative integration fixture **fails** when an action-class inter-module event attempts
  delivery without a synchronous `execution-policy` verdict (fail-closed on timeout, missing grant,
  or unavailable policy module).
- Every delivered action-class event produces a hash-chained WORM record containing its event kind,
  publisher/server principals, verdict, and `policy_rev`; a tamper or omission test fails WORM
  verification.
- `scripts/check_bus_perf_gate.sh` confirms non-action capture and action-class gating stay within
  the recorded bus throughput and latency budgets.
- A CI completeness gate fails on any newly declared action-class stage or enforcer site not wired
  to the uniform ledger/verdict contract.
- An end-to-end attestation test generates and verifies an attestation bundle covering uniform bus
  records, verdicts, `policy_rev`, and any loss/gap markers.
