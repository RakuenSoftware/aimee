# Core process separation: residual work

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Date:** 2026-08-04 (residual audit)
- **Archived source:** [`core-substrate-and-source-module-boundaries-residual.md`](../done/core-substrate-and-source-module-boundaries-residual.md)

## 1. Delivered baseline (current codebase)

Most of the foundational process-separation infrastructure has already landed:

- **26 Go process modules:** `config`, `memory`, `learning`, `routing`, `delegates`, `tools`,
  `workspace`, `git`, `skills`, `response-composition`, `execution-policy`, `governance`,
  `workflows`, `roundtable`, `kb-synthesis`, `runtime-web`, `control-web`, `benchmarks`, `sandbox`,
  `economizer`, `postgres`, `aimee`, `egress`, `providers`, `server`, and `kb` all run as cgo-free
  Go processes (`server-go/cmd/aimee-module`, plus `aimee-wfe`), enforced by
  `scripts/check_bus_go_no_cgo.sh` and `scripts/validate_module_process_contracts.py`.
- **Storage & memory separation:** `server-go/modules/postgres` (principal `28`) and
  `server-go/modules/aimee` (principal `30`) replaced C/SQLite DB1 and C `KB_STORE`/DB2
  ([`../done/one-postgres-store-module.md`](../done/one-postgres-store-module.md)). Go `memory`
  (principal `7`) owns personal and shared memory over `postgres`, guarded by
  `scripts/check_memory_c_boundary.py`, `scripts/check_memory_ownership.py`, and
  `scripts/check_bus_perf_gate.sh`.
- **Static & E2E gates:** `scripts/check-module-boundary.py`, `scripts/check_go_module_boundary.py`,
  `scripts/check_module_bus_boundary.py`, `scripts/check_module_source_ownership.py`,
  `tests/e2e/module-liveness-pg-e2e.sh`, `tests/e2e/deployment-matrix.py`, and
  `tests/e2e/kb-upgrade-e2e.py` validate boundaries and multi-process liveness.

## 2. Remaining gaps (vs. Module Doctrine)

Per [`../../ARCHITECTURE.md`](../../ARCHITECTURE.md), C is meant to own **exactly four things**:
(1) the event bus, (2) mTLS/MCP/outside-world ingress, (3) HTTP `/v1` and external APIs, and
(4) the audit/governance tap. All logic and state belong in Go modules under `server-go/modules/`,
and modules bind no HTTP sockets of their own. Four structural gaps remain:

1. **C `CORE` still carries eight components:** `scripts/validate_module_process_contracts.py`
   still lists `module-runtime`, `ir`, `translation`, `protocols`, `gateway`, `vault`, `audit`, and
   `observability` as `execution: core` in-process C components. Domain/stateful pieces inside
   `vault`, `ir`, `translation`, `gateway`, and `observability` still run in-process in
   `aimee-server` / `aimee-kb` rather than behind the bus.
2. **Legacy C feature-module code still linked into `aimee-server` and `aimee-kb`:**
   `src/Makefile` (`SERVER_SRCS` and KB targets) still links substantial C domain and adapter code
   from `src/modules/` — including `workspace`, `delegates`, `workflows`, `roundtable`, `sandbox`,
   `git`, `governance`, `webuser`, `economizer/gateway_mutate.c`, `ir/aimee_ir_module_plan.c`, and
   KB knowledge C code under `src/modules/kb/c/`.
3. **In-process C `module_adapter.c` test doubles:** `src/tests/Rules.mk` still compiles
   `modules/<id>/module_adapter.c` directly into test binaries as in-process module doubles,
   duplicating Go module logic and hiding bus-boundary assumptions.
4. **Module HTTP surface exception:** `runtime-web` and `control-web` still bind their own HTTP
   servers rather than keeping all HTTP listeners in C core and speaking strictly over the bus, as
   required by the Module Doctrine.

## 3. Remaining deliverables

- **Shrink C core to its four doctrinal responsibilities:** Move remaining stateful/domain logic
  out of `CORE` (`vault` via [`vault-bus-only-access.md`](vault-bus-only-access.md), plus `ir`,
  `translation`, and stateful `gateway` registries/queues) into Go process modules under
  `server-go/modules/`, leaving C with only bus transport (`src/core/event_bus/`), mTLS/MCP/HTTP
  `/v1` ingress, and the audit tap.
- **Sever remaining C feature-module linkage in `aimee-server` and `aimee-kb`:** Migrate residual
  C domain logic in `src/modules/{delegates,git,workflows,roundtable,workspace,tools,kb/c}` into
  their owning Go modules so C hosts act purely as thin transport/HTTP adapters over the bus.
- **Move `runtime-web` and `control-web` HTTP listeners to C core:** Route browser/console HTTP
  traffic through C's HTTP surface to the `runtime-web` (principal `23`) and `control-web`
  (principal `24`) Go modules over the event bus so no Go module binds an HTTP socket.
- **Retire in-process `module_adapter.c` test doubles:** Migrate test targets in `src/tests/Rules.mk`
  to exercise real Go module processes (or wire fixtures) over the bus and delete duplicate C
  `module_adapter.c` implementations.
- **Mechanical enforcement & upgrade/rollback gates:** Add a CI link/symbol check rejecting any
  undeclared in-process cross-module call in `aimee-server` and `aimee-kb`, and extend
  `tests/e2e/deployment-matrix.py` / `tests/e2e/kb-upgrade-e2e.py` to verify live upgrade and
  rollback across the separated-process topology with an end-to-end bus trace.

## 4. Acceptance criteria

- `aimee-server` and `aimee-kb` link zero domain logic from migrated feature modules under
  `src/modules/` (verified by a CI link-closure / dependency gate that fails on any in-process
  cross-module shortcut).
- No Go module under `server-go/modules/` (including `runtime-web` and `control-web`) binds an HTTP
  listener; all external HTTP traffic terminates in C and dispatches over the bus.
- Zero `src/modules/*/module_adapter.c` files remain linked in production or test targets.
- End-to-end multi-process traces confirm every migrated inter-module hop crosses the authorized
  event bus within the latency budget (`scripts/check_bus_perf_gate.sh`).
- Upgrade and rollback E2E fixtures pass from the prior supported deployment shape to the fully
  separated runtime topology without data loss or manual migration steps.
