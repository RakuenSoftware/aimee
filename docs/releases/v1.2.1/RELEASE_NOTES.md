# Aimee 1.2.1

A patch release in the `1.2` series. With `v1.2.0` as the highest `v1.2.*` tag, the release
process resolves the version as 1.2.1. It upgrades 1.2.0 in place: nothing changes in storage,
Compose services or configuration.

## Fixes

- **The dashboard's administrator can save the memory backend (#3140).**
  - **The bug:** the dashboard forwarded configuration and settings saves to the Server without the signed-in account. The Server reserves the memory backend, and roundtable policy, for the appliance administrator, so it saw an anonymous local caller and refused the administrator's own save. The panel said only "save failed (502)".
  - **The fix:** both save proxies now forward the signed-in account, as the roundtable proxy already did. A refused memory-backend save answers 403 at the HTTP layer, like roundtable policy, and the panel shows the Server's message.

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
