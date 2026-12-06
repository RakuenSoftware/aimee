# 1.2.1 release preparation

1.2.1 is a patch in the `1.2` series after released v1.2.0. `AIMEE_VERSION_SERIES` stays `1.2`;
with `v1.2.0` as the highest `v1.2.*` tag, `scripts/next-release-version.sh` resolves the version
as 1.2.1.

## Promotion candidate

The candidate is `testing` after PR #3140 (`7ccfa76b0`). It is the only application change since
v1.2.0:

- PR #3140: forward the signed-in account on the dashboard's configuration and settings saves, so
  the appliance administrator can save the memory backend, and answer a refused save with 403 and
  the Server's message; list the `git_pr` tool's `failures` action wherever PR actions are listed.

No public header that the vendored memory bundle fingerprints changed, so `vendor/aims-memory` is
unchanged from v1.2.0 (aims-db `5d1724b`). Promotion refreshes the application source lock for the
two bundled modules whose sources changed (`git` and `runtime-web`) and `tests/baselines/refactor`.
Synthesis and embedder image locks are unchanged from v1.2.0.

[Release notes](../releases/v1.2.1/RELEASE_NOTES.md) describe the user-visible changes.

## Validation and remaining gates

`scripts/check_memory_bundle.py`, `scripts/check_application_source_lock.py check`,
`scripts/refactor_baselines.py check` and `scripts/check-docs.py` pass on the prepared tree.
PR #3140 passed all 57 CI checks on `2753fe484`. The promotion PR runs its own CI and the reusable
release builds before the protected `main-merge-approval` gate; the `release` environment
separately approves publication.
