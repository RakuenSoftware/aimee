# MCP adapter: general bus routing residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`mcp-adapter-optional-module.md`](../done/mcp-adapter-optional-module.md)

## Delivered baseline

The per-plugin Go MCP host (`server-go/modules/mcp/`, shipped under the now-retired `plugin-modules-and-dynamic-command-registration.md` slices) established the bus-routed MCP plugin architecture:

- Each MCP plugin runs as an isolated Go module process (`aimee-module-mcp-*`) with a provisioned principal ref from `plugin_principal_ref_band` (`200..456` in `tests/baselines/modules/canonical-inventory.yaml`) and canonical per-instance event kinds (`4096 + ref*256 + stage` for `StageInvoke=1` and `StageDeclareCommands=2`).
- Outbound SSE/HTTP transport in `server-go/modules/mcp/sse.go` routes through `server-go/modules/egress`.
- `src/module_commands.c` registers and withdraws plugin commands in `src/command_registry.c`, enforces the shared OSV gate (`src/modules/protocols/mcp/mcp_osv_gate.c`) via hash-bound `DCMP` verdicts, dispatches `POST /v1/commands/<group>.<verb>`, and exposes multiplexed group tools (`mcp_group_tool_build()`).

## Current gaps and remaining work

Legacy in-process C MCP federation (`src/modules/protocols/mcp/mcp_client.c` and `src/modules/protocols/mcp/mcp_client_registry.c`, configured via `mcp_clients` in `aimee.yaml`) still remains active alongside `server-go/modules/mcp/` and serves live consumers (`mcp_tools.c`, `src/server/agent/agent_tools.c`, `src/modules/tools/agent_tools_dispatch.c`, `src/server/agent/agent_policy.c`). Completing general bus routing requires:

- **Full bus invocation semantics:** Ensure MCP `StageInvoke` calls over the general event bus enforce end-to-end correlation IDs, caller cancellation propagation, bounded deadlines, and bounded payload sizes without blocking the daemon bus host.
- **Identity, collision, audit & egress parity:** Preserve authenticated tool identity, deterministic collision handling across multiple plugin instances, full bus-tap audit records (`audit`), and `egress` policy enforcement across both Server and KB placements.
- **Retry, idempotency & disconnect recovery:** Define and test explicit retry/idempotency rules (read-only vs mutating tools), clean command withdrawal on plugin crash/disconnect, and automatic re-declaration on reconnect without orphaned registry entries.
- **Server/KB federation migration & C retirement:** Provide a migration path from `aimee.yaml` `mcp_clients` entries to provisioned `server-go/modules/mcp/` instances, relocate the shared `mcp_osv_gate.c` policy into Go (`execution-policy` / `mcp`), prove sustained parity across Server and KB federation, and retire `mcp_client.c` and `mcp_client_registry.c`.

## Acceptance criteria

- `cd server-go && go test -race ./modules/mcp/...` covers correlation propagation, deadline/cancellation handling, bounded payload rejection, retry/idempotency classification, and disconnect/reconnect command withdrawal and re-registration.
- End-to-end Server and KB federation tests prove parity between bus-routed `server-go/modules/mcp/` instances and the retired `mcp_client_registry.c` path, including OSV denial, permission ceilings, `egress` enforcement, and bus-tap audit records.
- A documented and tested migration tool converts existing `aimee.yaml` `mcp_clients` definitions into provisioned plugin module grants/configs.
- `src/modules/protocols/mcp/mcp_client.c` and `src/modules/protocols/mcp/mcp_client_registry.c` are retired once parity and migration gates pass.
