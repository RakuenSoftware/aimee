# Proposal: the registration chain and the static thin client

- **State:** rejected
- **Date:** 2026-07-23
- **Rejected:** 2026-12-11

## Rejection rationale (2026-12-11)

This unreviewed 2026-07-23 draft proposed a monolithic three-edge upward registration chain (`module -> Runtime -> Control Plane` and `thin client -> Runtime`) with a custom closed wire schema and hop-bound re-advertisement protocol. Its objectives have since been superseded by a simpler, partially shipped architecture and focused active proposals:

- **Dynamic module command registration & MCP re-advertisement (shipped):** Modules declare commands over the event bus via `DCMD`/`DCMR` (`server-go/modules/memory/commands.go`, `server-go/modules/mcp/`), `src/module_commands.c` registers and withdraws them in `src/command_registry.c`, and MCP `tools/list` + `notifications/tools/list_changed` project live updates.
- **Server-driven thin-client route map, command catalogue & argspecs (shipped + active residual):** `GET /v1/cli/manifest` (`src/server/server_http_config_routes.c`, `src/cli_v1_routes_d.c`) already serves the live `/v1` route map, command catalogue (`src/server/cli_command_defs_data.h`), dynamic module commands, and 160 of 181 argument specs (`src/server/cli_argspec_defs_data.h`). Remaining work to make the thin client completely server-driven is owned by [`server-driven-thin-client.md`](../pending/server-driven-thin-client.md) and [`served-argspec-residual.md`](../pending/served-argspec-residual.md).
- **Runtime/KB capability projection & product boundary (partially shipped + active residual):** `GET /v1/capabilities` (`src/server/server_http_surfaces.c`) already merges `aimee_command_agent_surfaces_json()` with the KB's `/v1/capabilities` projection (`src/modules/kb_client/kb_client.c`). Truthful Runtime/Control capability and effective-config advertisement across products is owned by [`runtime-control-product-boundary-residual.md`](../pending/runtime-control-product-boundary-residual.md).

Keeping this overlapping 1,000-line draft in `pending/` creates a conflicting parallel design against the already-shipped manifest/registry contracts.

## Original summary

Proposed making the thin client static and stateless via a three-edge upward registration chain (`module -> Runtime -> Control Plane`, `thin client -> Runtime`) returning a generation-stamped, closed-schema projection of capability states and declarative `cli`/`tool`/`route`/`web` surface descriptors with incumbent-preserving key uniqueness and end-to-end propagation bounds.
