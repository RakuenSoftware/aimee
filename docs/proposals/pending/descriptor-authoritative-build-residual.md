# Descriptor-authoritative builds: residual work

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived source:** [`module-runtime-source-ownership-and-build-residual.md`](../done/module-runtime-source-ownership-and-build-residual.md)

## Delivered baseline

- All canonical modules declare `src/modules/<id>/module.yaml` descriptors validated against `src/modules/module.schema.json` and `tests/baselines/modules/canonical-inventory.yaml` by `scripts/validate_module_descriptors.py`.
- `scripts/check-module-descriptor-sources.py` enforces that every `.go` file under `server-go/modules/` is claimed by a module descriptor's `go_sources` (with self-expiring assertions for exemptions).
- `scripts/check_module_source_ownership.py` and `scripts/check_module_test_registration.py` validate C module source ownership and Make/CMake test registration against `tests/baselines/refactor/module-test-registration.json`.
- `scripts/build_c_module_runtime_bundle.py` builds C module runtime bundles from descriptor metadata.

## Current gaps and remaining work

Despite descriptor validation being enforced in lint, `src/Makefile` and `CMakeLists.txt` still hand-maintain source membership, header dependencies, and link edges:

- **Generate Make and CMake membership from descriptors:** Emit Make fragments (`src/Makefile` / `src/tests/Rules.mk` module inputs) and CMake source/target lists (`CMakeLists.txt`) directly from `src/modules/*/module.yaml` and `tests/baselines/modules/canonical-inventory.yaml` rather than maintaining parallel hand-edited lists.
- **Single-authority graph validation:** Validate module visibility, dependency acyclicity, Go/C ownership boundaries, external Go module pins (e.g. `aimee-module-config`), and platform variants (`src/posix/`, `src/windows/`) from the same descriptor graph.
- **Align with Module Doctrine C shrinkage:** As C domain code migrates into Go modules under `server-go/modules/` and C narrows to its four responsibilities (event bus, mTLS/MCP/external ingress, HTTP `/v1`, audit tap), retire legacy-root C exceptions to zero or an explicitly tracked minimal set.
- **Make/CMake build and packaging parity:** Prove clean, incremental, disabled-optional-module (`AIMEE_MODULE_*` / build profiles), and thin-client vs server packaging parity across Make and CMake.
- **Fail on hand-maintained drift:** Reject any hand-edited Make/CMake module membership that diverges from the descriptor-generated output.

## Acceptance criteria

- Adding or removing a fixture module (including its C transport/adapter files, Go module sources, and tests) requires descriptor changes only, with a deterministic generator updating Make and CMake inputs.
- A lint gate regenerates Make and CMake module fragments and fails on any diff or undeclared source file.
- Clean builds, incremental rebuilds, and optional-module-omitted builds produce matching object/binary/package sets under both `make` and `cmake`.
- Legacy-root source exceptions are reduced to zero or an explicitly documented, shrinking allowlist checked by CI.
