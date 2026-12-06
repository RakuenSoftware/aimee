# Aimee 1.2.0

This release opens the `1.2` series. `AIMEE_VERSION_SERIES` is `1.2`, and with no `v1.2.*` tag
yet the release process resolves the version as 1.2.0. It is a minor release, not a patch,
because the code index moves out of Aimee's PostgreSQL and into memory, and 1.1 installations are
not upgraded in place.

## Install

- **1.2.0 is a clean install.** Remove the 1.1 installation, its volumes included, and install
  1.2.0 fresh. Nothing is migrated: the code-index tables and migrations 58 to 60 are gone, and no
  migration carries 1.1 code-index or memory data forward.
- **New Compose service `aimee-vectors`** (Qdrant, `qdrant/qdrant:v1.19.2` by default, overridable
  with `AIMEE_QDRANT_IMAGE`) with its own `aimee-vectors` volume, on the private store network, in
  both the Server and KB stacks. The application reaches it at `AIMEE_QDRANT_URL`. aims-db projects
  every memory record's vectors into it, code included.
- `AIMEE_CODE_INDEX_SOURCE` is removed. A repository is indexed from its default branch only.

## Code is memory

- **The Server's code index lives in memory (#3137).** `/v1/code/*` requests go over the ring to the
  memory module, which keeps each project's default-branch source as records in aims-db, in that
  project's scope, beside the memories that link to it. aims-db indexes it for text and vector
  retrieval. Aimee's PostgreSQL holds no code and no code vectors.
- **Default branches only (#3137).** A repository with no resolvable default branch (a fresh
  `git init`, a detached checkout) is not indexed, and the collector says why. A directory outside
  git is still walked.
- **Cloned repositories are indexed through memory (#3137).** A workspace clone wakes the Server's
  workspace scan instead of writing PostgreSQL code tables, so it is searchable at once.
- **Retained history (#3137).** Each publish revises a file's record, so superseded source stays in
  memory. The new `index.history` command (`POST /v1/index/history`) lists a file's retained
  revisions with their source digests, never the source itself.
- **Project list (#3137).** `index list` and `index overview` ask memory, project by project, which
  projects are indexed. If memory does not answer for one, the request fails instead of returning a
  partial list.

## A local index of the checkout you work in

- **The thin client indexes its own checkout (#3137).** Work happens on other branches, with
  uncommitted and untracked edits, which memory's default-branch index does not hold. `aimee index`,
  the client's MCP code tools and a delegate's `code_search` and `find_symbol` answer from a local
  index of the checkout they run in: a delegate's worktree, otherwise the current directory's.
- It lists files with git (honouring `.gitignore`, untracked files included), parses them with
  tree-sitter, searches them with BM25, and re-parses only files whose size, mtime or inode changed.
  It has no vectors and nothing in it leaves the machine; it is kept under
  `~/.cache/aimee/code-index/`.
- `--scope all`, `--remote`, questions about another project and the graph analytics still go to
  the Server. Semantic questions go to memory (`search_memory`).
- **Tree-sitter everywhere (#3137).** The thin client and Server now link the tree-sitter grammars
  the KB already used, on every client platform. `AIMEE_TREESITTER=0` opts out at build time.

## Fixes

- **Delegates no longer stall on code search (#3137).** On 1.1.9 a delegate's code search compared
  the prompt against every stored file embedding by brute force and timed out after 60 seconds.
  The local index answers it now.

## Limits

- Under a Server user's grant, memory does not yet build code vectors, and code search answers from
  its text lane, reporting `dense_state: "unavailable"`. Text and call-graph retrieval are
  unaffected.

## Unchanged

- Synthesis and embedder images are the same as 1.1.9.
- Server images remain `linux/amd64` only; thin clients are built for every platform.
