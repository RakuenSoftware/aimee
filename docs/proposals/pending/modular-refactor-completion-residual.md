# Modular refactor completion and compatibility: residual work

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived source:** [`large-refactor-delivery-and-compatibility.md`](../done/large-refactor-delivery-and-compatibility.md)

## Delivered baseline

- Source modularization, canonical module inventory (`tests/baselines/modules/canonical-inventory.yaml`), descriptor validation (`scripts/validate_module_descriptors.py`, `scripts/check-module-descriptor-sources.py`), and the shared-memory event bus (`src/core/event_bus/`, `server-go/bus/`) are merged.
- Core logic and state are moving into separately supervised Go modules under `server-go/modules/` (including `server`, `kb`, `postgres`, `memory`, `egress`, `providers`, `delegates`, `routing`, `execution-policy`, `audit`, `vault`, `sandbox`, `git`, `mcp`, `workflows`, `runtime-web`, `control-web`, etc.) plus the external pure-Go `aimee-module-config`.
- Operator-controlled optional modules are managed at container start via `AIMEE_MODULE_<ID>` and `deploy/container/optional-modules-lib.sh`.
- `postgres` (`server-go/modules/postgres/`) is the sole database provider for both Server and KB; DB2 and native libpq linkage in hosts are retired.

## Current gaps and remaining work

Per the Module Doctrine (`docs/ARCHITECTURE.md`), C must shrink to exactly four responsibilities (event bus, mTLS/MCP/external ingress, HTTP `/v1`, and audit tap) while all domain logic and state live in Go modules under `server-go/modules/`. Remaining completion work:

- **Finish C-to-Go domain handler migration:** Complete moving remaining transitional C domain handlers in `src/server/`, `src/kb/`, and `src/modules/` into their owning Go modules under `server-go/modules/` so C hosts act solely as transport/ingress/bus/audit boundaries.
- **Profile build parity (`core`, `runtime`, `control`, `full`):** Make all four build profiles compile and package with verified Make (`src/Makefile`) and CMake (`CMakeLists.txt`) object parity (coordinated with [`descriptor-authoritative-build-residual.md`](descriptor-authoritative-build-residual.md)).
- **Full-minus-one optional-module absence proofs:** Prove that omitting each optional module declared in `tests/baselines/modules/canonical-inventory.yaml` (`governance`, `workflows`, `roundtable`, `kb-synthesis`, `runtime-web`, `control-web`, `benchmarks`, `economizer`, `observability`) leaves zero residue across binaries, `/v1` routes, assets, metrics, background jobs, and data.
- **PostgreSQL forward compatibility & fresh-database recovery:** Implement and test forward schema compatibility across supported Server/KB releases and verified recovery into a fresh PostgreSQL instance (both plain and opt-in LUKS2 modes) from supported images.
- **Close compatibility aliases & cleanup ledgers:** Complete retirement or explicit windowing of remaining legacy aliases (`aimee-server`/`aimee-kb`, `AIMEE_WEBCHAT_*`, `DB1`/`kb_store_*` compatibility names), cleanup ledgers, rollback gates, and package migration records.

## Acceptance criteria

- All four build profiles (`core`, `runtime`, `control`, `full`) and full-minus-one optional-module omission fixtures pass under both Make and CMake with verified absence of omitted symbols, routes, assets, metrics, and jobs.
- Upgrade fixtures prove a supported prior Server and KB release upgrades cleanly without personal or shared memory data loss, and fresh-database recovery restores full functionality from backups.
- Remaining compatibility aliases and cleanup ledgers are either closed or carry explicit owner, version window, and automated removal gates.
- C code outside the four Module Doctrine boundaries is reduced to zero or tracked in an explicitly shrinking migration ledger.
