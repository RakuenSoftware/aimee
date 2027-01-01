# Proposal: Push, not poll: make an idle aimee do nothing

- **State:** rejected
- **Updated for current system:** 2026-12-11
- **Author:** JBailes
- **Date:** 2026-10-30
- **Trigger:** The 2026-10-30 outage on CT100 (72G root filled; `store-db` could not start; governed tool calls refused because audit evidence could not commit; 34G of disk was audit WORM driven almost entirely by idle self-polling).

## Summary and invariant

**Target invariant:** An idle aimee makes **zero ring calls**, writes **zero audit rows**, and
every process sleeps in the kernel. Work is pushed via ouroboros-ring change notifications (D14)
and host/client doorbells (D13/D15); genuine time-based work uses a timer armed for its next due
deadline.

## Historical incident baseline (2026-10-30, UTC)

| Time | Event |
|---|---|
| through 07:59 | Idle-rate polling (~25 ring calls/s, ~91k/hr, ~4.5M WORM rows/day, ~1.3–1.5 GB/day, ~20% of one core across 23 processes). |
| 08:xx | CT100 root reached 100%. Audit rows/hr fell from ~3,600 core config polls to 554, then 17 in hour 09. |
| ~10:00 | `store-db` entered a restart loop (`no space left on device`); `aimee-server` unhealthy. |
| ~10:10 | Every governed agent tool call refused ("required governed-action audit evidence could not be committed"); `aimee server status` still reported `aimee-server: ok`. |
| ~10:20 | CT100 rootfs grown online 72G -> 136G (`pct resize 100 rootfs +64G`); `store-db` restarted; server healthy. |

Disk breakdown at the incident: `/var/lib/docker/volumes/aimee_aimee-server-home` was 39G, with
34G in `audit/` (`worm-recovery-20261014.db` 20.4G / 59.6M rows; read-only duplicate inode
`worm-restored.db` + `worm-restored-20261014.db` 15.7G; and 16 unreaped ~256 MB bus-capture files
totaling 4.0G).

Baseline idle call breakdown (2026-10-30, hours 03–07 UTC, ~91k calls/hr):
- `wfe (64)` -> `aimee-lifecycle`: ~57,600/hr (16 calls/pass in `scheduler.go`)
- `wfe (64)` -> `config-store`: 26,634/hr (8 calls/pass + 2/5s trigger scan)
- `core (0)` -> `config-store` `version`: 3,582/hr (1s poll)
- `memory-postgres (73)` -> `config-store` & `memory-egress (70)` -> `egress-http`: 1,440/hr each (5s loop)
- `core (0)` -> `aimee-sessions`: 240/hr (15s readiness probe)
- `core (0)` -> `aimee-delegation`, `aimee-agent-work`: 120/hr each (30s monitor sweep)

## Shipped baseline (verified on `testing`)

Substantial portions of Phases 2–5 have already landed in `testing`:

1. **Change notifications in `src/modules/process-contracts.json` (D14):**
   - `config` publishes `config-changed` (`event_kind: 4610`, `durability: capture`) to subscribers `core`, `wfe`, `memory-postgres`.
   - `aimee` publishes `aimee-work-item-changed` (`11800` -> `wfe`), `aimee-delegation-changed` (`11801` -> `core`), and `aimee-learning-projection-pending` (`11802` -> `core`).
2. **Event-driven WFE scheduler & trigger scan (`server-go/internal/engine/scheduler.go`, `server-go/cmd/aimee-server/main.go`):**
   - `Scheduler.Run` sleeps until woken by `WorkItemChangedKind` notifications, `OnOverflow`, `configClient.OnChange`, or the next due pause (`untilDue`), making zero calls while idle.
   - Trigger scans react to `configClient.OnChange` and `wfe.WatchDefinitions`; with no triggers defined the loop sleeps indefinitely.
3. **Event-driven core config & delegate monitor (`src/server/agent_runtime.c`, `src/server/delegate/server_delegate_monitor.c`):**
   - `admission_ensure_configured()` checks `config_client_changed()` backed by `config-changed` notifications.
   - `server_delegate_monitor.c` sleeps on `g_monitor_wake` (no timeout when idle and no container reap is due) until `aimee-delegation-changed` arrives.
4. **Demand-driven readiness sampler (`src/server/server_ready.c`):**
   - `ready_sampler_main` sleeps on `g_sample_wake` until `sample_if_due_locked()` requests a refresh on demand, eliminating background 15s DB1 polling while idle.
5. **Host doorbell (D13), process-bound clients (D15), and capture pruning (`src/modules/audit/obs_bus.c`):**
   - `consumer_main` sleeps on `ouro_host_doorbell_fd` via `poll()` (`AB_IDLE_WAIT_MS` when heartbeat reaping is due, `-1` when all clients are process-bound); `module_service_stop_locked` wakes sleeping services via `ouro_client_interrupt`.
   - `capture_prune(dir, AB_CAP_KEEP)` prunes old diagnostic capture files at startup.
6. **Sampled durability on high-volume seams (`src/modules/process-contracts.json`):**
   - High-volume storage seams (`config-store`, `aimee-agent-work`, `aimee-delegation`, `aimee-sessions`, `aimee-runtime`, `aimee-telemetry`, `aimee-guardrail-state`, `aimee-identity`, `aimee-pki`, `structured-extraction-indexing`) now use `durability: "sampled"` (`sample_rate: 0.01`).
7. **Memory boundary update:** `server-go/modules/memory/personal_vectors.go` is retired from the public tree; durable memory runs behind the generic memory contract as a vendored binary bundle ([`MEMORY.md`](../../MEMORY.md)), subscribing to `config-changed` as `memory-postgres`.

## Remaining work

1. **Phase 1 — Idle-cost CI gate, disk-free alerting, and `server status` diagnosis:**
   - Add an automated idle-cost regression gate: start a fresh server, let it settle, and assert zero ring calls and zero WORM rows over 60s idle (allowing only configured heartbeats).
   - Add an actionable disk-free alert on the audit volume.
   - Complete the root-cause investigation and fix for why `aimee server status` reported `ok` while `audit_capacity` failed and governed tool calls were refused.
2. **Phase 4 residuals — `mcp-serve`, mTLS amplification, and embedder health:**
   - Move `aimee mcp-serve` `mcp.tools_list` generation tracking from 15s HTTPS polling to server push (SSE), matching presence delivery.
   - Debounce mTLS presentation writes per certificate and reuse HTTPS connections to eliminate the ~10 `aimee-pki` / `aimee-identity` calls per active tool event.
   - Verify embedder health staleness is purely demand-driven after startup (`src/server/embedder_probe.c` retains bounded 2s startup probes, which are class W and acceptable only at boot).
3. **Phase 5 verification — Transport doorbell end-to-end & idle CPU target:**
   - Verify that all Go/C module runtimes (including `economizer` and the ring accept loop) block on doorbells/poll without 1ms–10ms idle spin-sleeps.
   - Measure idle container CPU via `/proc/<pid>/stat` deltas and tighten the idle-CPU gate to `< 1%` of one core ("no process wakes faster than its heartbeat").

## Verification

- **Idle gate:** Zero ring calls and zero WORM rows over 60s idle on a fresh test deployment.
- **Latency:** Dispatch latency from enqueue to start remains `< 1s` across all event-driven paths in the e2e suite.
- **Overflow reconciliation:** Forcing `shed` policy in a test verifies that a consumer missing a notification receives `overflow`, reconciles, and converges to identical state.
- **Idle CPU:** `< 1%` of one core measured via `/proc/<pid>/stat` deltas across all server container processes.

## Decisions for the owner

1. **Duplicate restored WORM copy (15.7G):** Delete `worm-restored.db` and `worm-restored-20261014.db` on CT100 after re-hashing against `/mnt/pve/backup/aimee-audit-recovery-20261017/worm-live.original.db.zst`? (Irreversible; not yet done.)
2. **Read-only operations on `ledger` vs `sampled` stages:** Confirm whether the shipped `durability: "sampled"` (`0.01`) classification on high-volume storage seams is the permanent owner policy or whether per-operation durability is still desired.
3. **Capture retention policy:** Confirm the target value of `AB_CAP_KEEP` for retained bus-capture sessions.

## Rejection note (2027-01-01)

- **State:** rejected
- **Reason:** Shipped event-driven core (doorbells, change notifications, sampled durability) remains active on testing; remaining items require owner decisions on irreversible CT100 WORM cleanup, durability policy, and 60s live container idle-CPU gate.
