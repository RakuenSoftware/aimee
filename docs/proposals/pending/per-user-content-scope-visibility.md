# Proposal: Per-user content scope — unified Go `ContentVisibilityDecision`

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Scope:** KB and Server tenancy and read visibility across database content, code index, workspace, and memory.
- **Decision review:** Aimee roundtable `roundtable-261796393f7c902f80808996` approved the corrective intent, ownership boundary, memory default, and migration authority with no findings.

## Current codebase baseline and remaining gap

Substantial compatibility controls have landed, but the core architectural objective — **one Go-owned canonical content-visibility decision across all read surfaces** — is still unimplemented:

- **What exists today:**
  - Tenancy tables (`teams`, `kb_project`, memberships, access modes) and delivered reader-context identity (`done/per-user-content-scope-reader-identity.md`, `done/per-user-content-scope-identity-map.md`).
  - Compatibility SQL RLS in `src/modules/kb/c/schema.sql` (`kb_project_visible()`, `kb_content_scope_enable()`, document/vector policies, legacy quarantine) verified against `aimee_kb_runtime` in `src/tests/test_content_scope_pg.c`.
  - Server API gating of `scope=all` on `CAP_CROSS_SCOPE_READ` (`src/server/server_api.c:347`).
  - Shared Go `postgres` module (`server-go/modules/postgres/`) and Go `memory` module (`server-go/modules/memory/`) replacing the retired DB2 process and native C memory engine (`docs/ARCHITECTURE.md`).
- **What remains open:**
  - `ContentVisibilityDecision` does **not** exist in `server-go/modules/execution-policy/`.
  - SQL (`kb_project_visible()`) still independently derives membership and therefore acts as a second policy owner rather than a mechanical enforcer of a Go decision.
  - Code-index `files` rows, Go `workspace` (`server-go/modules/workspace/`) / C workspace adapters (`src/modules/workspace/`), and Go `memory` (`server-go/modules/memory/`, which still accepts `include_all` booleans across internal/public commands) do not yet consume one canonical `ContentVisibilityDecision`.

This proposal covers reads: get, list, search, code-index lookup, workspace open/list, and memory recall. It does not redesign write authorization, authentication, or existing membership semantics.

## Authorization ownership (Module Doctrine)

- **Go `execution-policy`** (`server-go/modules/execution-policy`, principal `17`) is the sole canonical owner of content-visibility authorization. It evaluates authenticated actor identity, exact tenancy and code-project referents, workspace identity, action, resource class, and resource identity, emitting either a typed denial or a versioned, immutable, request-bound `ContentVisibilityDecision`:
  - policy and schema versions;
  - authenticated actor and issuing service principal;
  - exact tenancy `kb_project.id`, exact code-index `projects.id`, and workspace identity;
  - closed action and resource-class enums plus exact resource referent when present;
  - request and input digest, correlation identity, issuance time, expiry, and decision ID;
  - allow/deny verdict and a stable redacted audit reason.
- Reuse across actor, request, project, action, resource, or expiry denies. Missing, malformed, unverifiable, or ambiguous decisions deny. Downstream consumers may narrow an allow (e.g., path containment) but may never convert a Go denial into an allow.

## Resource binding and enforcement

### Go `workspace` (`server-go/modules/workspace/`)

Constructs canonical bounded resource context from authenticated request facts (runner identity, workspace containment, exact code-project ID, exact tenancy `kb_project.id`). It never infers authorization from a filesystem path or caller-supplied project name. It requests a `ContentVisibilityDecision` from `execution-policy` before list, open, search, or runner I/O. Retained C workspace adapters (`src/modules/workspace/`) remain narrowing containment/I/O adapters and never grant visibility.

### Go `postgres` (`server-go/modules/postgres/`) and PostgreSQL RLS

Go `postgres` (the sole owner of PostgreSQL connections and transactions for both Server and KB) consumes `ContentVisibilityDecision` over its typed bus contract and binds exact actor, project, action, resource class, decision ID, and request digest transaction-locally. Only the admitted `postgres` module holds the runtime database role and setter; generic roles cannot manufacture scope, and transaction-local scope is cleared before pooled connection reuse.

PostgreSQL RLS mechanically enforces the transaction-local decision bounds: missing scope, unattributed rows, project mismatch, or resource-class mismatch returns zero rows. `kb_project_visible()` remains a narrowing-only compatibility constraint during cutover and is retired as an independent policy owner once parity is proved.

Because `projects.name` is globally unique in the code index while `kb_project.name` is unique only per team, content binds strictly by exact IDs (`projects.id -> projects.kb_project`). The `files` code-index table and all document, vector, PDF, structured-document, region, cell, and asset tables enforce this exact relation.

### Go `memory` (`server-go/modules/memory/`)

Learned and user-derived memory is **project-scoped by default** (approved in `roundtable-261796393f7c902f80808996`). Shared/global memory is an explicit class requiring separate Go authorization. Legacy untagged memory is invisible to ordinary scoped recall until attributed. Ordinary callers cannot set `include_all`; cross-scope `include_all` requires an explicitly authorized migration/audit capability verified by `execution-policy`.

## Migration authority

Activation uses **backfill-then-enable** via a Go-authorized maintenance operation on `server-go/modules/postgres`:

- Existing rows are attributed (or quarantined into a no-member scope), preflight counts verify no unexpected unattributed/ambiguous rows remain, and Go `execution-policy` authorizes activation bound to operator actor, schema/policy version, preflight digest, request ID, and expiry.
- Go `postgres` verifies the bound decision and enables `FORCE ROW LEVEL SECURITY` atomically; stale preflights, mismatched digests, expired decisions, or direct generic-role calls fail closed without altering activation state.

## Implementation slices

1. **Typed Go policy contract.** Add bounded content resource input and `ContentVisibilityDecision` to `server-go/modules/execution-policy` with typed bus codecs and denial reasons.
2. **Go `workspace` integration.** Bind exact actor/workspace/code-project/tenancy-project facts and require `ContentVisibilityDecision` before list/open/search/runner I/O.
3. **Go `postgres` transaction-local binding.** Consume `ContentVisibilityDecision` in `server-go/modules/postgres`, bind transaction-locally, clear on pool return, and reject direct/generic-role scope setting.
4. **Exact RLS conversion.** Convert document, file-index, vector, PDF, structured-document, descendant, asset, and `files` code-index policies to exact decision-bound RLS; retire SQL-only membership derivation after parity.
5. **Go `memory` attribution and recall.** Enforce project-scoped default in `server-go/modules/memory`, quarantine untagged legacy rows, and require explicit `execution-policy` authority for shared/global or `include_all`.
6. **Go-authorized activation.** Replace direct `kb_content_scope_enable()` SQL calls with the Go-authorized preflight + atomic activation operation.
7. **End-to-end promotion.** Pass two-actor/two-team/two-project negative matrices across CLI, web, MCP, search, code-index, workspace, and memory, then move to `done/`.

## Acceptance criteria

- **Decision contract:** Unknown versions/enums, oversized fields, missing exact IDs, expired/replayed/cross-actor/cross-project/digest-mismatched decisions deny closed.
- **Database & RLS:** An unauthorized actor reads zero rows from every document, file-index, embedding, PDF, structured-document, descendant, asset, and `files` code-index table (asserted per table, before and after pool reuse). Removing a policy causes the negative test to fail.
- **Workspace & memory:** Two-actor/two-project tests prove workspace list/open/search/runner I/O and ordinary memory recall expose only the authorized exact project and exclude legacy untagged memory; `include_all` and shared/global memory deny without separate Go authorization.
- **Audit & redaction:** Every denial emits a stable redacted audit reason without leaking hidden project or resource metadata.
