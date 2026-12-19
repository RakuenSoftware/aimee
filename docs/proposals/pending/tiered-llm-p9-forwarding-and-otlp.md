# P9 residual: telemetry forwarding and OTLP

- **State:** pending
- **Updated for current system:** 2026-12-11

**Archived parent:** [`tiered-llm-p9-telemetry-tiering.md`](../done/tiered-llm-p9-telemetry-tiering.md)

## Current codebase state

Significant OTLP foundations have shipped since the parent proposal:

- **Go `observability` module (`server-go/modules/observability/`):** `observability.go`, `otlp_config.go`, `metrics_server.go`, and `tap.go` (`docs/modules/observability.md`) already implement OpenTelemetry OTLP/HTTP export for logs (`otlploghttp`), metrics (`otlpmetrichttp`), and traces (`otlptracehttp`), plus `TapObserver` for content-free bus-event instrumentation and Prometheus scraping.
- **C OTLP trace exporter (`src/server/otel.c`, `src/headers/otel.h`):** Exports buffered C spans as OTLP/HTTP JSON to `{endpoint}/v1/traces`.
- **IR metrics (`src/modules/ir/aimee_ir_metrics.c`):** Tracks core IR counters locally in C.
- **Remaining gaps:**
  1. Server telemetry does not yet forward structured tenant/trace-attributed telemetry to a configured fleet/KB authority over governed transport (`egress`).
  2. C-side `src/server/otel.c` exports traces only (no unified OTLP metrics/logs pipeline or bounded drop-accounting parity with Go `observability`).
  3. IR-stage metrics (`src/modules/ir/aimee_ir_metrics.c`) do not yet expose complete per-stage latency histograms, token counts, error classes, and fallback counters into `observability`.
  4. End-to-end redaction, sampling, collector-outage retry, and drop-accounting behavior lack an automated OTLP collector interoperability and failure-mode test suite.

## Ownership and Module Doctrine alignment

- **Go `observability` (`server-go/modules/observability/`)** is the single telemetry contract and OTLP export owner for logs, metrics, and traces. Outbound remote OTLP export and authority forwarding must respect TLS, header redaction, and `egress` / deployment custody boundaries; content-bearing diagnostics stay on `LocalLogger` and never leave the host.
- **Event bus + `TapObserver`:** C stages (including `ir`, `translation`, and `gateway`) emit bounded, content-free metadata over the event bus rather than maintaining parallel network exporters in C (`src/server/otel.c` is a transitional surface to converge onto `observability`).
- **`audit` (`docs/modules/audit.md`):** Remains separate from telemetry; telemetry drop/sampling never weakens WORM audit durability.

## Remaining deliverables and acceptance criteria

1. **Authority forwarding with tenant & trace identity:** Implement governed telemetry forwarding from Server `observability` to a configured authority endpoint, preserving tenant/organization identity, service identity, and W3C trace context (`traceparent`) while keeping prompts, credentials, and raw payloads strictly excluded.
2. **Unified OTLP export with bounded queues and drop accounting:** Ensure metrics, traces, and structured logs export through `server-go/modules/observability/` with explicit bounded queues, backpressure, outage/retry backoff, and exported drop-counter metrics (`aimee.telemetry.dropped` by signal and reason) so collector outages never block request handling or leak memory.
3. **Complete IR-stage telemetry:** Expose IR-stage latency, input/output/cached token counts, typed error classes, and provider/wire fallback counters from `src/modules/ir/aimee_ir_metrics.c` (via bus metadata) into `server-go/modules/observability/` instruments with bounded label cardinality.
4. **Redaction & sampling policy:** Document and enforce redaction and sampling rules in `server-go/modules/observability/` with unit tests proving sensitive headers, prompts, tool arguments, and secrets are stripped before export.
5. **Collector interoperability & failure-mode tests:** Add an automated test harness against a real OTLP/HTTP receiver verifying trace/metric/log ingestion, TLS enforcement, collector-down retry/drop accounting, and clean flush/shutdown.
