# Memory reliability: remaining promotion and adapter work

- **State:** rejected (2027-01-01; moved from `pending/` — cannot be finished in current repository/environment state).
- **Reconciled:** 2026-10-08. This consolidates the unqualified extensions of the archived MR-01–18 program; implementation completion is not adaptive-policy promotion.

## Implemented foundation

The [program](../done/memory-reliability-00-program.md), [delivery tracker](../done/memory-reliability-delivery.md) and [frozen release closeout](../../validation/memory-mr18-release-2026-09-27.md) record the completed eligibility, mutations, budgets, lineage, coverage, traces, observe contracts, telemetry, ranking selector, horizons, index generations, views, task projections, hygiene, procedure attribution, supported actions, clean retry and evaluation gates. All associated inventories/closeouts are archived in done. Frozen acceptance manifests continue to pin the original source revision and its original pending paths; those historical pins must not be rewritten to pretend they ran on this revision.

## Pending deliverables and gates

1. MR-07 enforcement: independent frozen code-navigation tasks, supported model/token accounting, explicit estimated-cost basis and powered paired quality/latency/cost noninferiority. Observe acceptance does not satisfy this gate; operator promotion was deferred.
2. MR-09 adaptive ranking: representative traffic and adequately powered held-out pairs. The six-training/six-held-out pilot selected all arms with zero exposure and established no lift. Decision-time propensity, grouped feedback and promotion are owned by [the consolidated ranking proposal](retrieval-ranking-feedback-and-promotion.md), not duplicated here.
3. MR-08/10 optional collection and utility policies: establish domain-specific baselines, tune only on training splits, retain clock/correction invalidation, document rollback and qualify before activation.
4. MR-15 automatic host-execution procedure attribution and fitted cost policy: supply a real adapter and provenance-bound outcomes; current reporting is observe-only.
5. MR-16 external action adapters beyond the documented local-file adapters: scoped identity, exact destination/effect binding, idempotency, ambiguous-outcome handling and adversarial integration acceptance for each adapter.
6. MR-17 clean retry: live-model quality and cost qualification before promotion. Exact token-cap enforcement is unsupported; do not present estimated costs as billed cost or the controlled provider fixture as live quality.
7. MR-18 ongoing paired live quality/latency/cost and semantic trajectory measurement: invariant gates and CT109 upgrade acceptance are already implemented; they do not establish production benefit.

Acceptance retains the frozen MR-18 policy: complete manifests, at least 30 independent pairs, 10,000 paired bootstrap resamples, explicit seeds/models/budgets/flags/cost basis, observed risk/coverage and refusal of incomplete/underpowered promotion. Preserve optional defaults until the relevant gate passes. Conversational production qualification is also covered by [conversational memory](conversational-memory-and-human-interaction.md).

## Archived source records

- [memory-reliability-01-closeout.md](../done/memory-reliability-01-closeout.md).
- [memory-reliability-01-serving-inventory.md](../done/memory-reliability-01-serving-inventory.md).
- [memory-reliability-01-unified-eligibility-and-validity.md](../done/memory-reliability-01-unified-eligibility-and-validity.md).
- [memory-reliability-02-authority-preserving-mutations.md](../done/memory-reliability-02-authority-preserving-mutations.md).
- [memory-reliability-02-closeout.md](../done/memory-reliability-02-closeout.md).
- [memory-reliability-03-closeout.md](../done/memory-reliability-03-closeout.md).
- [memory-reliability-03-final-payload-context-budgets.md](../done/memory-reliability-03-final-payload-context-budgets.md).
- [memory-reliability-04-closeout.md](../done/memory-reliability-04-closeout.md).
- [memory-reliability-04-evidence-lineage-and-independent-support.md](../done/memory-reliability-04-evidence-lineage-and-independent-support.md).
- [memory-reliability-04-producer-inventory.md](../done/memory-reliability-04-producer-inventory.md).
- [memory-reliability-05-context-sufficiency-and-bounded-recovery.md](../done/memory-reliability-05-context-sufficiency-and-bounded-recovery.md).
- [memory-reliability-06-ranking-traces-and-context-receipts.md](../done/memory-reliability-06-ranking-traces-and-context-receipts.md).
- [memory-reliability-07-task-exploration-contracts.md](../done/memory-reliability-07-task-exploration-contracts.md).
- [memory-reliability-08-retrieval-health-telemetry.md](../done/memory-reliability-08-retrieval-health-telemetry.md).
- [memory-reliability-09-fair-hybrid-ranking-and-exposure.md](../done/memory-reliability-09-fair-hybrid-ranking-and-exposure.md).
- [memory-reliability-10-deterministic-utility-horizons.md](../done/memory-reliability-10-deterministic-utility-horizons.md).
- [memory-reliability-11-embedding-generations-and-index-freshness.md](../done/memory-reliability-11-embedding-generations-and-index-freshness.md).
- [memory-reliability-12-served-memory-views-and-claim-cards.md](../done/memory-reliability-12-served-memory-views-and-claim-cards.md).
- [memory-reliability-13-disposable-task-projections.md](../done/memory-reliability-13-disposable-task-projections.md).
- [memory-reliability-14-proposal-only-memory-hygiene.md](../done/memory-reliability-14-proposal-only-memory-hygiene.md).
- [memory-reliability-15-procedure-outcomes-and-task-cost.md](../done/memory-reliability-15-procedure-outcomes-and-task-cost.md).
- [memory-reliability-16-evidence-bound-actions-and-composition.md](../done/memory-reliability-16-evidence-bound-actions-and-composition.md).
- [memory-reliability-17-clean-retry-context.md](../done/memory-reliability-17-clean-retry-context.md).
- [memory-reliability-18-evaluation-parity-and-release-gates.md](../done/memory-reliability-18-evaluation-parity-and-release-gates.md).
- [memory-reliability-g0-closeout.md](../done/memory-reliability-g0-closeout.md).
- [memory-reliability-migration-history.md](../done/memory-reliability-migration-history.md).
- [memory-reliability-requirements-coverage.md](../done/memory-reliability-requirements-coverage.md).
- [memory-reliability-retrieval-compatibility.md](../done/memory-reliability-retrieval-compatibility.md).

## Rejection rationale (2027-01-01)

Requires >=30 independent paired live LLM/KB trials, 10,000 bootstrap resamples, and live external action adapters before promoting adaptive MR policies (`aimee-kb` is not configured).
