# Code Index (`src/code_index/`)

Self-contained in-repo C module implementing tree-sitter AST extraction, symbol and outline collection, co-change analysis, and local repository indexing shared by `aimee-cli`, `aimee-server`, and `aimee-kb`.

## Layout
- `code_treesitter.c`: tree-sitter grammar driver and query execution
- `extractors.c`, `extractors_extra.c`, `extractors_new_langs.c`: language-specific symbol, import, and call extractors
- `code_collect.c`, `code_match.c`, `cochange.c`: workspace file discovery, matching, and git co-change signals
- `code_local_index.c`, `code_local_tools.c`: local SQLite index and tool handlers
