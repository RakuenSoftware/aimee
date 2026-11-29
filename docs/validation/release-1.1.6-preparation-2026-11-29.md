# 1.1.6 release preparation

The next patch in the declared 1.1 series is **v1.1.6**, following released v1.1.5
(published 2026-11-28). `scripts/next-release-version.sh` resolves it from the tags
(`version=1.1.6 series=1.1 latest=v1.1.5`); no patch version is hard-coded in application
sources.

## Promotion candidate

`release/v1.1.6` starts from testing commit `ee29672af` (merge of PR #3119) and incorporates
main, which brings no content change. The application changes are:

- PR #3116: consume `ouroboros-connection` and `ouroboros-codec` from `ouroboros-ring`.
- PR #3117: consume `ouroboros-audit` WORM store and cancellable pool call from `ouroboros-ring`.
- PR #3118: consume `ouroboros-codec` text helpers from `ouroboros-ring`.
- PR #3119: local per-repository working-tree code index in the thin CLI (DB-free, cached under
  `~/.cache/aimee/code-index/`), default-branch-only remote code-index gate, GIN-first hybrid code
  query, chunked `knownEmbeddings` lookups below the 1 MiB Postgres wire cap, bounded 90 s
  `workspace-runner-io` response timeout with inflight cleanup, and HTTP 404 on unknown
  `/v1/config/get` keys.

PR #3119 passed all CI gates on `e0caee5ec` and merged to `testing` at `ee29672af`.

Promotion refreshes `dependencies/aimee-application-sources.lock.json` (core and bundled module
digests traced to PRs #3116 through #3119) and refreezes `tests/baselines/refactor/index.json` for
the two new thin-client headers (`src/headers/cli_local_index.h`,
`src/headers/code_extractors.h`). Compose files, external module pins, and the synthesis and
embedder image locks are unchanged from v1.1.5.

[Release notes](../releases/v1.1.6/RELEASE_NOTES.md) describe the user-visible changes.

## Validation and remaining gates

`scripts/check_application_source_lock.py check`, `scripts/refactor_baselines.py check`, and
`scripts/check-docs.py` pass on the prepared tree. The promotion PR runs its own CI and the
reusable release builds before the protected `main-merge-approval` gate; the `release` environment
separately approves publication.
