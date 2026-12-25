# Proposal: Language coverage for code intelligence: reach the grammars we already ship, then extend

- **State:** pending
- **Author:** JBailes
- **Date:** 2026-07-29
- **Updated for current system:** 2026-12-11
- **Charter roles:** Execute (collector/extractor extension), Persist (index and symbol records for new languages), Review (per-language acceptance evidence before a grammar is declared supported).

## Problem and boundary

Aimee's code intelligence still classifies source files by extension in two separate, hand-maintained places that disagree with each other:

- `src/code_index/code_treesitter.c` compiles and maps **23 tree-sitter grammars** across 44 extensions (`c`, `cpp`, `c_sharp`, `python`, `go`, `javascript`, `typescript`, `tsx`, `rust`, `java`, `ruby`, `php`, `lua`, `bash`, `swift`, `kotlin`, `dart`, `css`, `scala`, `groovy`, `objc`, `elixir`, `powershell`).
- `src/code_index/code_collect.c` (`code_ext_ok`) collects only **27 extensions**, despite its comment claiming the collector and extractor extend "in lockstep".

**Nine compiled grammars remain completely unreachable from `aimee index scan`.** Twenty extensions that `src/code_index/code_treesitter.c` already parses are still excluded by `src/code_index/code_collect.c`:

```text
.cjs .cs .css .cts .dart .ex .exs .gradle .groovy .kts
.lua .mjs .mm .mts .php .ps1 .psm1 .sc .scala .zsh
```

Every extension of `CSHARP`, `CSS`, `DART`, `ELIXIR`, `GROOVY`, `LUA`, `PHP`, `POWERSHELL`, and `SCALA` is in that list, so those nine compiled grammars cannot return a single symbol from `aimee index find`. In addition, `.hxx` is collected by `src/code_index/code_collect.c` (and handled by `src/modules/kb/support/extractor_primitives.c`) but has no entry in `src/code_index/code_treesitter.c`.

Beyond the collector/extractor mismatch, Aimee has no symbol extraction for build/configuration artifacts (`cmake`, `make`, `dockerfile`, `yaml`, `toml`, `json`, `markdown` — some are collected as build manifests for content/edges only) or for the remaining 19 languages in the 48-stream encoder corpus contract (`haskell`, `zig`, `erlang`, `ocaml`, `fortran`, `julia`, `r`, `perl`, `solidity`, `sql`, `html`, `clojure`, `fsharp`, `vue`, `svelte`, `hcl`, `nix`, `protobuf`, `graphql`).

**Boundary.** This proposal covers file classification, collection, capability reporting, and symbol extraction. It does not change retrieval ranking, the code-graph contract, or the encoder corpus mix.

## Decision

Deliver in three bounded slices, ordered so the zero-dependency fix lands first:

### S1. Unify extension classification and reach all 23 compiled grammars

Replace the two hand-maintained extension lists in `src/code_index/code_collect.c` and `src/code_index/code_treesitter.c` with a **single canonical language/extension table** shared by the collector, extractor, and the running KB capability endpoint (see [`docs/CODE_INTELLIGENCE.md`](../../CODE_INTELLIGENCE.md)). Add the missing `.hxx` extractor entry. This slice adds no new grammar, no new dependency, and no binary growth, while immediately restoring nine already-compiled languages including C#, PHP, Lua, Dart, Elixir, Scala, Groovy, PowerShell, and CSS.

### S2. First-class build and configuration symbols

Add filename- and extension-based classification and structural symbol extraction for `cmake` (`CMakeLists.txt`, `*.cmake`), `make` (`src/Makefile`, `*.mk`), `dockerfile` (`Dockerfile*`, `Containerfile`), `yaml`, `toml`, and `json`. Extraction operates at the target/service/key/anchor level (e.g., CMake `add_library`/`add_executable`, Compose service names, Makefile targets, Dockerfile stages) so Aimee's own build and deployment surfaces are searchable via `aimee index find`.

### S3. Remaining languages by evidenced demand

Add grammars and verified query sets for the remaining 19 languages (`haskell`, `zig`, `erlang`, `ocaml`, `fortran`, `julia`, `r`, `perl`, `solidity`, `sql`, `html`, `clojure`, `fsharp`, `vue`, `svelte`, `hcl`, `nix`, `protobuf`, `graphql`) in measured demand order (encoder corpus unique-token volume + indexed repository file counts), not as one unbudgeted batch. Each addition must state its compiled binary size delta before merging.

## Non-goals

- Declaring a language supported merely because a grammar links; every language must extract asserted symbols from a fixture.
- Supporting MATLAB (`.m` remains Objective-C).
- Indexing vendored, minified, or generated files (lockfiles and generated trees stay excluded by name before size caps).
- Retiring any currently supported language.

## Ownership and Module Doctrine alignment

- The shared extension-to-language table is the single source of truth consumed by the thin-client collector (`src/code_index/code_collect.c`), the tree-sitter extractor (`src/code_index/code_treesitter.c`), and the KB capability endpoint (`/v1/capabilities`).
- Remote thin clients continue uploading bytes only; neither Server nor KB scans a client filesystem path.
- Persisted symbol/graph writes continue crossing `server-go/modules/postgres` through the KB/Server storage owners without adding direct DB access.

## Failure model

- **Silent misclassification:** Ambiguous extensions (`.m`, `.t`, `.sc`, `.fs`) have an explicit recorded owner in the unified table and a negative test proving the loser is not silently misclassified.
- **Generated-file flooding:** Lockfiles (`package-lock.json`, `Cargo.lock`, etc.) and minified bundles are excluded by name before size filtering.
- **Grammar/query drift:** Every supported language has a fixture asserting non-zero extracted symbols so an upstream grammar bump cannot silently emit empty results.
- **Binary size growth:** S3 tracks per-grammar binary delta against an explicit size budget.

## Compatibility and migration

Existing PostgreSQL code indexes remain schema-compatible. Repositories indexed prior to S1/S2 will not contain newly collected extensions until re-indexed (`aimee index scan --force`); release notes must include a re-index note.

## Acceptance criteria

- **Mechanical (S1):** A single shared table drives `src/code_index/code_collect.c`, `src/code_index/code_treesitter.c`, and the KB capability list; `src/tests/test_code_collect.c` and `src/tests/test_code_treesitter.c` assert zero divergence between collected code extensions and compiled extractors (including `.hxx`).
- **Mechanical (per language):** Every newly reachable (S1) or added (S2/S3) language has a fixture asserting non-zero expected symbol extraction, plus explicit tests for ambiguous extensions and lockfile/generated-file exclusion.
- **Integration (S1):** Indexing fixture repositories containing `.cs`, `.php`, `.lua`, and `.ps1` files via `aimee index scan` returns expected symbols from `aimee index find`.
- **Integration (S2):** Indexing Aimee's own repository allows `aimee index find` to locate CMake targets and `compose.yaml` service names.
- **Size accounting (S3):** Each S3 grammar PR reports compiled binary size delta against a declared budget.
