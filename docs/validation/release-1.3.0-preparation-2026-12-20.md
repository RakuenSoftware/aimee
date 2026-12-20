# 1.3.0 release preparation

1.3.0 opens the `1.3` series after released v1.2.2. `AIMEE_VERSION_SERIES` moves from `1.2` to
`1.3`; with no `v1.3.*` tag, `scripts/next-release-version.sh` resolves the version as 1.3.0.
The series is bumped for the embedded Linux deployment profile and CLI installer, incremental
SSE streaming across OpenAI and Anthropic upstreams, typed-fact memory extraction with project
isolation, and mid-turn steering for Gemini headless sessions. Existing 1.2.x deployments
upgrade in place.

## Promotion candidate

The candidate is `testing` after PR #3308 (`221de20e1`). Major application changes since v1.2.2
(`e8ad162e3`):

- Embedded Linux deployment profile and CLI installer (#3305, #3307): `aimee-runtime-web`
  embedded profile, `install-embedded.sh` (`install`, `hookup`, `status`, `uninstall`,
  `--smoothllm`), `aimee-embedded.service`, and `aimee remote set --token-stdin`.
- Incremental SSE streaming and API parity (#3226, #3272, #3273, #3274, #3275, #3278, #3281,
  #3289): live OpenAI Chat, OpenAI Responses, and Anthropic SSE streaming, inline subagent tool
  call filtering, `max_completion_tokens`, `developer` role, `GET /v1/models/{id}`, chat SSE
  keepalive, per-model `reasoning_effort`, and unreadable-media fallback retry.
- Gemini headless steering and async OpenCode plugin (#3263, #3268, #3269, #3270, #3308):
  async `Bun.spawn` in `aimee-worktrees.js`, mid-turn yield with 5-second in-flight tool drain,
  per-session `agy --resume` with single fresh-turn fallback, and pooled proxy runner channels.
- Typed-fact memory, chatlog synthesis, and recall isolation (aims-db `879e90c`, #3201, #3227,
  #3232, #3237, #3256, #3259, #3261, #3276, #3277, #3279, #3280, #3290, #3297, #3302, #3306):
  typed-fact projection, WAND top-K, compact v2 posting lists, whole-session chatlog synthesis,
  project-scoped recall filtering, graceful offline degradation with dashboard alert, plain
  restarts on synthesis model swaps, and narrower person-name Vault redaction.
- Storage, WORM audit, and runtime hardening (#3238 through #3251, #3291, #3292, #3293, #3295,
  #3298, #3300): online WORM rotation with sealed archive prefix, partial clones and idle
  workspace/mirror GC, Compose log rotation caps, `MALLOC_ARENA_MAX=2`, and `ouroboros-ring`
  `v0.16.1`.

`src/headers/aimee_version.h` is a public header fingerprinted by the vendored memory bundle, so
promotion rebuilds `vendor/aims-memory` from aims-db `main` (`879e90c`, unchanged from #3306)
against the bumped tree (`70824dd82`) by step 1 of `reproduce_composition.sh` and
`build_vendor_bundle.py`. Promotion also refreshes `dependencies/aimee-application-sources.lock.json`,
`tests/baselines/refactor/index.json`, and `scripts/test-tmpdir-baseline.json`. Synthesis
(`dependencies/synthesis-images.lock.json`, b10219) and embedder image locks are unchanged from
v1.2.2.

[Release notes](../releases/v1.3.0/RELEASE_NOTES.md) describe the user-visible changes.

## Validation and remaining gates

`scripts/check_memory_bundle.py`, `scripts/check_application_source_lock.py check`,
`scripts/refactor_baselines.py check`, `scripts/check_test_tmpdir.py`,
`scripts/check-release-policy.sh`, `scripts/check-docs.py`,
`scripts/check_memory_c_boundary.py`, `scripts/check_memory_ownership.py`, and
`scripts/check_memory_retirement_boundary.py` pass on the prepared tree. PR #3308 passed all 58
CI checks before merging to `testing`. The promotion PR (`#3197`) runs its own CI and the
reusable release builds (`thin-clients`, `llm-images`, `embedder-images`, `images`) before the
protected `main-merge-approval` gate; the `release` environment separately approves publication.
