# Proposal: Server-driven thin client: the client knows transport, nothing else

- **State:** pending
- **Updated for current system:** 2026-12-11

## Thesis

The thin client (`aimee`) is a presentation and transport surface, not a second implementation of the server API. Its only legitimate local concerns are transport (endpoint resolution, TLS/mTLS, bearer), terminal I/O (TTY, width, color, paging, signals, exit codes), local resources the server cannot reach directly (workspace filesystem via the reverse-channel `src/modules/workspace/cli_workspace_serve.c`), and the minimal bootstrap commands required before a server is reachable (`remote`, `version`, `help`).

Everything that describes **what the server can do** — routes, command catalogue, help text, argument schemas, and presentation structure — belongs on the server so that a new server capability is usable from an existing client binary with no client rebuild.

## Delivered progress

Significant phases of this proposal have already landed:

1. **DONE — Route map served at runtime:** `GET /v1/cli/manifest` (`src/server/http/server_http_config_routes.c`) serves the live `/v1` route map from `g_v1_routes[]`; `src/cli/cli_v1_routes_d.c` fetches it at runtime and the compiled 245-row client route table is gone (`scripts/gen-cli-v1-routes.py` is now an extractor for `scripts/check-cli-v1-routes.py` only).
2. **DONE — Command catalogue served at runtime:** `src/server/cli_command_defs_data.h` rides `GET /v1/cli/manifest`, and `src/cli/cli_main.c` keeps only a small bootstrap set while rendering server-supplied commands.
3. **PARTIALLY DONE — Dynamic module command registration:** `src/module_commands.c` probes bus-attached modules (such as `server-go/modules/memory/commands.go` and `server-go/modules/mcp/`), decodes `DCMD`/`DCMR`, calls `aimee_command_register` / `aimee_command_unregister_module` in `src/command_registry.c`, dispatches `POST /v1/commands/<group>.<verb>`, and merges dynamic entries into `GET /v1/cli/manifest` and MCP `tools/list` (`notifications/tools/list_changed`).
4. **PARTIALLY DONE — Served argument specs:** PR #2821 moved 160 of 181 CLI-reachable methods onto declarative argument specs in `src/server/cli_argspec_defs_data.h` served via `GET /v1/cli/manifest`. The remaining 21 compiled-marshaller methods are tracked in [`served-argspec-residual.md`](served-argspec-residual.md).

## Current gaps and remaining work

1. **Move built-in command definitions from static C tables to module ownership:** Built-in commands are still declared in hand-maintained tables (`src/server/cli_command_defs_data.h`, `src/cmd_table.c`, `g_v1_routes[]`) rather than declared by their owning Go modules under `server-go/modules/` over the event bus (`DCMD`/`DCMR`) or from module descriptors (`src/modules/*/module.yaml`). Populate `command_registry.h` from owning modules so `GET /v1/cli/manifest` and `GET /v1/capabilities` have a single runtime source.
2. **Retire remaining client-side marshallers and command tables:** Close the remaining 21 methods in [`served-argspec-residual.md`](served-argspec-residual.md) (or evaluate a capability-gated `POST /v1/cli` structured invocation endpoint) so `src/cli_v1_routes*.c` and `src/cmd_table.c` no longer duplicate server command knowledge.
3. **Formalize the bootstrap allowlist:** Turn the client-local bootstrap set (`remote`, `version`, offline diagnostics, and local-only `chat`/`launch` boundaries) into an explicit, tested contract rather than an informal convention.
4. **Explicit wire-version negotiation:** Extend `manifest_version` handling into explicit client/server wire-version negotiation so an incompatible client receives an actionable upgrade message (`"this client speaks v1, this server requires v2"`) instead of a generic route or HTTP failure.

## Module Doctrine alignment

- Under `docs/ARCHITECTURE.md`, C owns the `/v1` HTTP surface (`GET /v1/cli/manifest`, `POST /v1/commands/...`, and any future `POST /v1/cli` ingress) and the event bus; owning Go modules under `server-go/modules/` declare and serve their commands over the bus.
- No server-side policy or domain logic moves into the thin client.

## Non-goals

- Changing the semantics of existing commands.
- Moving interactive client-local `chat`/`launch` execution off the client host until covered by the reverse-channel.
- Delivering executable client-side code over `GET /v1/cli/manifest` (binary distribution and signing are owned separately by [`server-served-thin-client.md`](server-served-thin-client.md)).

## Acceptance criteria

- A thin client built at commit *N* discovers, displays help for, and invokes a new Go-module command added at commit *N+1* with zero client rebuild.
- Built-in module commands declare themselves via the same bus/descriptor registration path as plugin modules (`src/module_commands.c` -> `src/command_registry.c`), eliminating duplicate static command tables (`src/server/cli_command_defs_data.h`, `src/cmd_table.c`).
- A capability denied by authorization/policy is identically denied through any server-driven CLI dispatch path.
- Wire-version mismatch tests prove an older client receives an explicit upgrade message naming client and server wire versions.
- Bootstrap allowlist tests prove every declared offline command works with no reachable server and no undeclared command silently falls back to local execution.
