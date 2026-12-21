# Proposal: Current-stack ROI experiment suite

- **State:** pending
- **Date:** 2026-08-26
- **Updated for current system:** 2026-12-11
- **Owner:** benchmark and product-evidence maintainers
- **Historical comparison pin:** `4b46f973a5a6c2b21c95ce4db9b4465fdfc92b47`
- **Related:**
  [`agentic-supervised-swebench.md`](agentic-supervised-swebench.md),
  [`standing-benchmark-cadence.md`](standing-benchmark-cadence.md),
  [`capability-thresholded-delegate-routing.md`](../done/capability-thresholded-delegate-routing.md),
  [`economizer` module](../../modules/economizer.md),
  [`benchmarks` module](../../modules/benchmarks.md), and
  [`provider-neutral-economizer-safety-spec.md`](../done/provider-neutral-economizer-safety-spec.md)

## Decision

Build and execute a staged, preregistered experiment suite whose headline metric is **total settled provider cost per resolved task**. The denominator comes from an independent task grader. The numerator includes every model call made for that task: primary, manager, worker, selection, retry, recovery, recall, and any model-backed judge.

The suite answers five distinct ROI questions rather than compressing them into one percentage:

1. **E1 (historical continuity):** How much did the current Go-module + PostgreSQL stack improve over the July comparison pin (`4b46f973a5a6c2b21c95ce4db9b4465fdfc92b47`)?
2. **E2 (economizer lever ablation):** What does each lossless Go `economizer` lever save on multi-turn work that actually triggers it, net of cache effects and spill recovery?
3. **E3 (economizer × delegation factorial):** What do economization and capability-thresholded delegation save separately and together (`SO`, `SE`, `DO`, `DE`) when all worker costs and correctness are counted?
4. **E4 / E5 (organizational memory & known-mistake recurrence):** How quickly does durable reviewed knowledge amortize across recurring work and a model change, and does a reviewed outcome prevent known mistakes cheaply without false blocks?
5. **E6 (fixed operating cost & payback):** What fixed infrastructure and operator cost must those marginal savings pay back?

No result may use frontier-token displacement, `usage_kind=avoided`, or reducer estimates as a substitute for total realized cost per correct outcome; those remain separate diagnostic panels.

## Current status

Exploratory pilots and calibrations are already recorded under `benchmarks/results/roi/` (including `current-stack-qwen38-tail-pilot.json`, `current-stack-codex-sol-low-coordinate-*.json`, `cross-model-shared-learning-pilot.json`, and `large-repo-qwen38-db1-fixture-r2.checkpoint.json`).

**What remains pending:**

- The consolidated `benchmarks/roi/` runner, versioned schema validator, pricing pin, budget preflight, and provider-usage reconciler (S0–S1) are not yet packaged as a unified suite.
- Confirmatory preregistered E1–E6 runs over the live Go `economizer`, `delegates`, `memory`, `postgres`, and `egress` boundaries have not yet been executed or evaluated against the publication gates.

## Claim and accounting contract

### Primary estimand

```text
total_realized_cost(c)    = sum(settled marginal cost of every provider call attributed to c)
cost_per_resolved_task(c) = total_realized_cost(c) / officially resolved tasks(c)
ROI cost ratio            = cost_per_resolved_task(treatment) / cost_per_resolved_task(control)
```

A condition with zero resolved tasks has infinite cost per resolved task and may not be dropped as missing.

### Required token and cost buckets

Every provider call records separately (never merging differently priced categories): uncached input tokens, cache-read input tokens, cache-write input tokens (with TTL class when exposed), output tokens (with reasoning output identified without double counting), resolved billable model/provider/endpoint/service tier/pricing generation, actual settled marginal cost, full lineage (`run_id`, task, condition, repeat, session, delegation, parent-call, attempt IDs — never global `MAX(id)` windows), and settlement state. Unknown pricing blocks a dollar claim rather than defaulting to zero.

### Large-repository capacity & test-quality estimands

Exploratory large-repository runs additionally report `completion crossover`, `context-capacity crossover` (natural history only; padding forbidden), and `regression-sensitive authored test` (passes with fix, fails on buggy parent).

## Experimental controls and Prerequisite G0

All provider-backed experiments freeze commit, image digests, corpus hash, prompts, tool schemas, model snapshots, budgets, pricing generation, and grader version in a signed run manifest; isolate worktrees, reducer state, cache keys, and memory namespaces per cell; randomize `AB`/`BA` order with a committed seed; grade blinded; and cluster bootstrap inference by task (at least `K ≥ 3` confirmatory repeats).

Before any paid run starts, **G0 (accounting and activation proof)** must pass:

1. **Attribution:** synthetic calls through every planned path reconcile 1:1 to settled PostgreSQL usage records by `run_id` and lineage.
2. **Economizer activation:** resolved mode and levers are recorded; module availability is checked at cell start/end; planted trigger proves activation; `off` mode forwards byte-identical provider-bound input.
3. **Budget preflight:** expected spend and hard maximum are computed from pinned rates, persisted, and enforced by `--budget-limit`.

## Experiments E1–E6 (summary)

- **E1 (Historical continuity):** Exact SWE-bench Lite-50 on `legacy` (`4b46f973a5a6c2b21c95ce4db9b4465fdfc92b47`) vs current `origin/testing`, economizer off, solo vs delegated `N=1` (`N=3` sensitivity separate).
- **E2 (Economizer lever ablation):** ≥ 24 stratified multi-turn tasks across cumulative lossless conditions (`O`, `J`, `JT`, `JF`, `JTF`) plus single-shot negative controls, reporting cache reads/writes, fold reuse, spill/recovery tokens, and regressions.
- **E3 (2 × 2 factorial):** `SO`, `SE`, `DO`, `DE` (`N=1` headline) on held-out officially graded agentic SWE-bench tasks reusing [`agentic-supervised-swebench.md`](agentic-supervised-swebench.md) isolation/grading; headline is `DE` vs `SO` on total settled cost per resolved task.
- **E4 (Organizational-memory amortization):** Held-out 4-episode task families (discover → apply → correct/expire → handoff to different model/tool) across ≥ 3 domains, comparing `cold` vs `learning` with lossless economizer enabled in both.
- **E5 (Known-mistake recurrence):** Paired sequences with near-neighbor negative controls comparing `reset` vs `reviewed` procedures/guardrails on cost per safe successful task, recurrence, and false-positive rate.
- **E6 (Fixed operating cost & payback):** Replay mixed workload under `SO` and `DE`, recording CPU, RAM, disk, network, and operator minutes separately from valuation assumptions to publish break-even tasks/month sensitivity tables.

## Statistical and publication gates

For a public **lower cost per correct task** claim on the held-out confirmatory set, all must hold:

1. Task-cluster bootstrap 95% CI upper bound for `ROI cost ratio < 1.0`.
2. Point estimate meets preregistered material saving (proposed: ≥ 10%).
3. Lower 95% CI bound for paired task-success difference clears non-inferiority margin (proposed: ≥ −5 pp), with every regression listed.
4. Complete denominators (no dropped task, worker, retry, recovery, indeterminate settlement, or zero-resolve cell) and `benchmarks/verify_scores.py --require-complete` coverage compliance.
5. p95 wall time, operator time, cache behavior, and infrastructure overhead published alongside cost even when they regress.

## Result artifacts & implementation slices

Each run writes an append-only directory under `benchmarks/results/roi/<date>-<run-id>/` (`manifest.json`, `calls.jsonl`, `tasks.jsonl`, `economizer.jsonl`, `infrastructure.jsonl`, `invalidations.jsonl`, `summary.json`, `report.md`).

- **S0–S1:** Create `benchmarks/roi/` schema, validator, pricing pin, budget preflight, reconciler, and G0 synthetic activation/parity matrix (reusing `benchmarks/compaction-quality/cache-ab.sh` where applicable).
- **S2:** Adapt `benchmarks/coding/swebench_suite.py` and `supervised_report.py` to emit all-model settled ROI artifacts while keeping historical panels intact.
- **S3–S6:** Implement resumable E1–E6 runners, task-cluster bootstrap CIs, non-inferiority checks, and fail-closed publication gate.
- **S7:** Run zero-provider G0, separately budgeted calibration/pilot, commit confirmatory manifest, execute, and publish all outcomes (valid, invalid, null, adverse).

## Ownership and Module Doctrine alignment

- Owned by `benchmarks` (`benchmarks/roi/`, `benchmarks/results/roi/`, `server-go/modules/benchmarks`).
- Exercises production Go `economizer`, `delegates`, `memory`, `postgres`, and `egress` paths without mutating production defaults or bypassing governed boundaries.

## Acceptance criteria

- G0 proves complete `run_id` attribution and 1:1 provider-usage reconciliation across all planned call paths.
- Runner fails closed on unknown prices for dollar claims, missing usage, silent economizer activation, over-budget calls, unpinned inputs, and zero-denominator summaries.
- E1–E6 are independently selectable and resumable without rerunning valid completed cells.
- Unit tests cover formulas, attribution, duplicate/late settlement, budget refusal, randomization determinism, isolation, grader retry, zero-resolve handling, confidence gates, and adverse-result rendering.
- A fake-provider end-to-end run generates and validates every artifact offline with zero network calls.
- `python3 scripts/check-proposal-links.py` and the `benchmarks/` unit tests pass.

## Non-goals

- Counting counterfactual avoided-token estimates as realized savings.
- Treating local worker compute as zero fixed cost (accounted in E6).
- Authorizing lossy economization or changing production defaults.
- Merging this suite into nightly CI before budget and retention policies are approved.
