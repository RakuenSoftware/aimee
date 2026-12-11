# Retire the legacy eval temp store behind a Go-owned disposable-run contract

- **State:** rejected
- **Date:** 2026-08-15
- **Rejected:** 2026-12-11 (already satisfied and retired in the current codebase)
- **Related residual:** [`dataset-benchmark-direct-track.md`](../pending/dataset-benchmark-direct-track.md)

## Rejection rationale (2026-12-11)

Rejected from `pending/` because every core objective of this proposal has already been implemented and the legacy C scratch-store machinery has been completely deleted from the codebase:

1. **All legacy C scratch-store APIs and callers are gone.** `mem_eval_open_temp_db`, `mem_eval_close_temp_db`, `db2_eval_open_temp_store`, `db2_eval_close_temp_store`, `AIMEE_DB2_EVAL_URL`, and `src/modules/benchmarks/agent_eval_benchmarks.c` (with its 9 legacy C LoCoMo/LongMemEval functions) no longer exist anywhere in `src/` or `server-go/`. As recorded in [`docs/modules/benchmarks.md`](../../modules/benchmarks.md), native dataset runners, QA orchestration, and scratch-store hooks are retired, and `src/tests/test_memory_retrieval_eval.c` notes that its corpus evaluation moved to `server-go/modules/memory/cmd/aimee-memory-eval/corpus_test.go`.
2. **Go-owned isolated disposable PostgreSQL evaluation is shipped.** `server-go/modules/postgres/evaluation.go` (`postgres.OpenEvaluationStore`, tested in `evaluation_test.go`) requires an explicit disposable PostgreSQL admin DSN in `AIMEE_KB_STORE_EVAL_URL`, never falls back to live storage, creates a fresh UTF-8 database (`aimee_memory_eval_<nonce>`) with `REVOKE CONNECT ON DATABASE ... FROM PUBLIC`, applies the intact packaged KB schema into `public` without stripping `public.` qualifiers or weakening RLS, exposes the driver-neutral `db.Store` contract, and drops the isolated database on `Close()`.
3. **Go memory evaluation consumes the isolated store.** `server-go/modules/memory/cmd/aimee-memory-eval/` (`main.go`, `corpus.go`, `dataset.go`, `qa.go`, `misses.go` and tests) runs the shared Go KB memory owner against `postgres.OpenEvaluationStore`.

Remaining shell-launcher wiring (`benchmarks/suite/run-direct.sh`, `benchmarks/embedder-sweep.sh`) and result-schema compatibility for the direct LoCoMo/LongMemEval track remain tracked in [`dataset-benchmark-direct-track.md`](../pending/dataset-benchmark-direct-track.md).

## Original summary

This proposal called for retiring the broken C/libpq private-schema eval temp store (`mem_eval_open_temp_db` / `db2_eval_open_temp_store`), removing all 11 legacy C callers, and replacing them with a Go-owned disposable-database lifecycle that applies the production schema unmodified into `public` inside an isolated database and exercises memory only through its service boundary.
