# Restore dataset-driven direct retrieval benchmarks in Go

- **State:** pending
- **Date:** 2026-08-16
- **Updated for current system:** 2026-12-11
- **Corrective history:** PR #2662 misrejected this objective because the archived plan named a retired C binary and the broken C/SQL scratch store; PR #2715 restored it under Go ownership.
- **Prior dependency (now resolved):** [`eval-temp-store-schema-relocation.md`](../rejected/eval-temp-store-schema-relocation.md) is satisfied in the current tree by `server-go/modules/postgres/evaluation.go` (`postgres.OpenEvaluationStore`, `AIMEE_KB_STORE_EVAL_URL`) and the complete deletion of all 11 legacy C scratch-store callers.

## Delivered foundation

Most of the Go direct-track substrate is now implemented and tested:

- **Isolated disposable PostgreSQL store:** `server-go/modules/postgres/evaluation.go` (`postgres.OpenEvaluationStore`) provisions a fresh UTF-8 database (`aimee_memory_eval_<nonce>`) on an explicit disposable admin DSN (`AIMEE_KB_STORE_EVAL_URL`), applies the unmodified KB schema into `public`, exposes `db.Store`, and cleans up on `Close()`.
- **Go dataset runner (`aimee-memory-eval`):** `server-go/modules/memory/cmd/aimee-memory-eval/` (`main.go`, `dataset.go`, `corpus.go`, `misses.go`, `qa.go` and tests) parses and validates LoCoMo and LongMemEval datasets (`locomo`, `longmemeval`, `locomo-session-support`, `locomo-misses`, `longmemeval-misses`, `locomo-qa`, `longmemeval-qa`), runs each conversation/haystack in an isolated Go memory owner, and builds via `make -C src` into `aimee-memory-eval`.
- **Legacy C retirement complete:** All nine legacy C dataset functions (`mem_eval_run_locomo*`, `mem_eval_run_longmemeval*`), `src/modules/benchmarks/agent_eval_benchmarks.c`, and `mem_eval_open_temp_db` have been removed.
- **Go scoring & latency primitives:** `server-go/modules/benchmarks/benchmarks.go` owns deterministic MRR/NDCG@K/recall@K (`BIRQ`/`BIRS`) and nearest-rank latency percentiles (`BLRQ`/`BLRS`).

## Remaining gap

Despite `aimee-memory-eval` existing, the repository's direct-track benchmark entry points are still broken and unintegrated:

1. `benchmarks/suite/run-direct.sh` still dispatches `--target aimee --bench locomo|longmemeval_*` to nonexistent `benchmarks/locomo/bench_aimee_direct.py` and `benchmarks/longmemeval/bench_aimee_direct.py` scripts.
2. `benchmarks/embedder-sweep.sh` still invokes those same nonexistent Python scripts and sets an unused `AIMEE_EMBEDDING_COMMAND` environment variable instead of passing `--embedding-command` to `aimee-memory-eval`.
3. `aimee-memory-eval` output needs verified compatibility with `benchmarks/common/result_schema.py` and `benchmarks/verify_scores.py --require-complete` (including the mandatory `coverage` block documenting caps vs `complete` runs, per [`docs/BENCHMARKS.md`](../../BENCHMARKS.md)), plus explicit baseline-safety enforcement so incomplete, cancelled, or failed-cleanup runs can never update a baseline or satisfy a drift gate.

## Ownership and Module Doctrine alignment

- **`server-go/modules/postgres`:** owns disposable evaluation database provisioning and cleanup (`OpenEvaluationStore`).
- **`server-go/modules/memory` (`aimee-memory-eval`):** owns memory ingest, retrieval, and isolated corpus/dataset evaluation over `db.Store`.
- **`server-go/modules/benchmarks` & `benchmarks/`:** own scoring/latency contracts, result schema compatibility (`benchmarks/common/result_schema.py`), coverage verification (`benchmarks/verify_scores.py`), baseline eligibility, and thin shell launchers (`run-direct.sh`, `embedder-sweep.sh`).
- Shell scripts remain thin launchers; they do not own parsing, database lifecycle, scoring, or baseline logic.

## Delivery plan

1. **Result schema & coverage parity:** Emit schema-validated per-case JSONL and an atomic summary from `aimee-memory-eval` (or a thin Go adapter in `server-go/modules/benchmarks`) that passes `benchmarks/common/result_schema.py` and `benchmarks/verify_scores.py --require-complete`, carrying dataset SHA-256, code revision, configuration digest, `coverage` block (`complete` vs capped), latency percentiles, and cleanup outcome while excluding secrets and private corpus text.
2. **Baseline-safety gate:** Ensure cancelled, incomplete, capped, or failed-cleanup runs cannot update a baseline or return a passing exit code for drift gates.
3. **Wire shell launchers:** Update `benchmarks/suite/run-direct.sh` and `benchmarks/embedder-sweep.sh` to invoke `aimee-memory-eval` directly (passing `-embedding-command`, `-embedding-dim`, `-suite`, `-dataset`, `-max-cases`) and remove references to the deleted `bench_aimee_direct.py` scripts.
4. **Integration verification:** Prove end-to-end deterministic non-LLM LoCoMo and LongMemEval runs through `run-direct.sh` against a disposable `AIMEE_KB_STORE_EVAL_URL` PostgreSQL instance with zero agent/judge LLM calls.

## Acceptance criteria

- `benchmarks/suite/run-direct.sh --target aimee --bench locomo,longmemeval_s` and `benchmarks/embedder-sweep.sh` execute via `aimee-memory-eval` with zero references to deleted `bench_aimee_direct.py` scripts.
- Emitted summaries pass `benchmarks/common/result_schema.py` validation and `python3 benchmarks/verify_scores.py --require-complete` for uncapped runs, and fail `--require-complete` when `--max-cases` caps the run.
- Unit/integration tests in `server-go/modules/memory/cmd/aimee-memory-eval` and `server-go/modules/benchmarks` verify deterministic ordering, sample isolation, cancellation/cleanup visibility, private-field redaction, and mechanical refusal of baseline updates on incomplete or unclean runs.
- Direct-track runs make zero answer-generation or judge-model calls.

## Non-goals

- Reintroducing any C eval binary or native scratch-store SQL path.
- Running answer generation or LLM judges on the direct track (those stay on `bench_aimee_llm.py` and `aimee-memory-eval -suite *-qa`).
- Scheduling nightly CI runs (owned by [`standing-benchmark-cadence.md`](standing-benchmark-cadence.md)).
