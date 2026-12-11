# Proposal: `module-loader`: load and host external and user-authored modules

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Parent:** [`core-process-separation-residual.md`](core-process-separation-residual.md)
- **Owns:** the optional Go `module-loader` module (`server-go/modules/module-loader/`). The versioned module package format, fail-closed artifact verification, OS-sandboxed process and WebAssembly host runtimes, and the loaded-module lifecycle (start, health-check, restart, drain-and-upgrade, stop) for external or user-authored bus modules.
- **Consumes (does not own):** the C shared-memory event bus (`src/core/event_bus/`), admission authority, capability state, and routing (`module-runtime`/core); `server-go/modules/execution-policy`; `server-go/modules/audit`; `server-go/modules/sandbox`; `server-go/modules/egress`; and, when selected, `server-go/modules/governance` executable-artifact signing/trust ([`governance-agent-identity-and-artifact-trust.md`](governance-agent-identity-and-artifact-trust.md)).
- **Renames:** the taxonomy's former `plugin-loader` optional ID.
- **Date:** 2026-07-23

## Thesis

First-party Go modules under `server-go/modules/` are built into `aimee-module` and started by deployment orchestration (`module-supervisor.sh`), and external MCP/pluggy tool servers are already hosted by the first-party `server-go/modules/mcp/` plugin host (one MCP server per Go module process, using `plugin_principal_ref_band` `200..456`).

What does not exist yet is an optional, first-party **`module-loader`** capable of taking an **external or user-authored bus module artifact** (a native binary in any bus-conforming language or a WebAssembly module built outside the Aimee tree), verifying its signature/hash fail-closed, running it under an enforced sandbox, and presenting it to core for bus admission.

`module-loader` is **optional** (registered in `tests/baselines/modules/canonical-inventory.yaml` under `optional` with its own permanent principal ref). A deployment that runs only built-in modules and/or MCP plugins omits `module-loader` entirely and leaves zero residue.

## Scope boundary vs. `server-go/modules/mcp/`

- `server-go/modules/mcp/` hosts external MCP and pluggy tool servers over JSON-RPC/SSE (with outbound HTTP via `egress` and OSV admission via `mcp_osv_gate`) without granting the external code direct bus attachment.
- `module-loader` hosts **bus-native external modules** (native OS-sandboxed binaries or WASM modules) that attach directly to their authorized bus queues under core admission. Neither replaces the other.

## What `module-loader` owns (Go module under `server-go/modules/module-loader/`)

- **Module package format:** A versioned, language-neutral artifact bundling the module program (native binary or WASM module), its descriptor (identity, declared event contract, dependencies, and sandbox kind), and a signed manifest.
- **Artifact verification:** Fail-closed verification before launch. When `governance` is selected, verification uses `governance` executable-artifact trust over the bus; when `governance` is absent, `module-loader` enforces a trust-on-first-use (TOFU) SHA-256 hash-pin baseline. Unverified or tampered artifacts are refused and audited via `audit`; unverified code never executes.
- **Sandbox host runtimes:** Two confinement backends coordinated with `server-go/modules/sandbox`:
  - an **OS-sandboxed process** (seccomp/namespaces/container) for a native binary; and
  - a **WebAssembly host** for a WASM-targeting module.
  Either way, the loaded module can reach only its authorized bus queues, cannot bypass `egress` for outbound network access, and cannot read core, `vault`, or peer module memory.
- **Loaded-module lifecycle:** Start, health-check, restart-on-crash, drain-and-upgrade, and stop. Each loaded module is an isolated fault domain whose crash cannot take down core or sibling modules.

## Safety boundary and trust model

- **Core remains sole admission authority:** `module-loader` starts and confines external modules, but never admits them to the bus, mints grants, or authorizes events. Core (`src/core/event_bus/` + `module-runtime` + `execution-policy`) independently verifies identity, grants, and dependency preconditions before issuing bus queue handles.
- **Governance owns signing authority:** `module-loader` verifies signatures against `governance` trust roots; it does not mint trust.
- **First-party attested loader:** `module-loader` is first-party Go code built and attested with core (never user-supplied). Confinement rests on the OS kernel or WASM runtime rather than loader-authored isolation logic, so a loader bug cannot grant bus access or read `vault`.
- **Module Doctrine compliance:** `module-loader` binds no HTTP listener and makes no direct module-to-module calls; all control/audit/governance/execution-policy exchanges cross the event bus.

## Non-goals

- Owning the event bus, admission, grants, routing, or capability state (core / `module-runtime`).
- Replacing `server-go/modules/mcp/` for MCP/pluggy tool hosting.
- Loading first-party built-in modules (started by `module-supervisor.sh`).
- Reintroducing in-process native plugins (`dlopen`) or cross-language linking.

## Acceptance criteria

- `module-loader` is registered as an optional module in `tests/baselines/modules/canonical-inventory.yaml` with `src/modules/module-loader/module.yaml` and `server-go/modules/module-loader/`; omitting it leaves zero residue and leaves built-ins and MCP plugins unaffected.
- Artifact verification tests prove fail-closed refusal (with `audit` event emission and zero process execution) on tampered, unsigned, or hash-mismatched packages under both `governance`-backed trust and TOFU hash-pin modes.
- Sandbox host tests exercise both the OS-sandboxed process backend and the WebAssembly backend, proving loaded modules reach only authorized bus queues, cannot bypass `egress`, cannot read core/`vault`/peer memory, and crash in an isolated fault domain.
- Lifecycle tests cover start, health-check, restart-on-crash, drain-and-upgrade, and stop independently per loaded module.
- Safety-boundary tests prove a started-but-unadmitted module cannot map the bus, unmet install/dependency preconditions refuse load with a named dependency error, and `module-loader` never exceeds `execution-policy`.
