/* code_local_index_internal.h: shared structs and helpers between
 * code_local_index.c (build/cache) and code_local_index_query.c (queries). */
#ifndef AIMEE_CODE_LOCAL_INDEX_INTERNAL_H
#define AIMEE_CODE_LOCAL_INDEX_INTERNAL_H 1

#include "code_local_index.h"

#include <stddef.h>
#include <stdint.h>

#ifdef AIMEE_POSIX
#include <limits.h>

typedef struct
{
   char **strings;
   uint32_t count, cap;
   uint32_t *slots; /* open addressing: id + 1, 0 = empty */
   uint32_t slot_cap;
} lci_strings_t;

typedef struct
{
   uint32_t name, kind;
   int32_t line, line_end;
} lci_def_t;

typedef struct
{
   uint32_t caller, callee;
   int32_t line;
} lci_call_t;

typedef struct
{
   uint32_t term, tf;
   int32_t first_line;
} lci_post_t;

typedef struct
{
   uint32_t path, module;
   int64_t mtime_ns, size;
   uint64_t inode;
   uint32_t length; /* tokens, for BM25 */
   uint32_t ndefs, ncalls, nimports, nposts;
   lci_def_t *defs;
   lci_call_t *calls;
   uint32_t *imports;
   lci_post_t *posts; /* sorted by term */
} lci_file_t;

struct code_local_index
{
   char root[PATH_MAX];
   char project[256];
   char cache[PATH_MAX];
   lci_strings_t strings;
   lci_file_t *files;
   uint32_t nfiles, cap;
   double avg_length;
   int parsed, reused, removed;
};

typedef void (*lci_token_fn)(const char *token, size_t n, int line, void *ctx);

uint32_t lci_strings_find(const lci_strings_t *t, const char *s, size_t n);
const char *lci_str_of(const code_local_index_t *x, uint32_t id);
void lci_tokenize(const char *text, lci_token_fn fn, void *ctx);

#endif /* AIMEE_POSIX */

#endif /* AIMEE_CODE_LOCAL_INDEX_INTERNAL_H */
