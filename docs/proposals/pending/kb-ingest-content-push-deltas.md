# KB ingest: content-push, default-tree indexing, and monotonic delta ordering

- **State:** pending
- **Author:** JBailes
- **Date:** 2026-07-17
- **Updated for current system:** 2026-12-11

## Problem

`aimee-kb` is designed to be stateless and horizontally scalable over PostgreSQL (`server-go/modules/postgres`), with no shared filesystem mount with `aimee-server` or end-user developer machines. While code indexing (`aimee index scan`) and `/v1/kb/docs/push` upload content bytes, `POST /v1/kb/build` (still active in `src/server/server_http_routes.c`) still accepts a filesystem path for document/tree ingestion. In split Server/KB deployments where the KB container does not mount the caller's workspace, path-based ingest cannot read the workspace and silently ingests zero files.

Furthermore, multi-user / multi-checkout ingestion of the same repository's default tree lacks:

- a canonical, checkout-independent project identity (causing duplicate projects or lost project-scoped memories across checkouts);
- a persisted per-project content manifest (`path -> {version, content_hash, chunk_hashes[]}`) for chunk-level incremental re-embedding; and
- monotonic ancestry-based delta ordering and tombstones so out-of-order pushes from multiple writers cannot regress newer state or resurrect deleted files.

## Invariant

**`aimee-kb` never reads a caller's filesystem.** Every ingest crosses the authenticated Server-to-KB `/v1` HTTP boundary as **bytes + metadata**, keyed by `(project_identity, item_path, item_version)`.

## Design rulings (roundtable-ratified)

### R1. Three-tier project identity (dedup key)

Resolved in priority order:

1. **Operator-assigned alias** (persisted in config/KB identity table);
2. **Normalized canonical remote URL** when exactly one remote exists (forks remain distinct projects; monorepo subtrees use `parent_identity + subtree_path`);
3. **Local-only repos:** `SHA-256(worktree_absolute_path, root_tree_SHA)` — explicitly non-dedupable across machines until an operator alias merges them.

Root-commit SHA is a version field, never project identity. Project-scoped memories and index rows key on this stable identity.

### R2. Monotonic ancestry-based generation (force-push safe)

- Per-project `generation` is derived strictly from git commit ancestry: commit `A` is newer than `B` iff `A` is a strict descendant of `B` in the ref graph. **Commit wall-clock timestamps are forbidden as ordering inputs** (display metadata only).
- Deltas whose base is not a strict descendant of the stored generation are rejected.
- Force-push/rebase requires an explicit operator action that advances `generation` to the forced tip and resets affected per-item watermarks so stale rows never survive a force-push.

### R3. Per-item watermarks with optional project high-water mark

- Per-item `(project_id, path)` watermark is the composite primary key and source of truth for item-level monotonicity.
- A per-project high-water mark may act as a fast-path rejection check only, never as a substitute for per-item monotonicity.

### R4. Persisted manifest as source of truth for deltas

- KB persists a per-project manifest (`path -> {version, content_hash, chunk_hashes[]}`) in PostgreSQL.
- A delta is the set-diff between the incoming tree manifest and the stored manifest by `content_hash`. Git `name-status` is at most a caller-side hint for which files to read.
- Uploaded standalone documents use the exact same seam as a one-item manifest carrying an explicit R1 project identity (or a tenant-scoped `uploads` project).

### R5. Tombstones and chunk-hash idempotent apply

- Deleting a path writes a tombstone `(project_id, path, version)` retained until project GC.
- A delete at version `V` is rejected if stored version `> V`; an upsert at `V` is rejected if a tombstone at `>= V` exists.
- Upserts replace (never append) chunks scoped to `(project_id, path)` via chunk-hash diff: unchanged chunks and same-version retries re-embed **zero** chunks.

### R6. Authenticated tenant and write-tier authorization

- All push endpoints authenticate the caller via the existing Server-to-KB mTLS/bearer + KB-signed write-tier grant boundary (`data` write tier for ingestion).
- Pushing to a project the authenticated tenant/principal is not authorized to write returns `403` (never `404`) and emits a content-free audit intent. Read paths enforce matching tenant/project scope.

## Ownership and Module Doctrine alignment

- **Client/Server push side:** Thin clients upload bytes to `aimee-server`; Server resolves default-tree metadata/ancestry locally (or via detached workspace runner) and pushes typed `/v1` payloads to `aimee-kb` over the authenticated Server-to-KB boundary.
- **KB ingest, manifest, and monotonicity policy:** New policy and state-machine logic (identity resolution, ancestry/watermark checks, manifest diffing, tombstone rules) belongs in Go (`server-go/modules/kb` and `server-go/modules/memory`), executing all PostgreSQL reads/writes through `server-go/modules/postgres`.
- **C HTTP surface:** `src/server/server_http_routes.c` and `src/kb/http/kb_http.c` remain thin `/v1` framing, auth, and route-retirement (`410 Gone` for path-based `kb.build`) adapters.

## Delivery slices

1. **DONE:** `/v1/kb/docs/push` route wired (`src/server/server_http_routes.c:2076`, PR #1484).
2. **S1 — Project identity, dedup, and dual-key migration:** Implement R1 identity resolver, alias mapping, and dual-key migration of legacy path-keyed rows (reads union old + new keys during deprecation window; hash-stable chunk reuse avoids full re-embed; rollback drops new keys).
3. **S2 — Content-push default-tree ingest + retire path-based `kb.build`:** Implement default-tree manifest push from Server to KB with R6 tenant/write-tier authorization, and retire `POST /v1/kb/build`'s filesystem `path` parameter to `410 Gone`.
4. **S3 — Delta engine, per-item watermarks, ancestry generation, tombstones:** Implement R2–R5 manifest set-diff, ancestry monotonicity, force-push reset, tombstones, and chunk-hash idempotent apply.
5. **S4 — Unified uploaded-document seam:** Route standalone uploaded documents through the same one-item manifest contract with explicit R1 project identity.

## Acceptance criteria

- A stateless `aimee-kb` container with **no workspace volume mount** indexes a repository end-to-end from pushed bytes, and passing a filesystem `path` to `POST /v1/kb/build` returns `410 Gone`.
- Indexing the same remote repo from two distinct checkouts resolves to one project identity; forks resolve to two distinct identities; project-scoped memories follow the stable project identity.
- Modifying one file in a tracked tree re-embeds only changed chunks; re-pushing the same version re-embeds zero chunks.
- Out-of-order two-writer test: applying a newer delta then an older delta for the same `(project_id, path)` is a no-op; explicit operator force-push advances generation and reindexes affected items.
- Deleting a file then replaying a stale upsert does not resurrect it; re-adding at a strictly newer version cleanly replaces chunks.
- Pushing to an unauthorized project returns `403` and writes no manifest, chunk, or embedding rows.
