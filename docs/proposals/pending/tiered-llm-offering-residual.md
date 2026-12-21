# Tiered LLM offering: remaining program scope

- **State:** pending
- **Updated for current system:** 2026-12-11

**Archived parents:** [`tiered-llm-offering.md`](../done/tiered-llm-offering.md) and [`tiered-llm-offering.plan.md`](../done/tiered-llm-offering.plan.md)

## Completed phases

Phases P1, P3, P4, P5, P7, P8, and P10 are represented by shipped code and/or completed slice proposals under `docs/proposals/done/`. In addition, foundational building blocks for the remaining three phases have shipped in the Go module architecture:

- **Governed outbound HTTP/SSE (`egress`):** `server-go/modules/egress/` (principal 32, event kinds 12289–12295, `docs/modules/egress.md`) enforces DNS pinning, credential sealing, and bounded HTTP/SSE for Go process modules.
- **Provider roster and routing policy v2 (`providers` + `routing`):** `server-go/modules/providers/` (`catalog.go`, `metadata.go`) and `server-go/modules/routing/` (`docs/modules/routing.md`) own provider/model registrations, explicit pricing overrides, and competence/cost-based selection.
- **OpenTelemetry runtime (`observability`):** `server-go/modules/observability/` (`observability.go`, `otlp_config.go`, `tap.go`, `docs/modules/observability.md`) provides OTLP/HTTP export for logs, metrics, and traces plus content-free bus tap observation.

## Remaining program gates

Three phase-specific residual proposals remain open and authoritative:

1. **P2b — Server-to-KB forwarding and true end-to-end streaming:** [`tiered-llm-p2b-forwarding-and-streaming.md`](tiered-llm-p2b-forwarding-and-streaming.md)
2. **P6 — Native Bedrock `InvokeModel`-family adapters and current pricing coverage:** [`tiered-llm-p6-native-invokemodel-and-pricing.md`](tiered-llm-p6-native-invokemodel-and-pricing.md)
3. **P9 — Telemetry authority forwarding, OTLP/log export integration, and remaining IR metrics:** [`tiered-llm-p9-forwarding-and-otlp.md`](tiered-llm-p9-forwarding-and-otlp.md)

## Acceptance criteria

This program residual closes only when:

1. All three sibling residual proposals (`P2b`, `P6`, `P9`) pass their acceptance criteria and transition to `done/`.
2. An integrated tier-matrix validation run verifies local Server, remote thin-client mTLS, Server→KB forwarding, Bedrock Converse + InvokeModel, and OTLP telemetry export together without direct-egress bypasses or tenant-identity loss.
