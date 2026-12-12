# Retrieval ranking, grouped feedback and measured promotion

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Consolidation — 2026-10-08:** remaining work from `learning-to-rank-activation-and-ipw-residual.md`, `kb-hybrid-outcome-wiring-residual.md`, `per-query-feature-persistence-residual.md`, and [the completed slice of memory-query-classification-and-fitted-route-weights.md](../done/memory-query-classification-and-fitted-route-weights.md).

## Existing implementation

The Go `memory` owner (`server-go/modules/memory/`: `selection_policy.go`, `trace_store.go`, `benchmark_diagnostics.go`, `benchmark_score.go`, `cmd/aimee-memory-eval`) and `learning` (`server-go/modules/learning/`) already implement the whole-token query sweep, baseline pairwise objective, IPW weight consumption, per-document overlap, capture plumbing, offline fitting, and fail-closed promotion gate. See [learning-to-rank](../done/learning-to-rank-from-interactions.md), [KB outcome wiring](../done/kb-hybrid-outcome-wiring.md), and [query grouping](../done/per-query-grouping-key-for-ranking.md).

These foundations do not yet establish decision-time propensity logging, durable grouped feature rows across all serving paths, or measured live uplift.

## Remaining deliverables

1. **Scored query classification and fitted route weights:** Implement calibrated query classification, fitted route weights, and deterministic diversity/sufficiency across candidate channels inside `server-go/modules/memory/`. Preserve the whole-token sweep (rejecting false substring matches such as `ship` in `relationship`, `fix` in `fixture`, `add` in `address` while keeping admitted inflections `s`/`es`/`ed`/`d`/`ing` and punctuation). Authority, scope, budget, and coverage guards remain strictly independent of learned scores.
2. **Bounded candidate-pool capture with decision-time propensity:** Capture the complete bounded candidate pool (or an explicitly sampled pool) rather than only the top 8 candidates. At selection time, persist the actual serving policy probability, sampling decision, candidate ranks/features, and outcome linkage; derive capped inverse-propensity weights strictly from observed decision-time probabilities, never retrospective estimates.
3. **Durable query/retrieval grouping keys:** Persist a durable grouping key on all feature rows via Go `postgres`. Backfill only provable groupings and quarantine legacy ungrouped rows. Ensure fitting, diagnostics, and retention operate on grouped sets so newly admitted rows never emit `missing_grouping_key`. Cover concurrent identical queries, retries, and cross-tenant separation.
4. **Authenticated evaluation-feedback ingestion:** Add explicit evaluation-feedback ingestion with authenticated provenance and idempotency; expose missing/invalid propensity and feedback-lag diagnostics. Bot repetition or agreement must never be treated as independent evidence or a positive human outcome.
5. **Measured activation of `learning_implicit_retrieval_outcome`:** Decide activation (currently off by default) with a strict volume cap and rollback path, requiring real time-split held-out data, segment non-regression gates, and adequate statistical power across representative traffic (including conversational memory). Never fit and evaluate on the same query groups.

## Acceptance criteria

- Logged impressions reproduce the exact serving policy and contain durable grouping keys, candidate ranks/scores, sampling decisions, observed decision-time propensity, and outcome linkage.
- A planted known-worse policy scores worse under capped IPW; concurrent identical queries and retries preserve exact grouping without cross-scope leakage.
- Held-out promotion gates refuse underpowered evidence, expose per-segment regressions, and verify rollback. Evaluation compares answer correctness, useful context, unsupported claims, latency, and token cost rather than retrieval counts alone.
- MR-09/MR-18 qualification policy remains coordinated with [promotion residuals](memory-reliability-promotion-and-adapter-residuals.md).

## Archived source records

- [learning-to-rank-from-interactions.md](../done/learning-to-rank-from-interactions.md)
- [memory-query-classification-and-fitted-route-weights.md](../done/memory-query-classification-and-fitted-route-weights.md)
