# Code graph route, storage, and orientation: residual work

- **State:** pending
- **Updated for current system:** 2026-12-11
- **Archived parent:** [`code-graph-architecture-surface.md`](../done/code-graph-architecture-surface.md)

## Delivered baseline

The code graph and retrieval stack (documented in [`docs/CODE_INTELLIGENCE.md`](../../CODE_INTELLIGENCE.md)) already deliver:

- stable project identities, generations, and local-first active-project scoping (`scope_required`, `stale_generation`);
- symbol, reference, call, import, cross-repository dependency, and git co-change indexing via `src/code_index/code_treesitter.c`, `src/code_index/code_collect.c`, and the native KB knowledge host under `src/modules/kb/c/` (backed by PostgreSQL through `server-go/modules/postgres`);
- persisted graph node/relation codes in `src/modules/kb/include/aimee/kb/graph_kinds.h` pinned by Go conformance tests in `server-go/modules/memory`;
- bounded task-conditioned ingress (`GET /v1/code/context`, `code_context_mode=on`), provenance/confidence/freshness edge metadata, and language-aware blast-radius queries.

## Remaining deliverables

1. **First-class route and storage node kinds.** Extend the canonical graph ontology (`server-go/modules/memory` and `src/modules/kb/include/aimee/kb/graph_kinds.h`) and KB PostgreSQL schema (`src/modules/kb/c/schema.sql`) with first-class `route` and `storage` node kinds plus `handles` (symbol → route) and read/write `touches` (symbol → storage) edges.
2. **Framework-idiom extraction with explicit blind-spot reporting.** Extract route and storage nodes during code indexing for the repository's supported framework idioms (starting with Aimee's own `/v1` route tables, Go HTTP/bus handlers, and PostgreSQL/SQL table references, plus representative web/ORM fixtures). Report unsupported or unparseable idioms as explicit coverage gaps rather than silent empty graphs.
3. **Compact repository orientation summary.** Produce a deterministic, bounded repository orientation artifact from the current project generation containing surface counts (routes, stores, modules), import cycles, dependency depth outliers, and architectural hotspots.
4. **Session-start bounded orientation injection.** Inject the compact orientation packet at session start through the existing Server ingress path (respecting `code_context_mode`, active-project scope, and token budgets) using indexed KB/Server code-graph evidence rather than live filesystem rescanning.
5. **Distance- and criticality-grouped architectural blast radius.** Group blast-radius impact across `handles` and `touches` edges by hop distance and surface criticality (e.g., public route / persistent store boundary vs. internal helper), preserving existing provenance, confidence, project, generation, and freshness fields.

## Ownership and Module Doctrine alignment

- **Graph ontology & conformance:** canonical enum definitions shared between Go `memory` (`server-go/modules/memory`) and `src/modules/kb/include/aimee/kb/graph_kinds.h`.
- **Storage & migrations:** PostgreSQL schema and queries execute solely through `server-go/modules/postgres` (no libpq in native hosts, no direct DB access from thin clients).
- **Ingress & policy:** session-start orientation budgeting, scope enforcement, and abstention decisions belong in Go (`server-go/`), consuming indexed data over the authenticated Server-to-KB `/v1` boundary (or Server's local private code index) with no silent cross-project widening.

## Acceptance criteria

- Deterministic fixture suites detect representative route and storage nodes (`handles` and read/write `touches` edges) and report unsupported framework idioms as explicit `coverage_gaps` rather than silent zero counts.
- Go/C ontology conformance tests pin the new node and edge codes between `server-go/modules/memory` and `src/modules/kb/include/aimee/kb/graph_kinds.h`.
- Session-start orientation injection returns a bounded, generation-pinned packet from indexed evidence with zero live filesystem scanning, and abstains cleanly when no active project or current generation exists.
- Blast-radius queries group impacted routes and storage surfaces by distance and criticality while preserving active-project-first ordering and `stale_generation` / `scope_required` invariants.
