# 1.2.2 release preparation

1.2.2 is a patch in the `1.2` series after released v1.2.1. `AIMEE_VERSION_SERIES` stays `1.2`;
with `v1.2.1` as the highest `v1.2.*` tag, `scripts/next-release-version.sh` resolves the version
as 1.2.2.

## Promotion candidate

No application source changes since v1.2.1. The release vendors `vendor/aims-memory` built from
aims-db `main` after PR #17 (`d21042e`), which bounds the seal's gathering of staged files, its
retire step and project delete to one bucket per unit of work, each checked against the request's
deadline. It is built against aimee v1.2.1 (`dca75ebbb`) by step 1 of `reproduce_composition.sh`
and `build_vendor_bundle.py`; its 79 public file fingerprints match this tree. The application
source lock and `tests/baselines/refactor` are unchanged. aims-db PR #17 also gives `tests/hybrid.rs`'s indexed retrieval test a provider with
distinct semantic scores; that test failed about five runs in eight on aims-db `main` before it.

On the live 1.2.1 Server the seal of a 103 MB repository failed with
`deadline exceeded after 15000ms (budget 15000ms)`: every seal request read all 256 staging
buckets, with content, before its first time check.

[Release notes](../releases/v1.2.2/RELEASE_NOTES.md) describe the user-visible change.

## Validation and remaining gates

`scripts/check_memory_bundle.py`, `scripts/check_application_source_lock.py check`,
`scripts/refactor_baselines.py check`, `scripts/check-docs.py`, `scripts/check_memory_c_boundary.py`,
`scripts/check_memory_ownership.py` and `scripts/check_memory_retirement_boundary.py` pass on the
prepared tree. aims-db PR #17 passed CI before merging (8 of 8 checks), and on CT 9473 `cargo fmt`,
`cargo clippy -D warnings`, the code-index tests (`legacy_code`, 8 of 8) and 30 consecutive runs
of `tests/hybrid.rs`. The promotion PR runs its own CI and the reusable release builds before the
protected `main-merge-approval` gate; the `release` environment separately approves publication.
