/* code_local_index.h: the local code index of a working tree.
 *
 * Two code indexes serve two purposes. The server's index lives in memory
 * (aims-db), holds each project's default branch only, and exists so memories
 * can link to code. This one serves execution: an agent working in a checkout
 * asks about the code as it is there, on whatever branch, with uncommitted and
 * untracked edits. It is never shared and never sent anywhere.
 *
 * Files are listed with git (honouring .gitignore, including untracked files)
 * or, outside git, by walking the tree. A refresh stats every listed file and
 * re-reads only those whose size, mtime or inode changed, so a query costs a
 * listing and a stat per file, not a read. Each file is parsed with tree-sitter
 * where a grammar is compiled in (the hand-rolled extractors otherwise) into
 * definitions with spans, calls and imports, and tokenized for full-text search
 * ranked by BM25. There are no vectors: semantic questions go to memory.
 *
 * The index is one binary file per checkout under the user's cache directory
 * ($XDG_CACHE_HOME or ~/.cache)/aimee/code-index/, replaced atomically.
 *
 * Every query result is a cJSON object the caller owns, carrying "mode":"local",
 * "project" and "root". POSIX only: elsewhere code_local_index_open fails and
 * callers say the local index is unavailable. */
#ifndef AIMEE_CODE_LOCAL_INDEX_H
#define AIMEE_CODE_LOCAL_INDEX_H 1

#include "cJSON.h"
#include <stddef.h>

typedef struct code_local_index code_local_index_t;

/* The checkout containing `hint` (a path; NULL or "" for the current
 * directory): the nearest ancestor holding .git (a file for a linked worktree),
 * else `hint` itself. Fills `out` with an absolute path. Returns 0, or -1 when
 * the path cannot be resolved. */
int code_local_index_root(const char *hint, char *out, size_t cap);

/* Bring the index of the checkout at `root` (as code_local_index_root returns
 * it) up to date with the working tree and load it. `force` re-parses every
 * file. Returns NULL with a reason in `err` on failure. */
code_local_index_t *code_local_index_open(const char *root, int force, char *err, size_t err_cap);
void code_local_index_close(code_local_index_t *index);

const char *code_local_index_project(const code_local_index_t *index);
const char *code_local_index_root_path(const code_local_index_t *index);

/* Repository-relative form of `file`: absolute paths under the root and paths
 * relative to the current directory are both accepted. */
void code_local_index_relative(const code_local_index_t *index, const char *file, char *out,
                               size_t cap);

/* {files, parsed, reused, removed, definitions, calls, terms, cache}. */
cJSON *code_local_index_stats(const code_local_index_t *index);

/* Definitions named `identifier`: exact (case-insensitive) matches, or, when
 * there are none, definitions whose name contains it. {hits:[{file_path, line,
 * line_end, kind, name}]}. */
cJSON *code_local_index_find(const code_local_index_t *index, const char *identifier, int max);

/* Call sites of `symbol` ({hits:[{file_path, caller, line}]}), or with
 * `callees` set, the calls made inside `symbol` ({hits:[{file_path, callee,
 * line}]}). */
cJSON *code_local_index_calls(const code_local_index_t *index, const char *symbol, int callees,
                              int max);

/* One file's definitions, imports and calls: {file_path, found, definitions,
 * imports, calls}. */
cJSON *code_local_index_structure(const code_local_index_t *index, const char *file);

/* Files `file` depends on and files that depend on it, through imports of its
 * module identity and calls of symbols it defines: {file, found, dependencies,
 * dependents}. */
cJSON *code_local_index_blast_radius(const code_local_index_t *index, const char *file, int max);

/* Ranked search: BM25 over file contents, with boosts for definitions and paths
 * that match. {query, hits:[{file_path, line, score, symbol?, snippet}]}. */
cJSON *code_local_index_search(const code_local_index_t *index, const char *query, int max);

/* Lines `start`..`end` of a file in the checkout (at most `max_lines`):
 * {file_path, line_start, line_end, content}. Read from disk, so always current. */
cJSON *code_local_index_span(const code_local_index_t *index, const char *file, int start, int end,
                             int max_lines);

#endif /* AIMEE_CODE_LOCAL_INDEX_H */
