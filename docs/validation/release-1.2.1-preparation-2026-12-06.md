# 1.2.1 release preparation

1.2.1 is a patch in the `1.2` series after released v1.2.0. `AIMEE_VERSION_SERIES` stays `1.2`;
with `v1.2.0` as the highest `v1.2.*` tag, `scripts/next-release-version.sh` resolves the version
as 1.2.1.

## Promotion candidate

The candidate is `testing` after PR #3143 (`72f90d3a1`). Application changes since v1.2.0:

- PR #3140: forward the signed-in account on the dashboard's configuration and settings saves, so
  the appliance administrator can save the memory backend, and answer a refused save with 403 and
  the Server's message; list the `git_pr` tool's `failures` action wherever PR actions are listed.
- PR #3141: bound every code-index request to memory (one 15-second deadline), repeat a seal or
  project delete that memory answers "pending", log each failure with its operation, route,
  phase, project, result and time against budget, wait for the memory module before the periodic
  scan, and stop logging every idle workspace-runner poll as a failure.
- PR #3142: page the PR attribution catalog by GitHub's `Link` cursor, in the Server's merge and
  the CI check, and examine rejected PRs while the walk reads on.

PR #3141 pairs with aims-db PR #16, which makes each memory request do a bounded slice of work and
resumes a seal or delete over as many requests as it needs. Promotion vendors `vendor/aims-memory`
built from that aims-db change (`0d6904d`) against aimee `aa1c5ac8b` (#3141's head; no
fingerprinted header changed after it), by step 1 of `reproduce_composition.sh` and
`build_vendor_bundle.py`; its 79 public file fingerprints match this tree. It refreshes the application source lock for
the bundled modules whose sources changed (`git`, `runtime-web`, `workspace` and `egress`) and
`tests/baselines/refactor`. Synthesis and embedder image locks are unchanged from v1.2.0.

[Release notes](../releases/v1.2.1/RELEASE_NOTES.md) describe the user-visible changes.

## Validation and remaining gates

`scripts/check_memory_bundle.py`, `scripts/check_application_source_lock.py check`,
`scripts/refactor_baselines.py check` and `scripts/check-docs.py` pass on the prepared tree.
PRs #3140, #3141, #3142 and #3143 each passed CI before merging. aims-db PR #16 passes
`cargo fmt`, `cargo clippy -D warnings` and its code-index tests (`legacy_code`, 8 of 8). The promotion PR runs its own CI and the reusable
release builds before the protected `main-merge-approval` gate; the `release` environment
separately approves publication.
