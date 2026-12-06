#ifndef DEC_AGENT_SOURCE_AUTHORITY_H
#define DEC_AGENT_SOURCE_AUTHORITY_H 1

#include "aimee.h"
#include "cJSON.h"

/* code_search over the local index of this thread's checkout (the delegate's
 * worktree, else the process's): a JSON array of hits, or NULL when the query
 * is about another project or there is no checkout, for the server's
 * default-branch index to answer. */
char *agent_source_code_search(const char *query, const char *project, int max_results);

/* Thread-local source-authority context for an in-process delegate run. Set by
 * delegate_run_ctx_enter; the code_search overlay reads it (TLS) instead of the
 * process-global AIMEE_DELEGATE_* env vars, which raced across concurrent
 * delegates. capture/restore preserve nesting on one thread. The env vars stay
 * the fallback for cross-process child clients. */
typedef struct
{
   int active;
   int authority;
   char root[MAX_PATH_LEN];
   char *paths; /* heap-owned; restore() frees the live value and adopts this */
} agent_source_authority_snapshot_t;

void agent_source_authority_tls_set(int authority, const char *worktree_root, const char *paths);
void agent_source_authority_tls_capture(agent_source_authority_snapshot_t *snap);
/* Checked handoff refuses allocation failure rather than widening source scope. */
int agent_source_authority_tls_capture_checked(agent_source_authority_snapshot_t *snap);
int agent_source_authority_snapshot_clone(const agent_source_authority_snapshot_t *source,
                                          agent_source_authority_snapshot_t *out);
void agent_source_authority_snapshot_destroy(agent_source_authority_snapshot_t *snap);
void agent_source_authority_tls_restore(agent_source_authority_snapshot_t *snap);

#endif /* DEC_AGENT_SOURCE_AUTHORITY_H */
