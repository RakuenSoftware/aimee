# P2b residual: KB forwarding and true streaming

- **State:** pending
- **Updated for current system:** 2026-12-11

**Archived parent:** [`tiered-llm-p2-kb-egress-authority.md`](../done/tiered-llm-p2-kb-egress-authority.md)

## Current codebase state

- **Governed module egress exists (`server-go/modules/egress/`):** Principal `32` (event kinds `12289`–`12295`, `docs/modules/egress.md`) already owns governed outbound HTTP and SSE (`sse.go`, `http.go`, `credential.go`, `vault_pipe.go`) for Go process modules with DNS pinning, sealed credentials, and content-free audit metadata.
- **Server-to-KB boundary:** `docs/ARCHITECTURE.md` establishes authenticated typed `/v1` HTTP between `aimee-server` and `aimee-kb` (currently used for shared memory, code search, and curation), with no shared database or cross-instance event bus.
- **Remaining gap:** Server-to-KB LLM inference forwarding — where an admitted Server delegates outbound provider execution to KB as the egress authority — does not yet propagate full actor/organization/request/policy identity end to end or stream provider tokens across Server ↔ KB ↔ provider without whole-response buffering.

## Ownership and Module Doctrine alignment

- **Go `egress` (`server-go/modules/egress/`):** Sole outbound HTTP/SSE dialer on both Server (when forwarding to KB) and KB (when dialing upstream providers). No module may open a direct socket.
- **Go `execution-policy` (`server-go/modules/execution-policy/`):** Authorizes egress mode (`direct` vs `kb_forwarded`), tenant/org identity binding, and fails closed if direct egress is forbidden.
- **C HTTP/TLS edge (`src/server/`, `src/kb/`):** Mechanical `/v1` streaming transport only; propagates cancellation, deadlines, and backpressure without buffering full response bodies.
- **Go `observability` & `audit`:** Preserve `request_id` / `correlation_id` across Server → KB → provider hops so WORM audit records and traces correlate end to end.

## Remaining deliverables and acceptance criteria

1. **Identity-preserving forwarding:** Forward admitted Server LLM requests to KB over authenticated `/v1` with actor principal, organization/tenant scope, request/correlation ID, and effective policy version intact; KB rejects unsigned, mismatched, or missing identity envelopes fail-closed.
2. **True end-to-end streaming:** Stream provider SSE/chunked output from upstream provider → KB `egress` → KB `/v1` edge → Server `egress` → client without whole-response buffering, maintaining bounded memory regardless of response length.
3. **End-to-end control propagation:** Propagate client disconnect/cancellation, request deadlines, slow-consumer backpressure, typed upstream errors, and audit correlation IDs across every hop so an abandoned client cancels the upstream provider call promptly.
4. **No bypass and no tenant bleed:** Prove via negative integration tests that when KB-egress-authority mode is enabled, Server cannot fall back to direct provider egress and concurrent multi-tenant requests never share credentials, buffers, or identity headers.
5. **Failure-mode integration suite:** Add integration tests covering client disconnect mid-stream, slow consumer backpressure, retry-before-first-byte vs. no-retry-after-partial-stream, KB unreachable fail-closed behavior, and partial-stream terminal audit records.
