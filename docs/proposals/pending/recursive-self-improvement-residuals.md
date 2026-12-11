# Recursive self-improvement: remaining semantic and trajectory extensions

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived implementation:** [recursive-self-improvement-closing-the-loops.md](../done/recursive-self-improvement-closing-the-loops.md). The bounded S0–S6 wiring is implemented; this proposal tracks only the unfinished semantic, counterfactual, and bandit extensions.

## Ownership and boundaries

Under the current Module Doctrine, learning signal routing, bandit policy fitting, and proposal lifecycle belong in `server-go/modules/learning/` (completing migration from residual C helpers under `src/modules/learning/` and `src/modules/kb/c/kb_store_learning.h`), canonical memory and semantic retrieval live in `server-go/modules/memory/` (`store=user` on Server, `store=kb` on KB), PostgreSQL persistence crosses the Go `postgres` bus service, and external model/embedding calls cross `egress`. Common ranking, propensity, and feedback mechanisms are owned by [the consolidated ranking proposal](retrieval-ranking-feedback-and-promotion.md).

## Remaining deliverables

1. **S2 arbitrary registered bandit decisions:** Support live provider-backed counterfactual trajectories beyond the implemented paired ablation attribution. Bind exact provenance, token/latency costs, and independent outcomes before fitting any bandit policy.
2. **S3 semantic matching of failure and antipattern memories:** Extend failure/antipattern matching beyond token overlap using a governed embedding route through Go `memory` + `egress`, backed by paired precision/coverage evaluation. Separate personal approach-failure storage (`store=user` on Server PostgreSQL) must not block shared KB antipattern matching (`store=kb`).
3. **S4 inferred graph-edge verification:** Integrate a real KB extractor or live LSP verification source (`live-semantic-context-and-local-fallback.md`) to verify inferred graph edges. Existing curiosity probes cover weak coverage and unverified assumptions, not contradiction or stale-fact verification.
4. **S5 per-sink weekly-cap fitting as KB bandit arms:** Model per-sink weekly caps (`reranker`, `supersede`, `rule`, `workflow`) as bounded bandit arms with time-split held-out evaluation gates, provenance linkage, and operator rollback. Authoring arbitrary new prompts remains explicitly out of scope.

## Acceptance criteria

- Each extension (S2–S5) wires a real production adapter over the event bus rather than a synthetic stub, preserving fail-closed behavior when `learning`, `memory`, or `egress` is unavailable.
- Fitted policies pass frozen, time-split held-out evaluation with independent trajectory/semantic evidence, explicit cost accounting, and verified rollback before any default-on promotion.
- Functional wiring alone is never accepted as qualification of a fitted policy.
