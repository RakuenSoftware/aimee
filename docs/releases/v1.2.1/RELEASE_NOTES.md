# Aimee 1.2.1

A patch release in the `1.2` series. With `v1.2.0` as the highest `v1.2.*` tag, the release
process resolves the version as 1.2.1. It upgrades 1.2.0 in place: no Compose service or
configuration changes, and no migration runs. Staged code left by an unfinished 1.2.0 scan is
ignored, and the next scan of the repository publishes it.

## Fixes

- **The dashboard's administrator can save the memory backend (#3140).**
  - **The bug:** the dashboard forwarded configuration and settings saves to the Server without the signed-in account. The Server reserves the memory backend, and roundtable policy, for the appliance administrator, so it saw an anonymous local caller and refused the administrator's own save. The panel said only "save failed (502)".
  - **The fix:** both save proxies now forward the signed-in account, as the roundtable proxy already did. A refused memory-backend save answers 403 at the HTTP layer, like roundtable policy, and the panel shows the Server's message.
- **Large repositories are indexed (#3141, aims-db #16).**
  - **The bug:** publishing a scan to memory, and deleting a project, were each one request whose work grew with the repository. On a large tree the request outlived the 30-second capability it runs under, and memory refused the rest. A scan abandoned that way also wedged the next one. Cloned repositories were never indexed, and the log said only "no detail".
  - **The fix:** every code-index request to memory now does a bounded slice of work inside a 15-second deadline. A seal or project delete that needs more answers "pending", and the Server and thin client ask again until it is done. Staging keeps one copy per path, so a scan that takes over has nothing to discard. The periodic scan waits until the memory module is available.
- **Failures say why (#3141, aims-db #16).**
  - A failed code-index request is logged once under `memory`, naming the operation, route, phase, project, result, and the time taken against its budget.
  - A failure that memory reports is logged with memory's reason and returned to the caller, not read as success.
  - The memory and database modules log, in one line, why they refused an invocation. The line names fixed kinds only, never memory content.
  - See [Troubleshooting](../../TROUBLESHOOTING.md#a-repository-is-cloned-but-never-indexed).
- **No WARN on every idle workspace poll (#3141).** The workspace runner's idle long poll was logged as a failure every two seconds. It is now the expected outcome.
- **The PR attribution check pages by cursor (#3142).** The check run before a merge, in CI and in `aimee git pr merge`, lists every issue and PR in the repository. It now follows GitHub's `Link` cursor instead of page numbers, which GitHub does not support for large repositories. It reads the next page while earlier pages' rejected PRs are examined. A full page that arrives without a `Link` header is refused rather than taken as the end.

## Agents

- **Agents can find why a PR's CI failed (#3140).** The `git_pr` tool's `failures` action already reported:
  - each failed job;
  - the step that failed;
  - the tail of that step's log.

  Nothing advertised it, so agents only saw `checks`, whose details URLs they cannot open. It is now listed wherever PR actions are:
  - the CLI help;
  - the delegate tool schema;
  - the MCP git tool;
  - the tool's own error for an unknown action;
  - `docs/agent.md`.

  Its `count` argument sets how many failed jobs include their log tail (default 3, at most 10). The delegate schema no longer describes `wait` as a blocking poll, which the Server rejects.

## Upgrade

Pull the 1.2.1 images and restart the stack. A 1.1 installation still needs the clean install
described in the [1.2.0 notes](../v1.2.0/RELEASE_NOTES.md).
