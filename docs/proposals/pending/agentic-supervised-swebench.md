# Proposal: Agentic supervised SWE-bench: a true, tool-using, Reddit-parity claim

- **State:** pending
- **Author:** JBailes
- **Date:** 2026-07-05
- **Updated for current system:** 2026-12-11
- **Related:** [`current-stack-roi-experiment-suite.md`](current-stack-roi-experiment-suite.md), [`autonomous-dev-execution-substrate.md`](../done/autonomous-dev-execution-substrate.md), [`full-autonomous-development.md`](../done/full-autonomous-development.md), [`benchmarks/coding/AGENTIC_SWEBENCH_WIRING_STATUS.md`](../../../benchmarks/coding/AGENTIC_SWEBENCH_WIRING_STATUS.md)

## Thesis

Single-shot supervised SWE-bench (PR #986) proved only the trivial half of the Reddit `rndhouse/mixmod` claim (supervisor token reduction on `--no-tools` diffs). The actual Reddit benchmark is a **multi-turn, tool-using agentic workflow** where a frontier supervisor drives a local worker that explores the repo, edits files, runs tests, and iterates — winning −75.5% supervisor tokens while losing **3.75× wall-clock** (85.7 min vs 22.8 min) because it drove one worker serially.

Aimee's structural advantage is running N concurrent workers through its Go `delegates` (`server-go/modules/delegates`) and `workflows` (`aimee-wfe` / `server-go/modules/workflows`) stack with per-worktree isolation. This benchmark tests whether multi-turn agentic supervision retains primary-token reduction **at no per-instance p95 wall-clock penalty (ratio ≤ 1.0)** under the **official SWE-bench Docker grader**, and enforces a fail-closed public-claim gate.

## Current status (implemented vs remaining)

As recorded in [`benchmarks/coding/AGENTIC_SWEBENCH_WIRING_STATUS.md`](../../../benchmarks/coding/AGENTIC_SWEBENCH_WIRING_STATUS.md), the S0–S6 benchmark harness code and fake-fleet unit tests are **already implemented** under `benchmarks/coding/`:

- `swebench_live_transport.py`, `swebench_live_attribution.py`, `swebench_transport_verify.py` (S0 — wired onto the sanctioned `aimee delegate` transport and exact `delegation_id` attribution; the earlier `/v1/runs` EMPTY-polarity model is superseded);
- `swebench_agentic_harness.py` (S1 — isolated worktree provisioning, `git diff <base_commit>` authoritative patch extraction with `TestHallucinationGapGuard` rejecting unapplied response-text diffs);
- `swebench_arm_runner.py` (S2 — Arm A agentic solo);
- `swebench_supervision.py` and `supervision_budget.py` (S3 — Arm C concurrent workers, tools-off supervisor digest loop, gated escalation, best-of-N selection);
- `supervised_report.py` and `supervised_report_panels.py` (S4 — per-instance median/p95 wall-clock, two denominators, honesty/Pareto/failure-mode/stability panels);
- `swebench_suite.py` and `swebench_claim_gate.py` (S5/S6 — run-plan, official grader parsing, fail-closed claim gate).

**What remains pending (deployment-tier execution & current-stack ledger verification):**

1. **PostgreSQL token-ledger reconciliation:** Update live ledger reading (`swebench_live_attribution.py`) from the retired DB1 SQLite file (`aimee.db`) to the current PostgreSQL token/usage settlement store owned by `server-go/aimee` via `server-go/modules/postgres` (or authenticated Server `/v1` usage/insights APIs), and re-verify all multi-turn attribution assertions (uncached vs cached split, worker returns excluded from primary input, thinking vs text split, exact `delegation_id` polarity, $0 worker realized rows).
2. **Co-located OS-resource isolation verification (B1):** Verify per-worker venv + port-allocation / container isolation on the live execution host so concurrent Arm C workers do not share ports, temp dirs, or caches and distort p95 wall-clock.
3. **Graded suite execution (Benchmarks 1–6):** Run Benchmark 1 (Reddit-10, K=10 repeats), Benchmark 2 (25–30 held-out SWE-bench Lite instances), and ablations (Benchmarks 3–6: parallelism sweep, best-of-N oracle vs actual, Go `economizer` reducer lever on/off, free-fleet vs local GPU worker), grading every emitted filesystem patch with the official SWE-bench Docker grader on a real-Docker host (never an LXC2Docker shim).
4. **Fail-closed S6 claim gate & independent review:** Evaluate all three S6 criteria on **both** Benchmark 1 and Benchmark 2, run the secrets-leak scanner over emitted patches, obtain independent non-author review, and publish the full report regardless of gate outcome.

## Measurement controls (preserved invariants)

1. **Both arms are multi-turn tool-using:** Arm A (primary solo) and Arm C (N concurrent workers + supervisor) execute the same bounded explore/edit/test/verify loop on identical SWE-bench Lite tasks.
2. **Hard supervisor tool allowlist:** In Arm C, the primary may only call `delegate`, `select_best_of_N`, supervisory meta-tools, and a logged, gated `escalate` (no direct `read_file`/`bash`/`grep` without escalation; >40% escalation primary tokens withholds the claim).
3. **Authoritative filesystem diffs only:** Only `git diff <base_commit>` from the worker worktree is graded; response-text diffs are tagged non-authoritative and excluded.
4. **Per-instance p95 wall-clock:** Pin `t0` identically at harness dispatch queue entry and `t1` at grader resolution; report both total and work-only per-instance median/p95 (discarding warmup separately). Gate on **p95** against Aimee's own Arm A time.
5. **Honesty & worker-dropout floors:** Report total-LLM tokens (primary + worker) alongside primary tokens, both denominators (`resolved/attempted` and `resolved/total`), and invalidate any benchmark run with >30% worker dropout.

## Ownership and Module Doctrine alignment

- **Benchmark harness & reporting:** owned by `benchmarks` (`benchmarks/coding/`, `benchmarks/tests/`).
- **Runtime execution & accounting:** consumes existing Go `delegates` (`server-go/modules/delegates`), `workflows` (`aimee-wfe`), `economizer` (`server-go/modules/economizer`), and PostgreSQL settlement storage (`server-go/aimee` via `server-go/modules/postgres`) without adding benchmark logic to production paths or opening databases directly from thin clients.

## Acceptance criteria

```yaml acceptance
- {id: 1, tier: mechanical, check: "python3 -m unittest benchmarks.tests.test_swebench_transport_verify"}
- {id: 2, tier: mechanical, check: "python3 -m unittest discover -s benchmarks/tests -p 'test_*swebench*.py'"}
- {id: 3, tier: integration, check: "swebench_live_attribution.py verifies exact delegation_id polarity, cached/uncached split, thinking/text split, and worker-return exclusion against the live PostgreSQL-backed token ledger"}
- {id: 4, tier: integration, check: "S1 per-worker agentic harness runs in isolated worktrees with OS-resource isolation (per-worker venv + port table or container) and emits authoritative git-diff patches"}
- {id: 5, tier: deployment, check: "Official SWE-bench Docker grader (real Docker host) returns resolved verdicts for Arm A and Arm C patches across Benchmark 1 (Reddit-10, K=10) and Benchmark 2 (held-out Lite)"}
- {id: 6, tier: deployment, check: "S6 fail-closed claim gate evaluated on BOTH Benchmark 1 and Benchmark 2 with independent reviewer sign-off: N=1 primary-token reduction BCa-95 CI lower bound > 0, per-instance p95 wall-clock A->C ratio upper bound <= 1.0, resolution floor resolved_C/total >= max(0.7*resolved_A/total, 0.25), escalation share <= 40%, worker dropout <= 30%, and secrets-leak scan clean"}
```

## Non-goals

- Building a new agent runtime or modifying production delegate routing defaults.
- Using single-shot PR #986 numbers as a Reddit head-to-head claim.
- Replacing [`current-stack-roi-experiment-suite.md`](current-stack-roi-experiment-suite.md)'s all-model total-cost-per-resolved-task headline (this proposal measures the specific Reddit primary-token × wall-clock claim while reporting total-LLM tokens in its honesty panel).
