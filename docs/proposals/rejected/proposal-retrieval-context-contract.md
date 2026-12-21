# Proposal: Binding retrieval context-contract for agents + a survey of context-engine ideas

- **State:** rejected
- **Rejected:** 2026-12-11
- **Charter roles:** Recall / Rank-Fuse / Calibrate / Plan-Search / Enforce / Gate-Promote

## Rejection rationale (2026-12-11)

Rejected as **superseded and implemented** by the Memory Reliability program (specifically [MR-07: Task-bound exploration contracts with starvation recovery](../done/memory-reliability-07-task-exploration-contracts.md)) and the Go memory cutover:

1. **Part II (the scoped deliverable) is superseded by MR-07.** The binding retrieval context-contract, tighten-only operator ceiling, attention-guard + execution-policy unification, bounded expansion, and starvation recovery were redesigned and implemented as host-issued durable contracts in PostgreSQL (migration 38, `exploration_offer` in `server-go/modules/memory/ingress_assembly.go`, `src/server/ingress_preinject.c`, `src/cli_attention_guard.c`, `server-go/modules/execution-policy/execution_policy.go`, validated in `docs/validation/memory-mr07-session-2026-09-26.md`). Remaining paired workload qualification for MR-07 enforcement is already tracked in [memory-reliability-promotion-and-adapter-residuals.md](../pending/memory-reliability-promotion-and-adapter-residuals.md).
2. **Retired C/sidecar architecture.** Part II targeted deleted C memory code (`memory_context.c`: `retrieval_plan_for_intent`, `memory_retrieval_confidence`, `retrieval_contract_t`) and an unauthenticated local JSON sidecar (`$AIMEE_HOME/.cache/attention/<session>.contract.json`), both of which were superseded by the pure-Go `memory` owner (`server-go/modules/memory/`) and host-owned PostgreSQL contract state.
3. **Survey items are already shipped or tracked elsewhere.** Exact-span reads exist via `code_span_get` and batched `lsp context` (`live-semantic-context-and-local-fallback.md`); post-compaction context paging is tracked in `context-paging-s2-s5.md` (done) and `context-paging-not-compaction.md` (pending); learned ranking weights are tracked in `retrieval-ranking-feedback-and-promotion.md` (pending).

## Original summary (retained for historical reference)

This proposal surveyed open-source context-engine patterns against Aimee's existing surfaces (attention guard, KB semantic graph, per-intent budgets, economizer, delegation episodes, code auditor) and proposed Part II: surfacing a `retrieval_contract_t` (`RC_CONF_HIGH` / `RC_CONF_MEDIUM` / `RC_CONF_LOW`) from `memory_context.c` into the delegate preload block and enforcing a tighten-only `max_supplementary_scans` budget via a per-session `.contract.json` sidecar read by `cli_attention_guard.c`, with `K=2` no-edit decay as starvation defense.
