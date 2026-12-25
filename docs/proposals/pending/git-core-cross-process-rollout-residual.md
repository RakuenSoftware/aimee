# Git core contract: cross-process rollout residual

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived source:** [`git-core-contract-runtime-residual.md`](../done/git-core-contract-runtime-residual.md)

## Delivered baseline

- `git` is a required core module (`principal_ref: 13`, `src/modules/git/module.yaml`, `docs/modules/git.md`) with `ownership_complete: true` and declared C/Go ownership.
- The separately supervised Go module `server-go/modules/git/` already serves six stages over the local event bus (`events 7425–7430`):
  - Stage 1 (`EventKind` `7425`): `git-operation` (`GOPS`/`GCLS` classification and credential-requirement tagging)
  - Stage 2 (`EventRefValidate` `7426`): `git-ref-validation` (branch/ref allowlist, fail-closed with no C fallback)
  - Stage 3 (`EventCIGrade` `7427`): CI status grading (`ci_grade.go`)
  - Stage 4 (`EventForgeRequest` `7428`): forge HTTP requests routed through `server-go/modules/egress` (`forge_request.go`)
  - Stage 5 (`EventCredResolve` `7429`): credential resolution (`cred_resolve.go`)
  - Stage 6 (`EventVerifyRun` `7430`): verification state (`verify_state.go`)

## Current gaps and remaining work

Under the Module Doctrine (`docs/ARCHITECTURE.md`), all domain logic and state belong in `server-go/modules/git/`, outbound forge/OAuth HTTP must cross `server-go/modules/egress`, and C owns only transport/ingress/bus/audit. Today, substantial Git execution still runs in-process in C under `src/modules/git/`:

- **Migrate remaining C execution behind the Go `git` bus contract:** Move repository I/O (`git_ops.c`, `mcp_git_query.c`, `mcp_git_write.c`, `mcp_git_branch.c`, `mcp_git_integrate.c`, `mcp_git_pr.c`), verification pipeline execution (`git_verify*.c`), OAuth device/forge flows (`git_oauth_*.c`, `git_pr_api.c`, `git_org_repos.c`), and SSH/credential injection (`git_ssh_agent.c`, `git_cred_inject.c`, `git_forge_vault.c`) into `server-go/modules/git/` stages using `workspace`, `vault`, `execution-policy`, `audit`, and `egress` over the event bus.
- **Unified CLI/MCP grammar:** Fold the duplicate in-process `cmd_git` parser (`src/cmd_infra.c`) and thin-client `marshal_git_cli` (`src/cli/cli_v1_routes.c`) onto the single bus-backed Git surface.
- **Exhaustive failure-class proofs:** Exercise and verify repository-missing, worktree-conflict, detached-HEAD, authentication/credential failure, cancellation/deadline expiration, and concurrent-mutation failure classes across the bus boundary.
- **Memory ingest provenance:** Preserve principal, repository, producer, and redaction provenance on all `memory.repository-record.ingest.v1` submissions sent from `git` to `memory` over the bus.
- **Staged rollout, telemetry & bypass rejection:** Add compatibility telemetry, staged enablement with tested rollback thresholds, and lint/build checks rejecting direct C callers that bypass the `git` module bus contract.

## Acceptance criteria

- All Git repository read, write, integration, verification, and forge operations execute in the separately supervised Go `git` process (`server-go/modules/git/`) via the event bus, with all outbound forge/OAuth HTTP traversing `server-go/modules/egress`.
- Bus-level integration tests cover every operation and failure class (non-git workspace `capability_absent`, worktree violation, detached-HEAD, auth/vault denial, cancellation, concurrency) and prove `memory.repository-record.ingest.v1` provenance integrity.
- A staged-rollout and rollback fixture proves behavioral parity during transition and clean rollback after partial enablement.
- No production caller in `src/server/` or `src/kb/` directly invokes in-process C git execution helpers outside the bus client boundary.
