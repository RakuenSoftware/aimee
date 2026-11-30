# 1.1.7 release preparation

The next patch in the declared 1.1 series is **v1.1.7**, following released v1.1.6
(published 2026-11-29). `scripts/next-release-version.sh` resolves it from the tags
(`version=1.1.7 series=1.1 latest=v1.1.6`); no patch version is hard-coded in application
sources.

## Promotion candidate

`release/v1.1.7` starts from testing commit `322850c13` (merge of PR #3123), which is a direct
descendant of `main` (`ea9767cdf`, `v1.1.6`). The application changes are:

- PR #3123: fix the workspace runner poll-deadline claim race in `server-go/modules/workspace/runner_io.go`
  with regression test `TestRunnerPollExitsBeforeDeadlineMargin`; add first-class Antigravity
  (`agy`) hook dialect, MCP, hooks, and rule integration; add first-class MiniMax Code (`mcode`)
  hook client and `configure-hooks.sh` setup with matrix tests.

PR #3123 merged to `testing` at `322850c13`.

Promotion refreshes `dependencies/aimee-application-sources.lock.json` for the bundled `workspace`
and `translation` module source digests changed in PR #3123. `tests/baselines/refactor/index.json`,
Compose files, external module pins, and the synthesis and embedder image locks are unchanged from
v1.1.6.

[Release notes](../releases/v1.1.7/RELEASE_NOTES.md) describe the user-visible changes.

## Validation and remaining gates

`scripts/check_application_source_lock.py check`, `scripts/refactor_baselines.py check`, and
`scripts/check-docs.py` pass on the prepared tree. The promotion PR runs its own CI and the
reusable release builds before the protected `main-merge-approval` gate; the `release` environment
separately approves publication.
