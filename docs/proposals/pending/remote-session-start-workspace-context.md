# Remote session start: workspace context residual

- **State:** pending
- **Updated for current system:** 2026-12-11

**Archived parent:** [`remote-first-session-start.md`](../done/remote-first-session-start.md)

## Current codebase state

- **Remote session start hook is shipped:** `src/cli/cli_session_start.c` (`aimee session-start`) reads host hook JSON from stdin and forwards `hooks.session_start` (`POST /v1/hooks/session_start`) to the remote `aimee-server` (`src/server/server_http_routes.c:1795`), while `src/headers/cmd_session_start_util.h` parses hook payloads and `src/server/server_state.c:1163` exposes `handle_workspace_context` (`workspace.context`).
- **Remote thin-client rule (`docs/ARCHITECTURE.md`):** Remote clients upload bytes explicitly; `aimee-server` never resolves a path on the client's machine.
- **Remaining gap:** `src/cli/cli_session_start.c` does not yet discover supported client-side workspace convention files (such as `CLAUDE.md`, `AGENTS.md`, or repository-level instruction/context files) into a bounded, versioned context payload, nor does the server apply Go-owned schema validation, deterministic truncation, secret redaction, and explicit untrusted-provenance tagging before injecting that context into session start. Obsolete pre-remote compatibility fields also remain unretired.

## Ownership and Module Doctrine alignment

- **Thin client (`src/cli/cli_session_start.c`, `src/modules/workspace/`):** Performs bounded, symlink-safe local discovery of supported convention files within the active workspace root and uploads a versioned payload (`workspace_context_v1`) in the `POST /v1/hooks/session_start` request. Never sends arbitrary host paths outside the workspace.
- **Go `workspace` / `aimee` (`server-go/modules/workspace/`, `server-go/modules/aimee/`):** Owns schema validation, byte/count bounds, deterministic truncation markers, provenance tagging (explicitly marking client-uploaded workspace context as untrusted data, never elevated to system authority), and session-scoped storage/rendering policy.
- **Go `execution-policy` / redaction:** Applies deterministic secret/credential redaction before any uploaded workspace context is persisted or injected into model prompts.
- **C `/v1` handler (`src/server/`):** Mechanical HTTP ingress only; forwards the authenticated payload over the bus and returns the composed session-start response.

## Remaining deliverables and acceptance criteria

1. **Client-side convention discovery:** Discover supported workspace convention files in deterministic order on the client (`src/cli/cli_session_start.c`), enforcing strict workspace-root containment (`O_NOFOLLOW`, no parent traversal, regular files only), per-file and total byte caps, and sending a versioned `workspace_context` payload (`schema_version: 1`) with relative paths and content digests.
2. **Server-side validation, truncation, redaction, and provenance:** Validate `workspace_context` in Go against a closed schema (rejecting unknown versions, absolute paths, traversal, and over-limit payloads), apply explicit truncation markers (never silent drop), redact detected secrets, and tag injected blocks with explicit client-uploaded provenance so they cannot impersonate server policy or memory authority.
3. **Compatibility window & retirement:** Document and retire obsolete pre-remote session-start compatibility fields after a bounded compatibility window, ensuring older clients without `workspace_context` continue to start sessions cleanly.
4. **Adversarial & remote-only test matrix:** Add unit and integration tests covering: absent repository / non-Git directory, large workspaces exceeding byte/file caps, hostile files (symlinks outside root, binary/NUL bytes, prompt-injection strings, embedded secrets), legacy clients omitting `workspace_context`, and strict remote-only operation proving the server never opens client filesystem paths.
