# Config authority surface residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`config-single-source-of-truth-audit.md`](../done/config-single-source-of-truth-audit.md)

## Delivered foundation

- The archived audit established the governing rule: durable behavior and tuning belong to the `config` module with validated environment overrides, while secrets, bootstrap transport, process propagation, test harnesses, and security-disabling deployment controls may remain env-only by an explicit reviewed decision.
- Configuration ownership has been extracted into the standalone pure-Go module `github.com/RakuenSoftware/aimee-module-config` (pinned in `server-go/go.mod`, principal `2`, event `4609`, contract `src/modules/config/eventcontract/operations.json`), consumed by Go modules via `server-go/config/` and by C callers via `src/config_client*.c` (`scripts/check-config-module-boundary.py`).
- The falsey `AIMEE_ANTIPATTERNS_BYPASS` fail-open bug is fixed and guarded by `scripts/check-config-failopen.py`.
- The retired DB2 process and native storage provider are gone; `server-go/modules/postgres/` is the sole database provider for both Server and KB.

## Current gaps and remaining work

1. **KB cache TTL wiring:** `src/server/server_main.c` (`kb_cache_configure(-1)`) still ignores the configured KB cache TTL and falls back to the env/default path in `src/modules/kb_client/kb_client_cache.c`. Feed the effective value from the `config` module contract into `kb_cache_configure`.
2. **Main-checkout edit authority:** Reconcile and document the precedence and failure semantics among `require_session_worktree`, `AIMEE_ALLOW_MAIN_CHECKOUT` (`src/util.c`, `src/cli/cmd_hooks.c`), and the `.git/aimee-allow-main-edits` repository marker so no override silently weakens policy.
3. **Cross-family reconciliation:** Reconcile remaining env-override and config-authority gaps across autonomy spend/admission rails, workflows (`server-go/modules/workflows/`, `aimee-wfe`), verification (`src/modules/git/git_verify*.c`, `server-go/modules/git/`), PostgreSQL/storage (`server-go/modules/postgres/`), retrieval/memory (`server-go/modules/memory/`), runtime/control web (`runtime-web/`, `control-web/`, `server-go/modules/{runtime-web,control-web}/`), MCP (`server-go/modules/mcp/`, `src/modules/protocols/mcp/`), indexing, refresh, and log-level families.
4. **Full Go, C, and CLI enumeration:** Expand coverage from the previously sampled C/CLI surfaces to all `server-go/` packages, `runtime-web/`, `control-web/`, `src/`, and `deploy/container/optional-modules-lib.sh` (`AIMEE_MODULE_*`).
5. **Machine-readable env-only allowlist:** Commit a single machine-readable allowlist recording every retained env-only input with its category (secret, bootstrap transport, process propagation, security control, test-only), rationale, and owning module.

## Module Doctrine ownership

- `github.com/RakuenSoftware/aimee-module-config` (`config`, principal `2`) owns canonical durable configuration keys, defaults, validation, and snapshots.
- Go modules under `server-go/modules/` consume effective values through `server-go/config/` over the event bus; C transport/ingress code consumes values through `src/config_client*.c` without parsing `aimee.yaml` or inventing parallel defaults.

## Acceptance criteria

- A deterministic lint script (wired into `make lint`) inventories `getenv` / `os.Getenv` / `os.LookupEnv` configuration inputs across `src/`, `server-go/`, `runtime-web/`, `control-web/`, and CLI entrypoints.
- Every durable behavioral or tuning knob maps to a declared key in `aimee-module-config` with round-trip test coverage and value-validated env override handling (unknown or malformed override values fail closed and never silently weaken the configured value).
- Every retained env-only variable matches an entry in the committed machine-readable allowlist with owner and rationale; adding an unlisted `getenv` / `os.Getenv` fails the checker.
- `src/server/server_main.c` passes the configured KB cache TTL to `kb_cache_configure`, covered by a unit test.
- Precedence among `require_session_worktree`, `AIMEE_ALLOW_MAIN_CHECKOUT`, and `.git/aimee-allow-main-edits` is documented and tested for both allow and fail-closed paths.
