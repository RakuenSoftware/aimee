# Proposal: mTLS transport performance — rollout evidence and default promotion

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`mtls-transport-performance.md`](../done/mtls-transport-performance.md)
- **Related:** [`tiered-llm-p8-thinclient-mtls.md`](../done/tiered-llm-p8-thinclient-mtls.md), [`v1-stability-and-distributed-validation.md`](v1-stability-and-distributed-validation.md).
- **Charter roles:** Constrain-Verify / Gate-Promote.

## Delivered foundation

All transport engineering packets from [`mtls-transport-performance.md`](../done/mtls-transport-performance.md) are merged in the C transport layer (`src/server/auth/server_tls.c`, `src/kb/http/`, thin-client HTTP/TLS transport):

- **P0:** Reproducible transport benchmark harness, impairment profiles, and `latency_slo.v1` evaluation contract.
- **P1/P2/P4:** Fail-closed certificate issuer/serial authority checks, bounded concurrent KB mTLS serving, strict reusable HTTP/1.1 framing, bounded Server→KB and per-thread thin-client TLS connection pooling, and long-lived TLS contexts/session reuse (streaming stays one-shot; TLS 0-RTT remains disabled).
- **P3:** Negotiated bounded gzip for allowlisted buffered thin-client routes with codec-less fallback.
- **P7 mechanism:** Independent, live-reloadable, default-off rollout flags.

Per the Module Doctrine (`docs/ARCHITECTURE.md`), mTLS and `/v1` HTTP transport remain C-owned; no new Go transport implementation is required here. Every reused authenticated connection still enforces per-request certificate revocation (`tiered-llm-p8a-mtls-per-request-revocation.plan.md`) and route capability checks.

## Remaining deliverables

This residual tracks the **operational measurement and promotion evidence** required before flipping any transport optimization flag from default-off to default-on:

1. **10k-attempt performance matrix.** Run the declared ≥10,000-attempt benchmark profiles across thin-client↔Server and Server↔KB links (local loopback, LAN, and impaired-WAN profiles) and publish reproducible `latency_slo.v1` artifacts (p50/p95/p99 latency, error rate, wire bytes, CPU utilization, handshake rate).
2. **24-hour rollout cohorts.** Execute P7 canary cohorts over ≥24 hours with an unenabled control cohort, automatic rollback triggers active, and full accounting of connection resets, framing errors, revocation rejections, and rollback events.
3. **Gzip default decision.** Decide whether thin-client buffered JSON/text (≥4 KiB) and Server→KB buffered JSON/text (≥16 KiB) promote to gzip-on based on measured thresholds (Server→KB requires ≥10% end-to-end latency reduction or ≥35% wire-byte reduction without regressing CPU or p99 latency).
4. **HTTP/2 and P6 gate evaluation.** Record an explicit pass/defer decision for HTTP/2 (eligible only if pooled HTTP/1.1 still hits a measured multiplexing bottleneck) and P6 request batching (eligible only if traces identify repeated safe sequential calls).
5. **Operator runbook and default promotion record.** Document the promoted defaults, rollback flags, health/error metrics, and operator runbook under `docs/`.

## Acceptance criteria

- Checked-in or archived reproducible benchmark artifacts cover ≥10,000 attempts per profile for both thin-client↔Server and Server↔KB mTLS links with zero silent revocation or identity-binding regressions.
- A ≥24-hour cohort report documents canary vs control metrics, zero unrecovered framing/pool leaks, and verified live rollback to one-shot uncompressed HTTP/1.1.
- Written promotion decisions (with measured numbers) exist for thin-client gzip, Server→KB gzip, HTTP/2, and P6.
- Default config flags are updated only for features that passed their documented gates, accompanied by an operator runbook.
