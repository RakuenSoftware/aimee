# Synthesis sidecar throughput validation

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`synthesis-sidecar-and-embedder-axis.md`](../done/synthesis-sidecar-and-embedder-axis.md)

## Delivered foundation

Synthesis is now an independently published, baked-model, mTLS-protected sidecar (`Dockerfile.llm`) in two shipped variants (`aimee-llm-e2b` at `qat-UD-Q4_K_XL` and `aimee-llm-e4b` at `UD-Q6_K_XL`), deployed via `compose.yaml` / `compose.kb.yaml` (`profiles: [synthesis]`) with stunnel mTLS termination and `SYNTHESIS_ENDPOINT` routing. The old in-container KB synthesis image has been retired; `Dockerfile.server` carries no llama.cpp or weights.

## Remaining work

Measure the steady-state overhead of the container-network + stunnel mTLS hop against direct in-sidecar loopback (`127.0.0.1` inside `aimee-llm`) for both shipped variants (`aimee-llm-e2b` at `qat-UD-Q4_K_XL` and `aimee-llm-e4b` at `UD-Q6_K_XL`) after model warm-up. Separate:

- TLS/mTLS handshake time (new connection vs keep-alive);
- container-network + stunnel transport overhead;
- prompt evaluation throughput (prompt tok/s); and
- generation throughput (gen tok/s) at the shipped quants (closing the gap noted in [`docs/SYNTHESIS_MODELS.md`](../../SYNTHESIS_MODELS.md), where CPU throughput figures are currently carried over from Q8_0 `llama-bench`).

## Ownership and Module Doctrine alignment

- Benchmark harness, corpus fixtures, and result reporting belong to the `benchmarks` domain (`benchmarks/` and `docs/BENCHMARKS.md`).
- Measurement must follow [`docs/BENCHMARKS.md`](../../BENCHMARKS.md) reporting rules (commit, dirty state, hardware, image digests, quant, slots, warmup, concurrency, latency percentiles, and raw machine artifacts).

## Acceptance criteria

- A reproducible benchmark script and committed result artifact record host CPU/GPU/RAM, exact `aimee-llm-e2b` and `aimee-llm-e4b` image digests and shipped quants, prompt corpus, concurrency, warm-up, p50/p95/p99 latency breakdown (handshake, transport, prompt eval, generation), and steady-state tok/s for both loopback and stunnel mTLS paths.
- The report updates or cross-links [`docs/SYNTHESIS_MODELS.md`](../../SYNTHESIS_MODELS.md) with measured shipped-quant throughput figures and states an explicit acceptable mTLS-hop regression budget (or opens a focused performance follow-up if exceeded).
