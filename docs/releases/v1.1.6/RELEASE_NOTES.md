# Aimee 1.1.6

A patch release in the `1.1` series. It moves remote thin-client code indexing to a local
per-repository cache against the current working tree, restricts remote code indexing to each
repository's default branch, fixes server stability bugs observed under concurrent load, and
consumes the pinned `ouroboros-ring` connection, audit, and text-codec libraries.

## Upgrade

- No Compose or configuration change. Take the new images as for any patch release.
- No new database schema migrations. Stored data is kept; nothing is rewritten.
- Update thin clients too: local-first working-tree code indexing and the `--remote` escape hatch
  live in the CLI binary.

## Changes

- **Local-first code indexing against the current working tree.** When targeting a remote Server,
  `aimee index` (`scan`, `overview`, `list`, `find`, `callers`, `structure`, `span`,
  `blast-radius`, `deps`, `hybrid`, `investigate`) now maintains an incremental per-repository
  cache under `$XDG_CACHE_HOME/aimee/code-index/` (or `~/.cache/aimee/code-index/`), reflecting
  the exact files checked out or edited without network round-trips or Server timeout errors. Pass
  `--remote` or `--scope all` to query or upload against the remote Server.
- **Remote code index restricted to the default branch.** Both the thin client and the Server now
  reject linked git worktrees and non-default branches on remote code-index ingestion, preventing
  feature-branch checkouts from duplicating repositories in Server storage and memory.
- **GIN-indexed hybrid code queries.** Split lexical code search in `server_code_query` so
  full-text queries use the GIN index first and fall back to substring matching only when full-text
  search returns no rows.
- **Chunked embedding-reuse lookups.** `knownEmbeddings` now queries Postgres in bounded 48-file
  batches so responses stay below the 1 MiB module-bus wire limit instead of failing with
  `the result set exceeds what the wire carries`.
- **Bounded workspace runner I/O wait.** `rendezvous.take` now enforces a 90 s response timeout
  and clears `pending`/`inflight` state on timeout or cancellation, preventing a stalled runner
  from pinning an MCP turn for 600 s.
- **Typed error status for unknown config keys.** `POST /v1/config/get` now returns HTTP 404
  (`not_found`) instead of HTTP 502 for unknown keys.
- **Ouroboros ring consumption.** Consumes `ouroboros-ring` connection, audit WORM store, and text
  codec libraries across C and Go components (#3116, #3117, #3118).

## Unchanged

- Compose files, synthesis images, and embedder images are the same as 1.1.5.
- Server images remain `linux/amd64` only; thin clients are built for every platform.
