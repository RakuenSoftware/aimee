/* harness_memory_common.h: shared primitives for the harness-memory feature
 * (central agent-memory interception). Pure helpers with no DB or server deps,
 * consumed by the DB1 store (P1), the server routes/codec (P2), the
 * interception module (P3) and session-start reconcile (P4). See
 * docs/proposals/pending/central-agent-memory-interception.{md,plan.md}.
 */
#ifndef DEC_HARNESS_MEMORY_COMMON_H
#define DEC_HARNESS_MEMORY_COMMON_H 1

#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define HMEM_HASH_HEX_LEN 65 /* 64 hex chars + NUL */

   /* Raw SHA-256 of arbitrary bytes as 64 lowercase hex + NUL into out (>=65).
    * Self-contained (no OpenSSL link); portable to the Windows build. */
   void hmem_sha256_hex(const void *data, size_t len, char out[HMEM_HASH_HEX_LEN]);

   /* Resolve project identity for a working directory.
    *  - root_out: canonical filesystem root for ALL fs ops (path validation,
    *    rematerialize, hydrate). = git worktree toplevel of cwd, else
    *    realpath(cwd). Per-worktree (each worktree has its own toplevel).
    *  - id_out: stable DB key + log-correlation id (the `project` column).
    *    = $AIMEE_PROJECT_ID when set, else root_out. A path-shaped
    *    ($AIMEE_PROJECT_ID starting with '/') id must be an ancestor of
    *    realpath(cwd) or the call refuses.
    * Returns 0 on success, -1 if no root resolves (hard refuse — never bucket
    * on "") or an ancestor check fails. Either out pointer may be NULL. */
   int hmem_resolve_project(const char *cwd, char *id_out, size_t id_cap, char *root_out,
                            size_t root_cap);

/* Size of the project-key buffers throughout the harness-memory paths; the
 * validator and every consumer size against this so they stay in lockstep. */
#define HMEM_PROJECT_KEY_MAX 256

/* Max length of a memory "name" (the .md basename / interception key). Retained
 * here (the interception classifier + server seam size against it) after the
 * legacy harness_memory mirror table that originally defined it was retired. */
#define HMEM_NAME_LEN 256

#ifdef __cplusplus
}
#endif

#endif /* DEC_HARNESS_MEMORY_COMMON_H */
