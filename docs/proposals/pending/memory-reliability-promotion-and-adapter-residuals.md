# Memory reliability: remaining promotion and adapter work

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Reconciled:** 2026-10-08. Consolidates the unqualified extensions of the archived MR-01–18 program; implementation completion is not adaptive-policy promotion.

## Implemented foundation

The [program](../done/memory-reliability-00-program.md), [delivery tracker](../done/memory-reliability-delivery.md), and [frozen release closeout](../../validation/memory-mr18-release-2026-09-27.md) record the completed Go `memory` + `postgres` implementation across `server-go/modules/memory/` and `server-go/modules/learning/`: unified eligibility (`validity.go`), authority-preserving mutations (`mutations.go`, `public_mutations.go`, `personal_versions.go`, `correction_proposals.go`), byte-level context budgets (`context_budget.go`, `context_assembly.go`), evidence lineage, coverage/recovery planning (`typed_context.go`), ranking traces and receipts (`trace_store.go`, `source_release.go`), observe-mode exploration contracts (`ingress_assembly.go`), retrieval health telemetry (`retrieval_health_*.go`), hybrid ranking selector (`selection_policy.go`), deterministic utility horizons (`utility_horizon*.go`), versioned embedding generations, served views and claim cards (`served_view.go`, `served_view_store.go`), disposable task projections, proposal-only hygiene (`hygiene_preview.go`, `hygiene_run.go`), procedure outcome tracking (`server-go/modules/learning/procedure_experience.go`), local-file evidence-bound actions (`action_evidence.go`), clean retry, and evaluation gates (`cmd/aimee-memory-eval`).

All associated inventories and closeouts are archived in `docs/proposals/done/`. Frozen acceptance manifests pin their original source revisions and historical paths and must not be rewritten.

## Pending deliverables and gates

1. **MR-07 enforcement qualification:** Run independent frozen code-navigation tasks with supported model/token accounting, explicit estimated-cost basis, and powered paired quality/latency/cost noninferiority before enabling adaptive exploration-contract enforcement beyond the default `observe` mode.
2. **MR-09 adaptive ranking qualification:** Collect representative traffic and adequately powered held-out pairs (the 6-train / 6-held-out pilot had zero exposure and established no lift). Decision-time propensity, grouped feedback, and promotion are owned by [the consolidated ranking proposal](retrieval-ranking-feedback-and-promotion.md) and not duplicated here.
3. **MR-08 / MR-10 optional collection and utility-horizon policies:** Establish domain-specific baselines for `AIMEE_MEMORY_UTILITY_HORIZON_POLICY` (`utility_horizon_policy.go`), tune only on training splits, retain clock/journal/correction invalidation, document rollback, and qualify before operator activation.
4. **MR-15 automatic host-execution procedure attribution and fitted cost policy:** Wire a real host-execution adapter into `server-go/modules/learning/procedure_experience.go` with provenance-bound outcomes; current reporting remains observe-only.
5. **MR-16 external action adapters beyond local files:** Extend `action_evidence.go` and `execution-policy` to external action adapters with scoped identity, exact destination/effect binding, idempotency, ambiguous-outcome handling, and adversarial integration tests per adapter.
6. **MR-17 clean retry qualification:** Qualify live-model quality and cost before promotion. Exact provider-bound token-cap enforcement remains unsupported (`unsupported_mode`); report estimated costs explicitly and never treat controlled provider fixtures as live-model quality.
7. **MR-18 ongoing paired live quality/latency/cost and trajectory measurement:** Invariant gates and upgrade acceptance are implemented but do not themselves certify live production uplift.

## Acceptance criteria

- Retain the frozen MR-18 statistical policy: complete versioned manifests, at least 30 independent pairs per gate, 10,000 paired bootstrap resamples, explicit seeds/models/budgets/flags/cost basis, observed risk/coverage reporting, and hard refusal of incomplete or underpowered promotions.
- Preserve all optional default-off flags until the corresponding gate passes, with documented rollback to observe/off mode.
- Conversational production qualification is tracked alongside this under [conversational memory](conversational-memory-and-human-interaction.md).

## Archived source records

- [memory-reliability-01-closeout.md](../done/memory-reliability-01-closeout.md)
- [memory-reliability-01-serving-inventory.md](../done/memory-reliability-01-serving-inventory.md)
- [memory-reliability-01-unified-eligibility-and-validity.md](../done/memory-reliability-01-unified-eligibility-and-validity.md)
- [memory-reliability-02-authority-preserving-mutations.md](../done/memory-reliability-02-authority-preserving-mutations.md)
- [memory-reliability-02-closeout.md](../done/memory-reliability-02-closeout.md)
- [memory-reliability-03-closeout.md](../done/memory-reliability-03-closeout.md)
- [memory-reliability-03-final-payload-context-budgets.md](../done/memory-reliability-03-final-payload-context-budgets.md)
- [memory-reliability-04-closeout.md](../done/memory-reliability-04-closeout.md)
- [memory-reliability-04-evidence-lineage-and-independent-support.md](../done/memory-reliability-04-evidence-lineage-and-independent-support.md)
- [memory-reliability-04-producer-inventory.md](../done/memory-reliability-04-producer-inventory.md)
- [memory-reliability-05-context-sufficiency-and-bounded-recovery.md](../done/memory-reliability-05-context-sufficiency-and-bounded-recovery.md)
- [memory-reliability-06-ranking-traces-and-context-receipts.md](../done/memory-reliability-06-ranking-traces-and-context-receipts.md)
- [memory-reliability-07-task-exploration-contracts.md](../done/memory-reliability-07-task-exploration-contracts.md)
- [memory-reliability-08-retrieval-health-telemetry.md](../done/memory-reliability-08-retrieval-health-telemetry.md)
- [memory-reliability-09-fair-hybrid-ranking-and-exposure.md](../done/memory-reliability-09-fair-hybrid-ranking-and-exposure.md)
- [memory-reliability-10-deterministic-utility-horizons.md](../done/memory-reliability-10-deterministic-utility-horizons.md)
- [memory-reliability-11-embedding-generations-and-index-freshness.md](../done/memory-reliability-11-embedding-generations-and-index-freshness.md)
- [memory-reliability-12-served-memory-views-and-claim-cards.md](../done/memory-reliability-12-served-memory-views-and-claim-cards.md)
- [memory-reliability-13-disposable-task-projections.md](../done/memory-reliability-13-disposable-task-projections.md)
- [memory-reliability-14-proposal-only-memory-hygiene.md](../done/memory-reliability-14-proposal-only-memory-hygiene.md)
- [memory-reliability-15-procedure-outcomes-and-task-cost.md](../done/memory-reliability-15-procedure-outcomes-and-task-cost.md)
- [memory-reliability-16-evidence-bound-actions-and-composition.md](../done/memory-reliability-16-evidence-bound-actions-and-composition.md)
- [memory-reliability-17-clean-retry-context.md](../done/memory-reliability-17-clean-retry-context.md)
- [memory-reliability-18-evaluation-parity-and-release-gates.md](../done/memory-reliability-18-evaluation-parity-and-release-gates.md)
- [memory-reliability-g0-closeout.md](../done/memory-reliability-g0-closeout.md)
- [memory-reliability-migration-history.md](../done/memory-reliability-migration-history.md)
- [memory-reliability-requirements-coverage.md](../done/memory-reliability-requirements-coverage.md)
- [memory-reliability-retrieval-compatibility.md](../done/memory-reliability-retrieval-compatibility.md)
