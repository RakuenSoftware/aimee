# Proposal: a dedicated extraction model for the curator Tier-A

- **State:** rejected
- **Author:** JBailes
- **Date:** 2026-07-08
- **Rejected:** 2026-12-11

## Rejection rationale (2026-12-11)

Rejected because empirical measurement refuted the premise and the Tier-A/Tier-B curator split this proposal targeted has been intentionally removed from the codebase:

1. **Empirical measurement disproved small-model extraction.** As documented in [`docs/SYNTHESIS_MODELS.md`](../../SYNTHESIS_MODELS.md) and `bench/tier-a/MEASUREMENT_LOG.md`, sub-1B and small models failed on the 69-note extraction gold set (the best sub-1B model, `granite-4.0-h-1b`, scored 0.5147 F1 — **−0.3070 F1** below `gemma-4-E4B-it`, 95% CI `[−0.4461, −0.1633]`, and `Qwen3.5-0.8B`/`2B` ran to `MF_LLM_OUT_CAP` with 0% valid JSON for 0.8B).
2. **The Tier-A/Tier-B split was retired.** As documented in [`docs/modules/kb-synthesis.md`](../../modules/kb-synthesis.md) and implemented in `src/kb_curator_provider.c`, `tier_b.*` configuration, `AIMEE_KB_CURATOR_TIER_B_API_KEY`, and the separate `tier_a`/`tier_b` blocks in `/v1/health` have been removed. Every curator stage now resolves one synthesis endpoint (`provider.*` or `SYNTHESIS_ENDPOINT`), backed by either an external OpenAI-compatible endpoint or the baked mTLS sidecars (`aimee-llm-e2b` / `aimee-llm-e4b`).
3. **Thinking-mode behavior was also resolved by measurement.** `docs/SYNTHESIS_MODELS.md` measured that thinking mode helps E4B (+0.0840 F1, 95% CI `[+0.0094, +0.1712]`) and hurts the 26B reference model; `src/kb_curator_provider.c` now controls `disable_thinking` via `config_synthesis_thinking()`.

## Original summary

This proposal evaluated running a dedicated 1–4B non-reasoning instruct model (or a fine-tuned relation extractor) for KB curator Tier-A mechanical extraction while reserving a larger reasoning model for Tier-B synthesis and judgement, gated by a shadow → canary → default rollout.
