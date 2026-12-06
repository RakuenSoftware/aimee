# 1.2.0 release preparation

1.2.0 opens the `1.2` series after released v1.1.9. `AIMEE_VERSION_SERIES` moves from `1.1` to
`1.2`; with no `v1.2.*` tag, `scripts/next-release-version.sh` resolves the version as 1.2.0. The
series is bumped because the code index moves into memory and 1.1 installations are replaced by a
clean install rather than migrated.

## Promotion candidate

The candidate is `testing` after PR #3137 (`955988b90`). It is the only application change since
v1.1.9:

- PR #3137: keep the Server's code index in aims-db memory (default branches only, retained history,
  per-project listing), give the thin client a local tree-sitter index of its own checkout, and add
  the `aimee-vectors` Qdrant service to both stacks.

`src/headers/aimee_version.h` is a public header fingerprinted by the vendored memory bundle, so
promotion rebuilds `vendor/aims-memory` from aims-db `main` (`5d1724b`, PR #15) against the bumped
tree. The aims-db commit is unchanged from PR #3137. Promotion also refreshes
`tests/baselines/refactor` for the changed header, and the application source lock where the
bundled module sources changed. Synthesis and embedder image locks are unchanged from v1.1.9.

[Release notes](../releases/v1.2.0/RELEASE_NOTES.md) describe the user-visible changes.

## Validation and remaining gates

`scripts/check_memory_bundle.py`, `scripts/check_application_source_lock.py check`,
`scripts/refactor_baselines.py check` and `scripts/check-docs.py` pass on the prepared tree.
PR #3137 passed all 58 CI checks on `8bb92c8a6`. On a memory bundle built from aims-db `5d1724b`,
the deployment matrix's T3 and T2 runs passed every gate, including the standalone index gate under
a Server user's grant; T2-luks passed in CI. The promotion PR runs its own CI and the reusable
release builds before the protected `main-merge-approval` gate; the `release` environment
separately approves publication.
