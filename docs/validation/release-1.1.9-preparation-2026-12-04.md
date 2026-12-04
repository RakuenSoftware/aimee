# 1.1.9 release preparation

The next patch in the declared 1.1 series is **v1.1.9**, following released v1.1.8.
`scripts/next-release-version.sh` resolves it from the tags
(`version=1.1.9 series=1.1 latest=v1.1.8`); no patch version is hard-coded in application
sources.

## Promotion candidate

The candidate is `testing` after PR #3133 (`6b7d56676`). It is the only application change since
v1.1.8:

- PR #3133: fix delegates that fail when started together, lose files written in a new directory, or
  wait on a slow code search; stop rejecting valid reviews and answers.

Promotion refreshes `dependencies/aimee-application-sources.lock.json` for the bundled module
sources changed in PR #3133, and `tests/baselines/refactor` for the changed public header. Compose
files, external module pins, and the synthesis and embedder image locks are unchanged from v1.1.8.

[Release notes](../releases/v1.1.9/RELEASE_NOTES.md) describe the user-visible changes.

## Validation and remaining gates

`scripts/check_application_source_lock.py check`, `scripts/refactor_baselines.py check`, and
`scripts/check-docs.py` pass on the prepared tree. The collision and lost-file fixes have tests that
fail on the old code. The rewritten search query returned the same results as the old one on a live
database. The changes have not been run end to end on a deployed server. The promotion PR runs its
own CI and the reusable release builds before the protected `main-merge-approval` gate; the `release`
environment separately approves publication.
