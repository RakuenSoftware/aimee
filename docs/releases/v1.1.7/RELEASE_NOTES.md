# Aimee 1.1.7

A patch release in the `1.1` series. It fixes a workspace runner poll-deadline race that could
stall remote `aimee git` RPCs for 90 seconds on fast LANs, and adds first-class Antigravity
(`agy`) and MiniMax Code (`mcode`) hook, MCP, and rule integrations.

## Upgrade

- No Compose or configuration change. Take the new images as for any patch release.
- No new database schema migrations. Stored data is kept; nothing is rewritten.
- Update thin clients too so Antigravity (`agy`) and MiniMax Code (`mcode`) hook payload handling
  and `configure-hooks.sh` support are available locally.

## Changes

- **Fix workspace runner poll-deadline claim race (#3123).** `rendezvous.poll` in
  `aimee-module-workspace` now exits `ioPollDeadlineMargin` (150 ms, scaled for short deadlines)
  before the bus invocation deadline and uses an `exchange.accepted` handoff confirmation. An
  expiring `POST /v1/runner/poll` goroutine can no longer claim a freshly submitted op whose reply
  the bus discards as cancelled, eliminating 90-second stalls on remote `aimee git` commands.
- **First-class Antigravity (`agy`) integration (#3123).**
  - `aimee_hook_ir_parse`, `cli_main`, and `cli_session_start` now accept Antigravity's camelCase
    protojson hook payloads (`toolCall`, `conversationId`, `error`, `CommandLine`, `Path`) and emit
    Antigravity's native hook response contracts (`decision` / `reason` / `overwrite` for
    `PreToolUse`, `{}` for `PostToolUse` and `SessionStart`) when `AIMEE_HOOK_CLIENT=antigravity`.
  - `configure-hooks.sh` detects Antigravity and idempotently configures
    `~/.gemini/config/mcp_config.json`, `~/.gemini/config/hooks.json`, and
    `~/.gemini/config/rules/aimee.md`.
- **First-class MiniMax Code (`mcode`) integration (#3123).**
  - `cli_main` enables structured `PreToolUse` JSON decisions and `updatedInput` rewrites for
    `AIMEE_HOOK_CLIENT=minimax-code` and recognizes MiniMax Code's native `task` sub-agent tool.
  - `configure-hooks.sh` detects MiniMax Code and idempotently configures `~/.minimax/hooks.json`
    (mode `0600`, top-level `enabled: true`, bounded `1..10s` timeouts, lowercase native matchers)
    and `~/.minimax/mcp.json`.

## Unchanged

- Compose files, synthesis images, and embedder images are the same as 1.1.6.
- Server images remain `linux/amd64` only; thin clients are built for every platform.
