# Proposal: Live semantic context at the filesystem-authority boundary

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Author:** JBailes with Codex
- **Date:** 2026-09-01
- **Charter roles:** Recall, Enforce, Execute, Evaluate-Optimize, Gate-Promote
- **Related:** [Code intelligence](../../CODE_INTELLIGENCE.md),
  [Agent-facing code intelligence effectiveness](../done/agent-facing-code-intelligence-effectiveness.md),
  [Language coverage](code-intelligence-language-coverage.md),
  [Surface-neutral retrieval](../done/surface-neutral-retrieval-substrate.md),
  [Remote-first session start](../done/remote-first-session-start.md),
  [Server-driven thin client](server-driven-thin-client.md), and
  [Thin-client capability advertisement](../rejected/thin-client-capability-advertisement.md).

## Completed baseline (S0 and S1 passed)

S0 and S1 are implemented and verified:

- **S0 baseline** ([`live-semantic-context-s0`](../../validation/live-semantic-context-s0.md)): pinned 45-task corpus, real `gopls` and `Pyright` Linux/macOS CI gates, and reproduced cold-diagnostic false-empty and staleness defects.
- **S1 local value spike** ([`live-semantic-context-s1`](../../validation/live-semantic-context-s1.md), `src/modules/lsp/lsp_context.c`, `src/modules/lsp/lsp_context.h`, pinned at `474bd69954237fca249eb44e942caeab4270ad5e`): batched grouped `lsp context` (up to 16 `{operation,file,line,column}` anchors for `definition` and `references`), active-worktree canonical path containment, saved-file freshness proof (whole-file SHA-256 + document version), and typed outcome envelopes (`ok`, `empty`, `stale`, `unavailable`, `unauthorized`, `unsupported`, `abstained`).
- **Evidence epoch 3 passed material value and safety gates:** 135/135 paired cells + 12/12 adversarial failure-overlay cells; 45/45 exact target resolution; on 30 semantic pairs, median tool calls dropped 66.67% (95% CI 50.00–66.67%) and median wall time dropped 38.69% (95% CI 33.27–41.80%) while task success held; 96.67% adoption; zero control regressions; 20/20 clean cold starts for `gopls` and `Pyright` on both Linux and macOS.

S2 productionization of the passing local workflow is authorized. S3 (detached worktrees / Windows) and S4 (additional LSP methods / handles) remain separately gated and do not inherit S1's result.

## Architecture and Module Doctrine boundaries

- **Durable intelligence stays in KB:** The KB (`server-go/modules/kb/`, `server-go/modules/memory/`, PostgreSQL via Go `postgres` — no legacy DB2) owns natural-language discovery, history, cross-repo traversal, code graph, memory, and blast radius. Live semantic state is process-local and disposable; it never writes directly into KB PostgreSQL.
- **Routing and policy belong in Go:** Under the Module Doctrine, semantic query routing, active-worktree authority validation, readiness reporting, and execution-policy confinement rules belong in Go (`server-go/modules/workspace/`, `server-go/modules/kb/`, `server-go/modules/tools/`, `server-go/modules/execution-policy/`) speaking over the event bus; `src/modules/lsp/` remains the native LSP process/transport adapter at the filesystem-owning host.
- **Explicit degradation:** When KB is unavailable, exact anchored questions may return `provider: local_lsp` or `provider: local_structural` while explicitly reporting the durable leg `unavailable` (never false-empty). Natural-language, historical, or cross-repo questions return `abstained` or `unavailable`.
- **Execution confinement:** Language servers are operator-configured executables only (never repo-supplied), run with scrubbed environments (no Vault/provider/forge/DB credentials), read-only method allowlists (no rename, codeAction, executeCommand, or workspace edits), bounded resources/circuit breakers, and canonical path containment against the active worktree. Any unproved sandbox property must be advertised as `degraded`.

## Remaining delivery slices

### S2: Productionize the promoted local workflow (authorized)

1. **Preflight readiness and setup integration:** Report three independent readiness lines in `doctor`/setup: durable KB code intelligence, live local semantics (verifying configured binaries initialize, sync, and answer a fixture rather than merely checking `PATH`), and local fallback. Require explicit operator confirmation before persisting any discovered language-server command.
2. **Selective `index investigate` integration:** Allow `index investigate` to invoke batched `lsp context` only for the S1-promoted local definition/reference task classes, behind `observe`/`on`/rollback controls, labeling durable and live-semantic evidence legs separately in the typed response envelope.
3. **Shared provider process lifecycle:** Prove that concurrent agent/delegate calls reuse one healthy language-server process per `(filesystem authority, worktree, server definition)` without cross-worktree contamination, race conditions, or leaked processes on crash/restart.
4. **Continuous baseline guard:** Retain paired comparisons against ordinary local inspection so tool-schema overhead or adoption drift does not regress control tasks.

### S3: Detached worktree routing and platform truth (separately gated)

1. **Detached worktree runner operation:** Add a closed, declarative `semantic.query` operation over the existing workspace runner channel (`aimee workspace serve`) carrying only `(operation, project, worktree, workspace-relative file, position, views, budgets, observed version)` — never executable commands, server paths, or free-form env vars.
2. **Cross-path verification:** Re-run confinement, freshness, crash, and concurrency suites across mismatched server/client paths.
3. **Windows truth:** Keep Windows advertised as `unsupported` before invocation until a native Windows provider passes the same S1 correctness, confinement, and 95% cold-start availability gates.

### S4: Optional semantic methods (independently gated)

`hover`, `implementation`, `typeDefinition`, `outline`/document symbols, dependency-source navigation, and opaque handles are independent candidates. Each requires its own task class, cheaper baseline, attributable implementation slice, and S1-equivalent paired value/safety gate before promotion.

## Acceptance criteria

- **S2:** `doctor`/readiness reports durable, live-semantic, and fallback lines independently; `index investigate` observe/on/rollback passes paired non-regression on the pinned 45-task corpus; concurrent multi-agent tests verify single-process reuse, zero cross-worktree leaks, and clean recovery from LSP crashes/timeouts.
- **S3:** Detached-runner `semantic.query` passes zero path-escape, zero stale-as-current, and zero false-empty assertions across mismatched client/server paths; Windows accurately advertises `unsupported` (or passes 20/20 clean starts if implemented).
- **S4:** No additional LSP method or handle scheme ships by default without its own pre-registered paired material-value and safety gate.
