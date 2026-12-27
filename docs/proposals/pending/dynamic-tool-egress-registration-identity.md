# Proposal: Dynamic tool egress — authenticated registration identity

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`dynamic-tool-egress-classification.md`](../done/dynamic-tool-egress-classification.md)
- **Charter roles:** Enforce / Constrain-Verify.

## Problem and residual scope

The archived parent [`dynamic-tool-egress-classification.md`](../done/dynamic-tool-egress-classification.md) closed the host-CLI allowlist gap by making the built-in allowlist enumerable (`cli_claude_allowed_tools()`, verified by `test_cli_claude_allowlist.c`). However, two structural gaps remain in the current system:

1. **Own-server exemption still keys on a mutable name prefix.** Tools matching `mcp__aimee` / `mcp__aimee__*` are exempted from third-party externalization treatment by tool-name prefix rather than by an authenticated server/installation identity. A malicious or misnamed third-party MCP server configured under the name `aimee` (or a colliding prefix) can inherit in-boundary treatment on primary hook paths (`src/cli/cmd_hooks.c`).
2. **Non-`mcp__` dynamic registrations lack registration-time egress binding.** Built-in tools are statically declared and third-party `mcp__*` tools default to external, while other dynamically registered tools lack a Go-owned registration identity binding their egress class and policy revision at registration and invocation time.

## Current architecture and ownership

Under the Module Doctrine (`docs/ARCHITECTURE.md`):

- **Go `execution-policy`** (`server-go/modules/execution-policy`, principal `17`, event `8449`) owns tool egress classification and per-invocation authorization verdicts.
- **Go `egress`** (`server-go/modules/egress`, principal `32`, events `12289`–`12295`) owns governed outbound HTTP/SSE transport for Go modules and remote MCP connections, binding caller identity, destination, purpose, and policy revision.
- **C transport and MCP client adapters** (`src/modules/protocols/mcp/`, `src/cli/cmd_hooks.c`, `src/server/`) transport registration metadata and enforce the returned Go verdict; they do not classify egress by string prefix.
- **Audit / WORM** (`src/modules/audit/`, observability bus) records registration identity, resolved egress class, and the policy revision used at invocation without logging secrets or raw arguments.

## Design

### 1. Authenticated registration identity

Every dynamically registered tool server (including Aimee's own MCP server and external MCP servers) is bound at registration/connection time to an immutable, authenticated identity record:

- **Own Aimee server identity:** attested via the local socket / server instance identity (non-spoofable by an external MCP server name or manifest).
- **External MCP servers:** bound to their configured server principal, verified transport/manifest digest (`src/artifact_trust.c`), and exact egress destination binding from `server-go/modules/egress` (where remote).
- **Host-CLI tools:** bound to the attested client harness profile and enumerable catalog revision.

### 2. Identity-derived egress classification

- Remove the `mcp__aimee` / `mcp__aimee__*` string-prefix exemption from egress/externalization checks.
- Derive each dynamic tool's egress class (`local_only`, `in_boundary_aimee`, `external`, `command_inspected`) in `server-go/modules/execution-policy` from the authenticated registration identity and declared capability, defaulting unknown or unauthenticated registrations to fail-closed (`external` / deny pre-delivery).
- Reject identity changes on reconnect without explicit re-registration, reject tool-name collisions across distinct registration identities, and reject unauthenticated registrations closed.

### 3. Auditability

Emit bounded, content-free ledger metadata (via the event bus / WORM path) recording:

- registration identity handle (server principal / installation ID, never credentials);
- canonical tool name and resolved egress class;
- `policy_revision` evaluated at invocation;
- verdict (`allow` / `deny` / `approval_required`) and stable denial reason on collision, identity drift, or unauthenticated registration.

## Acceptance criteria

- **Forged prefix rejection:** A third-party MCP server named `aimee` exposing `mcp__aimee__*` tools is NOT granted own-server exemption; it is classified as external and gated accordingly.
- **Identity stability and rotation:** Reconnecting an MCP server with a changed identity or manifest digest fails closed until re-registered/re-approved; explicit identity rotation updates the binding and records the transition in audit.
- **Collision rejection:** Two distinct servers attempting to register overlapping canonical tool names fail closed with a typed collision error.
- **Unauthenticated rejection:** Dynamic tool registration without a verified server/installation identity is rejected closed.
- **Host-CLI parity:** Existing enumerable host-CLI tools (`Read`, `Edit`, `Write`, `Glob`, `Grep`, `NotebookEdit`, `Bash`, `WebFetch`, `WebSearch`) retain unchanged behavior and fail-closed coverage.
- **Audit evidence:** Invocation and registration-denial audit rows include registration identity, resolved egress class, and policy revision with zero raw arguments or secrets.
