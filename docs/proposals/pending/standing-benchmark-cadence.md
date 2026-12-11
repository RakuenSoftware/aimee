# Proposal: Standing LoCoMo / LongMemEval benchmark cadence

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Dependency:** Direct-track execution depends on [`dataset-benchmark-direct-track.md`](dataset-benchmark-direct-track.md) wiring `benchmarks/suite/run-direct.sh` onto `aimee-memory-eval`.

## Thesis

Acceptance criteria and documentation cite retrieval and memory parity in quantitative terms ("within ±0.005 of baseline", "P@5 ≥ 0.45", "no regression vs. mem0"), yet **no scheduled workflow runs the full benchmark suites**. `.github/workflows/bench-smoke.yml` runs only on `pull_request` with unit tests, `benchmarks/check_provisioning.py`, and mini fixtures (`locomo-mini.json`, `longmemeval-mini.json`). Full-dataset numbers are still produced ad hoc and drift silently.

As [`docs/BENCHMARKS.md`](../../BENCHMARKS.md) notes, subsampled runs can even flip the sign of a decision (as happened when reranking measured +0.020 on 600 questions and −0.0048 on all 10,000). A standing full-coverage cadence with enforced `--require-complete` verification and drift gating is required to make parity claims verifiable.

## Goal

Run the full LoCoMo, LongMemEval, memory, and code-vector suites against `testing` on a fixed schedule (off the PR critical path), persist provenance-bearing scored artifacts with a retention policy, enforce `benchmarks/verify_scores.py --require-complete`, and fail loudly when any cited metric drifts beyond its declared band against a committed baseline.

## What already exists

- **Go isolated evaluator:** `aimee-memory-eval` (`server-go/modules/memory/cmd/aimee-memory-eval/`) runs isolated LoCoMo/LongMemEval evaluation over `postgres.OpenEvaluationStore` (`AIMEE_KB_STORE_EVAL_URL`), and `server-go/modules/benchmarks` owns deterministic scoring (`BIRQ`/`BIRS`) and latency (`BLRQ`/`BLRS`).
- **Pending direct-track launcher cutover:** `benchmarks/suite/run-direct.sh` and `benchmarks/embedder-sweep.sh` still point to deleted `bench_aimee_direct.py` scripts; [`dataset-benchmark-direct-track.md`](dataset-benchmark-direct-track.md) owns wiring them to `aimee-memory-eval`.
- **Coverage verification:** `benchmarks/verify_scores.py --require-complete` already enforces that promoted result files carry a `coverage` block proving an uncapped run.
- **LLM & comparison tracks:** `benchmarks/locomo/bench_aimee_llm.py`, `benchmarks/longmemeval/bench_aimee_llm.py`, and comparison baselines (`bench_bm25_llm.py`, `bench_mem0_llm.py`, `bench_rag_chromadb_llm.py`), plus `benchmarks/memory/` and `benchmarks/code-vector-graph/`, exist in the tree.
- **CI workflows:** `.github/workflows/bench-smoke.yml` (PR mini smoke) and `.github/workflows/benchmark.yml` exist; neither runs a scheduled full-dataset cadence, and neither `benchmarks/BASELINE.json` nor `benchmarks/check_drift.py` exists yet.

## Plan

### 1. Scheduled full-suite workflow (`.github/workflows/bench-nightly.yml`)

After [`dataset-benchmark-direct-track.md`](dataset-benchmark-direct-track.md) delivers working `run-direct.sh` dispatch over `aimee-memory-eval`, add `.github/workflows/bench-nightly.yml` (`on: schedule` + `workflow_dispatch`):

- **Nightly:** deterministic non-LLM suites (full LoCoMo/LongMemEval direct track via `aimee-memory-eval`, `benchmarks/memory/`, `benchmarks/code-vector-graph/`).
- **Weekly:** LLM-graded suites (`bench_aimee_llm.py` and comparison tracks) on a secret-gated / self-hosted runner with explicit spend caps.
- Keep full runs strictly off the `pull_request` path so PR checks stay fast.
- Require `python3 benchmarks/verify_scores.py --require-complete` on every artifact before it can enter drift comparison or baseline candidacy.

### 2. Versioned baseline and artifact retention

- Commit a single structured `benchmarks/BASELINE.json` keyed by suite, metric, corpus digest, model/embedder identity, and acceptable parity band.
- Persist dated raw run artifacts for 90 days (retaining the committed baseline indefinitely) with full [`docs/BENCHMARKS.md`](../../BENCHMARKS.md) provenance (commit, hardware, corpus hash, model digests, coverage block, latency percentiles).
- Require an explicit operator action to promote a new baseline — never auto-overwrite `BASELINE.json` from a scheduled run, and mechanically reject incomplete, capped, or failed-cleanup runs.

### 3. Drift gate (`benchmarks/check_drift.py` and `bench-drift-check`)

- Add `benchmarks/check_drift.py` to compare a `--require-complete`-verified run against `benchmarks/BASELINE.json` and exit non-zero when any cited metric moves outside its declared band (or when provenance/corpus/model identity is incompatible).
- Wire it into `.github/workflows/bench-nightly.yml` and expose a `make -C src bench-drift-check` target for local verification.

### 4. Reconcile parity citations

Sweep repository acceptance criteria and docs that cite numeric parity bands and either bind them to `benchmarks/BASELINE.json` + `check_drift.py` or remove unmeasured citations.

## Ownership and Module Doctrine alignment

- Owned by the `benchmarks` domain (`server-go/modules/benchmarks`, `benchmarks/`, `.github/workflows/`).
- No benchmark script or workflow may mutate production memory, routing, or provider configuration; all memory runs use isolated disposable PostgreSQL databases (`AIMEE_KB_STORE_EVAL_URL`).

## Acceptance criteria

- `benchmarks/check_drift.py` exists with unit tests covering pass, regression fail, incompatible corpus/model refusal, and `--require-complete` enforcement (rejecting capped or coverage-free results).
- `benchmarks/BASELINE.json` is committed with explicit provenance and parity bands, and `make -C src bench-drift-check` runs locally against fixture/real results.
- `.github/workflows/bench-nightly.yml` is committed (off PR triggers), runs the full direct-track suite via `run-direct.sh` / `aimee-memory-eval` once [`dataset-benchmark-direct-track.md`](dataset-benchmark-direct-track.md) lands, enforces `verify_scores.py --require-complete`, uploads retained artifacts, and gates on `check_drift.py`.
- No scheduled run can silently overwrite `benchmarks/BASELINE.json` or count an incomplete/broken direct-track dispatch as a pass.

## Non-goals

- Adding new benchmark datasets or changing retrieval/ranking algorithms.
- Running full datasets on every pull request.
