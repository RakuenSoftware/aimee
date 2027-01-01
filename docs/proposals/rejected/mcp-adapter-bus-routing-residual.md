# MCP adapter: general bus routing residual

- **State:** rejected (2027-01-01; moved from `pending/` — cannot be finished in current repository/environment state).

**Archived parent:** [`mcp-adapter-optional-module.md`](../done/mcp-adapter-optional-module.md)

## Remaining deliverables

- Host MCP invocation on the general event bus with correlation, cancellation, deadline, and bounded payload semantics.
- Preserve authenticated tool identity, collision handling, audit records, and egress policy across the bus boundary.
- Define retry/idempotency behavior and disconnect recovery.
- Prove parity with the existing server/KB federation and invocation path before switching defaults.

## Rejection rationale (2027-01-01)

Requires hosting MCP federation and invocation on the shared-memory event bus with parity proof against live server/KB federation (`aimee-kb` is not configured).
