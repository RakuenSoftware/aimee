# Proposal: Row-level security for the memory data plane

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Author:** JBailes
- **Charter roles:** Constrain-Verify / Enforce, Gate-Promote

## Current state (verified against `src/modules/kb/c/schema.sql` and `server-go/modules/memory/`)

The memory data plane has moved substantially beyond the original draft (which described zero RLS and retired C `db2_*` callers):

- **Pure-Go ownership:** The native DB2 process and C memory engine are retired. Both Server (`store=user`, `user_memories`) and KB (`store=kb`, `memories`) run the pure-Go `memory` module (`server-go/modules/memory/`), which reaches PostgreSQL exclusively through the Go `postgres` module (`server-go/modules/postgres/`) over the event bus. Restricted-role replay is exercised by `server-go/modules/memory/runtime_role_test.go` and the `postgres-knowledge-replay` CI job.
- **Partial RLS is now enabled on 12 memory tables:** `src/modules/kb/c/schema.sql` already defines `memory_row_scope_visible(scope_type, scope_value)` and enables `ROW LEVEL SECURITY` with policies on `memories`, `memory_scopes`, `memory_rejection_tombstones`, `memory_embedding_versions`, `memory_assertion_embedding_versions`, `memory_collection_generations`, `memory_invalidation_outbox`, `memory_projection_generations`, `memory_mutation_receipts`, `memory_correction_proposals`, `memory_evidence_recovery`, and `memory_hygiene_runs`.

However, **three real security gaps remain** before the memory data plane matches the control-plane RLS standard (`kb_team`, `kb_project`, `kb_team_membership`, `kb_project_membership`, `kb_admin_grant`):

1. **No `FORCE ROW LEVEL SECURITY` on memory tables:** The 12 memory tables use `ENABLE ROW LEVEL SECURITY` without `FORCE ROW LEVEL SECURITY`, unlike the five `kb_*` control-plane tables.
2. **20+ content-bearing `memory_*` tables still have no RLS at all:** Including `memory_episodes`, `memory_chunks`, `memory_units`, `memory_unit_edges`, `memory_entities`, `memory_aliases`, `memory_relations`, `memory_summaries`, `memory_links`, `memory_provenance`, `memory_lineage`, `memory_conflicts`, `memory_fact_actors`, `memory_event_frames`, `memory_temporal_refs`, `memory_scene_members`, and `memory_workspaces`. Any bug or mis-written JOIN touching these tables has no database-layer isolation backstop.
3. **Scope GUCs vs. authenticated tenancy identity:** `memory_row_scope_visible` predicates on `aimee.memory_scope_type`, `aimee.memory_workspace`, `aimee.memory_project`, and `aimee.memory_scope_all` (content organization), rather than binding workspaces/projects to authenticated principals/teams (`aimee.principal`, `aimee.team`, `kb_project_membership`). `workspace` and `project` labels in memory tables are not yet structurally bound to the tenancy control plane.

## Design and ownership

Under the Module Doctrine, **Go `execution-policy` / `workspace`** own authorization and verified principal/team/workspace resolution, **Go `memory`** sets the admitted scope and tenancy context per request, and **Go `postgres`** applies session GUCs (`SET LOCAL`) inside each transaction. PostgreSQL RLS is a mechanical fail-closed backstop, never the primary authorization owner (see `REJECTION_AUDIT_2026-08-15.md` and `per-user-content-scope-visibility.md`).

### Tenancy binding recommendation

Bind `workspace` / `project` memory scopes to the existing tenancy control plane (`kb_project` / `kb_team` / `kb_project_membership`) via an explicit mapping table (preferred over backfilling an invented `owner` column onto historical rows):

- Workspace/project-scoped memory rows are visible only when the session's authenticated `aimee.principal` / `aimee.team` holds membership in the mapped project/team (or explicitly admitted global `_global` / shared `_shared` rules apply).
- Define an explicit fail-closed rule for unmapped/workspace-less rows (deny by default for non-global rows; never silently promote to `_global`).
- Server's personal `user_memories` remains physically isolated in Server PostgreSQL (separate database and deployment role) and never shares tables with KB `memories`.

### Sequenced implementation

1. **Finalize and record the tenancy binding:** Decide team vs. principal ownership for `workspace`/`project` scopes and the fail-closed rule for unmapped rows, aligned with `per-user-content-scope-visibility.md`.
2. **Add the mapping schema and thread tenant GUCs through Go `postgres` / `memory`:** Ensure every `server-go/modules/memory/` transaction executed through `server-go/modules/postgres/` sets both scope and authenticated tenant GUCs (`aimee.principal`, `aimee.team`, `aimee.memory_*`) with zero unscoped runtime paths.
3. **Cover all remaining content-bearing `memory_*` tables:** Add FK-derived or direct RLS policies to every content-bearing `memory_*` table (including `memory_episodes`, `memory_chunks`, `memory_units`, `memory_unit_edges`, `memory_entities`, `memory_relations`, `memory_summaries`, `memory_links`, `memory_provenance`, `memory_lineage`, `memory_conflicts`, `memory_fact_actors`, `memory_event_frames`, `memory_temporal_refs`), explicitly documenting true singleton/metadata exemptions (`memory_active_embedder`, `memory_embedder_versions`, `memory_relation_schema`, `memory_health`, `memory_reembed_progress`).
4. **Upgrade all covered memory tables to `FORCE ROW LEVEL SECURITY`:** Verify zero regressions across `runtime_role_test.go`, `postgres-knowledge-replay`, and maintenance/curator jobs (which use explicit maintenance context GUCs).
5. **Extend the hard CI RLS gate:** Add memory-table cross-tenant isolation and unset-GUC fail-closed assertions to `scripts/run-p1-rls-gate.sh` and `scripts/p1_rls_isolation_test.sql` (plus an automated schema check that fails if any newly added `memory_*` table lacks either `FORCE ROW LEVEL SECURITY` or an explicit allowlisted metadata exemption).

## Acceptance criteria

- Every content-bearing `memories` and `memory_*` table in `src/modules/kb/c/schema.sql` has `ENABLE` + `FORCE ROW LEVEL SECURITY` and a fail-closed policy verified against the restricted runtime role (`NOBYPASSRLS`).
- An unset tenant/scope GUC returns zero non-global rows across all covered memory tables.
- Cross-tenant reads and writes across `memories`, `memory_episodes`, `memory_units`, `memory_embedding_versions`, `memory_relations`, `memory_lineage`, and `memory_provenance` are blocked at the PostgreSQL layer in `scripts/run-p1-rls-gate.sh` and `server-go/modules/memory/runtime_role_test.go`.
- A schema guard in `make lint` / CI fails if a new `memory_*` table is added without `FORCE ROW LEVEL SECURITY` or an explicit non-content exemption.
