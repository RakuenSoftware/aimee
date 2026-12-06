/* code_extractors.h: DB-free language extractor types and entry points shared
 * between the server-side code indexer and the thin CLI's local code index. */
#ifndef AIMEE_CODE_EXTRACTORS_H
#define AIMEE_CODE_EXTRACTORS_H 1

#include <stddef.h>

typedef struct
{
   char name[128];
   char kind[32];
   int line;     /* 1-based definition (start) line */
   int line_end; /* 1-based last line of the symbol body (>= line; 0 if unknown) */
} definition_t;

typedef struct
{
   char caller[128]; /* calling function name (empty if at file scope) */
   char callee[128]; /* called function/method name */
   int line;
} call_ref_t;

int extract_definitions(const char *ext, const char *content, definition_t *out, int max);
int extract_calls(const char *ext, const char *content, call_ref_t *out, int max);
int extract_imports_sys(const char *ext, const char *content, char **out, int *sys, int max);
int code_path_import_identity(const char *path, char *out, size_t out_cap);
int code_import_identity(const char *importer_path, const char *raw_import, char *out,
                         size_t out_cap);

/* 1 when a hand-rolled extractor handles extension `ext` (".c", ".py", ...). */
int index_has_extractor(const char *ext);
/* 1 when a tree-sitter grammar for `ext` is compiled in (code_treesitter.h). */
int code_treesitter_available(const char *ext);
#endif /* AIMEE_CODE_EXTRACTORS_H */
