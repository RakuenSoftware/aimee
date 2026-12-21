# Thin client

`aimee` is a DB-free client for Linux, macOS, and Windows. It owns client-local work: hooks, stdio
protocols, source reads, uploads, and local CLI-agent execution. The server owns state, policy,
credentials, and model calls.

## Connect

```bash
aimee remote set https://host:8743 <wizard-bearer>
# Or read the token from stdin so it never appears in argv or shell history:
printf '%s' "$TOKEN" | aimee remote set https://host:8743 --token-stdin
aimee remote status
```

For the first user, copy this command from the setup wizard. The enrollment path pins the server
certificate and Linux generates/enrolls a client mTLS certificate. The server binds that certificate
to the authenticated wizard account with an explicit full grant. Verify the printed fingerprint out
of band.

For another client, copy the current primary bearer once, run `remote set`, then run
`aimee remote enroll` on that client. Enrollment mints an additional bearer and keeps every
existing client valid. `api.rotate_bearer` is deliberately different: it revokes the primary and
all enrolled bearers, so use it only for an explicit revoke-all operation.

Connection precedence is:

1. per-command transport flags;
2. `AIMEE_SERVER_URL` and token/certificate environment;
3. `~/.config/aimee/remote.conf`;
4. the local Unix socket.

`aimee remote clear` removes the persisted remote target and returns to the local socket.

## What stays on the client

- the checked-out working tree;
- local paths and filesystem handles;
- supported coding-tool hook and MCP/ACP configuration;
- native TLS trust state;
- installed provider CLIs and their local logins;
- runner execution explicitly delegated back to this client.

The client does not hold DB1, KB_STORE, server vault keys, workflow state, or KB credentials.

Globally installed Aimee hooks apply repository policy only inside registered
workspaces. Outside those workspaces, session startup, discovery, Git, and sub-agent
hooks do not block ordinary tools or create a session worktree.

Git worktree isolation is enabled by default within that scope. Set `require_session_worktree` to
`false` in the instance settings to disable automatic worktree creation, hook path
routing, and worktree write restrictions. Ordinary non-Git folders are writable
with isolation enabled. A remote hook carries the client's filesystem scope check
under its authenticated session identity; the server does not infer the client's
Git state from its own filesystem. Other write policies still apply.

## Workspaces and uploads

```bash
cd /path/to/project
aimee workspace add .
aimee index scan .
aimee kb docs push ./docs/design.pdf
```

The client reads and uploads bytes. The server records a detached workspace and sends content to the
KB. It never tries to open `/path/to/project` on its own filesystem.

For `aimee git`, an explicit `path=` (or `repo=` alias) selects the checkout and
its detached runner, independently of the invoking directory or previous session
worktree. Native hooks leave that Git request intact; the Git handler applies
policy to the selected target. An unavailable explicit target fails without
falling back to another checkout. An explicit tool `workdir` likewise takes
precedence over the session's launch directory.

New tmux-backed CLI sessions start non-login interactive Bash, which loads
`~/.bashrc` without the login profile resetting the inherited executable search
path. Existing login-shell sessions already load `.bashrc` through `.bash_profile`
when configured there.

Uploads are bounded and chunked where the operation permits it. A source change during an upload is
detected through size/hash metadata rather than accepted as one coherent file.

## Remote writes

The bearer is read-only by itself. The setup wizard's first user receives a certificate-bound `full`
grant when CSR enrollment completes; possession of only the bearer cannot exercise it. `full` covers
memory, document, index, agent, delegate, runner, and workspace-control operations.

Additional users use short-lived KB-signed identities and grants for the exact server, team, and
subject. `data` is sufficient for memory, document, and index writes. The old
`aimee.api.remote_writes` value is not an authorizer.

## Local CLI agents

Some providers are local programs rather than HTTP APIs. They need the local executable, terminal,
working tree, and login. When a remote workspace selects one, the server sends a bounded execution
request over the client runner channel.

The provider login stays on the client. The server receives output and status, not the credential.
Runner and workspace writes require full remote-write authority.

Claude CLI delegation is disabled by default. Enable it only after checking the provider's terms for
unattended use.

## Credentials

API keys, server-side OAuth tokens, git credentials, and delegate secrets belong in the server vault.
Do not keep them in `agents.json` or push them once per session.

Legacy client key files should be imported, verified, and removed using the installed agent/vault
commands. Keep a secure backup until the first successful provider probe.

## Client integrations

### Local model proxy

To route Codex or OpenCode through Aimee's model API, launch them with:

```bash
aimee launch --gateway -- codex
aimee launch --gateway -- opencode
```

The thin client starts an authenticated listener on an unused `127.0.0.1` port,
selects the server's `aimee` primary-agent binding by default, and owns the
listener lifetime until the launched client exits (returning its exit status).
For Codex, it selects the Aimee Responses provider and disables the Aimee
CLI/MCP plugin for that invocation; use `codex -m <agent-name>` to select
another binding advertised by `/v1/models`. For OpenCode, it injects an
OpenAI-compatible `aimee` provider (`@ai-sdk/openai-compatible`) through
`OPENCODE_CONFIG_CONTENT` referencing the per-launch `OPENAI_API_KEY`, selects
`aimee/aimee` by default, and merges cleanly with any existing
`OPENCODE_CONFIG_CONTENT`; use `opencode -m aimee/<agent-name>` to select
another agent binding. Your global Codex and OpenCode configurations are
preserved. Ordinary `aimee launch -- <client>` keeps the client's own provider
connection.

Codex 0.153.4 hook discovery ignores command-line plugin-disable overrides, so
the launcher creates a private `aimee-proxy-*.config.toml` profile in `CODEX_HOME`
(default `~/.codex`). It disables only `aimee@local`; other hooks and their trust
settings remain intact. The profile is removed on child exit, launch failure,
and handled termination. An uncatchable kill can leave this credential-free file
behind. The installed-plugin regression includes a positive control and verifies
that an unrelated user hook still executes.

This launcher targets Codex runtime commands, such as interactive Codex and
`codex exec`. An explicit Codex `--profile` after `--` is preserved, not consumed
as an Aimee remote profile. In that case, the launcher warns that your selected
profile must contain `[plugins."aimee@local"]` with `enabled = false` to suppress
the CLI hooks; no temporary profile replaces your selection.

The local credential is generated for each launch. Aimee replaces it with the
configured remote bearer and uses its existing server certificate pin and client
mTLS identity for the upstream connection. The remote bearer is not passed to
the launched client. Responses, including SSE and upstream HTTP errors, are
relayed as they arrive. Client disconnects close the upstream connection. The
host runner pool starts before the listener binds (`SO_REUSEADDR`), pools
host-bridge channels, and retries transient bridge submissions.

For a persistent listener managed by a terminal or service manager:

```bash
export AIMEE_PROXY_TOKEN="$(openssl rand -hex 32)"
aimee proxy --port 8911
```

Configure the consuming client with `http://127.0.0.1:8911/v1` and the same local
token. For Codex, use a custom provider with `wire_api = "responses"` and
`env_key = "AIMEE_PROXY_TOKEN"`; the variable must be available to both processes.
For OpenCode, add an `@ai-sdk/openai-compatible` provider pointing `options.baseURL`
at `http://127.0.0.1:8911/v1` with `options.apiKey = "{env:AIMEE_PROXY_TOKEN}"`
and model `aimee`.
Disable the Aimee plugin when using this standalone setup to avoid also invoking
its tool integrations. The listener accepts Bearer authentication or Anthropic's
`x-api-key` header, permits only model API routes, and supports up to eight
concurrent requests. Requests need Content-Length framing and are limited to
4 MiB; HTTP upgrades, chunked request bodies, and browser-origin requests are
rejected. Streaming responses are not subject to that body-size limit. Remote
routes still have to be supported by the selected Aimee server.

A remote `401` or `403` is returned unchanged. If the server rejects the client
certificate, `aimee remote status` distinguishes that from a bearer rejection.
The server operator must check the enrollment/revocation state and provision a
valid identity; the proxy does not replace credentials or weaken TLS checks.

Run the regression suite with `make -C src proxy-tests`. It uses isolated local
HTTP/mTLS peers and, when installed, real Codex against deterministic Responses
fixtures, including failed streams. No model-provider account is needed. Set
`AIMEE_TEST_REQUIRE_CODEX=1` to fail if the compatibility client is missing.
The suite also runs with the native unit tests and sanitizers; CI and Linux
release-artifact validation require pinned Codex 0.153.4. The testing-artifact
publisher runs the transport suite before uploading its binaries.

### Tool integrations

Setup can register:

- **Claude Code:** hooks and MCP;
- **Codex:** local plugin, hooks, and MCP;
- **OpenCode:** async v2 worktree plugin (`~/.config/opencode/plugins/aimee-worktrees.js`) using
  non-blocking `Bun.spawn`, `<aimee-session-id>` context tagging, and `message.updated` mid-turn
  yield notifications so new user messages interrupt active Gemini headless (`agy`) turns and
  resume via `agy --resume`;
- **GitHub Copilot:** supported hooks and MCP;
- **VS Code:** MCP, ACP, and model endpoints;
- **Claude Desktop:** MCP.

Set `AIMEE_NO_CLIENT_INTEGRATIONS=1` before setup to skip global changes. Registrations point to the
local `aimee` binary, which inherits the remote target. To refresh detected adapters after
upgrading `aimee` without dispatching a server command, run:

```bash
AIMEE_CONFIGURE_CLIENT_INTEGRATIONS_ONLY=1 aimee
```

## TLS by platform

| Platform | Backend | Automatic certificate enrollment |
| --- | --- | --- |
| Linux | OpenSSL | yes |
| macOS | Secure Transport | no; provision explicitly when required |
| Windows | Schannel | no; provision explicitly when required |

`AIMEE_TLS_INSECURE=1` is only for first contact with a known self-signed server. Confirm and pin the
fingerprint, then remove it.

## Failure behavior

- A changed certificate pin stops the connection.
- An expired or revoked client identity returns an authentication error.
- A missing, `off`, or insufficient grant returns `403` for writes.
- An unavailable client runner fails the local-CLI attempt; the server does not move that login to
  itself.
- A partial upload is not committed as a complete object.
- A server/client operation mismatch returns a typed unsupported-operation error.

Use `aimee remote status`, then `aimee status`, then the failing command with `--json` when available.
