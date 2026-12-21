# Plugin modules: one Go module per MCP server or pluggy plugin, registering into the command list

- **State:** rejected
- **Author:** JBailes
- **Date:** 2026-08-21
- **Rejected:** 2026-12-11

## Rejection rationale (2026-12-11)

All six implementation slices of this proposal are already implemented, tested, and shipped in the repository (and were already marked `[DONE]` inside the draft itself):

- **Slice 1 (Go MCP plugin module):** `server-go/modules/mcp/` implements one-plugin-per-module hosting over `StageInvoke` (`1`) and `StageDeclareCommands` (`2`) using `DCMD`/`DCMR` framing, with outbound HTTP/SSE routed through `server-go/modules/egress`.
- **Slice 2 (Instance identity & event kinds):** Per-instance principal refs are allocated from the reserved `plugin_principal_ref_band` (`200..456`) in `tests/baselines/modules/canonical-inventory.yaml`, with event kinds derived canonically as `4096 + ref*256 + stage` (`server-go/modules/mcp/mcp.go`, `eventkinds_test.go`).
- **Slice 3 (Registration driver, withdrawal, dispatch & push):** `src/module_commands.c` probes attached plugin modules, decodes `DCMR`, registers into `src/command_registry.c`, supports `aimee_command_unregister_module()`, dispatches `POST /v1/commands/<group>.<verb>`, builds multiplexed MCP group tools (`mcp_group_tool_build()`), and emits `notifications/tools/list_changed` on registry generation changes.
- **Slice 4 (Supply-chain & permission admission):** `src/modules/protocols/mcp/mcp_osv_gate.c` shares the OSV gate across both paths, enforces hash-bound `DCMP` verdicts before spawn, and applies fail-closed per-tool permission ceilings.
- **Slice 5 (Pluggy host shim):** `scripts/aimee-pluggy-host.py` serves a pinned pluggy plugin over the unchanged Go MCP module.
- **Slice 6 (Provisioning, operator surface, SSE & live validation):** `scripts/provision-plugin-module.py`, `GET /v1/dashboard/metrics` `plugins` state reporting, `server-go/modules/mcp/sse.go`, and live verification in `docs/validation/plugin-modules-live-on-252.md` are all landed.

The only deferred operational follow-up — migrating existing `aimee.yaml` `mcp_clients` deployments and retiring the legacy C in-process federation path (`src/modules/protocols/mcp/mcp_client.c`, `mcp_client_registry.c`) — is tracked in [`mcp-adapter-bus-routing-residual.md`](../pending/mcp-adapter-bus-routing-residual.md) (extending [`mcp-adapter-optional-module.md`](../done/mcp-adapter-optional-module.md)).

## Original summary

Proposed moving external MCP servers and pluggy plugins from daemon-wide C configuration (`mcp_client_registry.c`) to isolated per-plugin Go module processes (`server-go/modules/mcp/`) that dynamically register and withdraw commands in `src/headers/command_registry.h` over the event bus.
