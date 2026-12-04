# 1.1.8 release preparation

The next patch in the declared 1.1 series is **v1.1.8**, following released v1.1.7
(published 2026-11-30). `scripts/next-release-version.sh` resolves it from the tags
(`version=1.1.8 series=1.1 latest=v1.1.7`); no patch version is hard-coded in application
sources.

## Promotion candidate

The candidate is `testing` after PRs #3129 and #3130 (`72ee7a87e`). The application changes since v1.1.7 are:

- PR #3128: keep Markdown backticks when `configure-hooks.sh` writes the Antigravity rules file.
- PR #3129: remove superseded workspace snapshots and abandoned worktrees, sample the busiest
  internal audit events, and name a full disk in hook blocks.
- PR #3130: give every delegate run the identity and session its file access needs, keep panel
  summaries tool-free, and stop a search repeated with only a new result limit.

Promotion refreshes `dependencies/aimee-application-sources.lock.json` for the bundled module
sources changed in PRs #3129 and #3130, and `tests/baselines/refactor` for the changed public headers. Compose
files, external module pins, and the synthesis and embedder image locks are unchanged from v1.1.7.

[Release notes](../releases/v1.1.8/RELEASE_NOTES.md) describe the user-visible changes.

## Validation and remaining gates

`scripts/check_application_source_lock.py check`, `scripts/refactor_baselines.py check`, and
`scripts/check-docs.py` pass on the prepared tree. The delegate changes have unit tests, including
one that drives the real coord dispatcher. They have not been run end to end on a deployed server.
The promotion PR runs its own CI and the reusable release builds before the protected
`main-merge-approval` gate; the `release` environment separately approves publication.
