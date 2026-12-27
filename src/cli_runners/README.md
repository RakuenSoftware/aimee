# CLI Runners (`src/cli_runners/`)

Self-contained in-repo C module implementing headless and PTY-backed CLI runner adapters (`claude`, `codex`, `gemini`, `mistral`) plus OAuth and host-bridge plumbing used by `aimee-server` to invoke external agent CLIs.

## Layout
- `cli_session.c`, `cli_session_pty.c`: process and PTY session lifecycle
- `provider_cli_adapter.c`, `server_cli_oauth.c`: provider adapter dispatch and CLI OAuth flow
- `cli_claude.c`, `cli_claude_native.c`, `claude_headless.c`: Claude CLI and headless adapters
- `cli_codex.c`, `cli_codex_profile.c`: Codex CLI adapter and profile config
- `cli_gemini.c`, `gemini_headless.c`, `gemini_host_bridge.c`: Gemini CLI adapter and host bridge
- `cli_mistral.c`: Mistral CLI adapter
