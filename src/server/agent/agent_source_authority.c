#include "aimee.h"
#include <aimee/tools/agent_tools.h>
#include "agent_source_authority.h"
#include "kb_client.h"
#include "platform_process.h"
#include "util.h"
#include "cJSON.h"
#include "code_local_index.h"
#include <ctype.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/* Per-delegate source-authority context.
 *
 * This was previously read from process-global env vars (AIMEE_DELEGATE_*),
 * which raced once delegates began running concurrently on detached threads
 * (on-demand execution): a delegate's code_search overlay would resolve its
 * staleness/freshness checks against ANOTHER concurrently-running delegate's
 * worktree root, producing wrong annotations that varied with thread timing.
 *
 * The authoritative source for an in-process delegate run is now thread-local,
 * installed by delegate_run_ctx_enter (see server_compute.c). The env vars
 * remain the fallback for cross-process child clients (cmd_index, the
 * aimee-client shell-out), which inherit them and have their own single-
 * threaded environment. tl_sa_active distinguishes "this thread is running a
 * delegate" (read TLS) from "not in a delegate" (read env / no-op). */
static __thread int tl_sa_active = 0;
static __thread int tl_sa_authority = 0;
static __thread char tl_sa_root[MAX_PATH_LEN] = {0};
static __thread char *tl_sa_paths = NULL; /* heap, newline-joined; may be NULL */

void agent_source_authority_tls_set(int authority, const char *worktree_root, const char *paths)
{
   tl_sa_active = 1;
   tl_sa_authority = authority ? 1 : 0;
   snprintf(tl_sa_root, sizeof(tl_sa_root), "%s", worktree_root ? worktree_root : "");
   free(tl_sa_paths);
   tl_sa_paths = (paths && paths[0]) ? strdup(paths) : NULL;
}

int agent_source_authority_snapshot_clone(const agent_source_authority_snapshot_t *source,
                                          agent_source_authority_snapshot_t *out)
{
   if (!source || !out || source == out)
      return -1;
   memset(out, 0, sizeof *out);
   char *paths = source->paths ? strdup(source->paths) : NULL;
   if (source->paths && !paths)
      return -1;
   *out = *source;
   out->paths = paths;
   return 0;
}
void agent_source_authority_snapshot_destroy(agent_source_authority_snapshot_t *snap)
{
   if (!snap)
      return;
   free(snap->paths);
   memset(snap, 0, sizeof *snap);
}
int agent_source_authority_tls_capture_checked(agent_source_authority_snapshot_t *snap)
{
   agent_source_authority_snapshot_t current = {
       .active = tl_sa_active, .authority = tl_sa_authority, .paths = tl_sa_paths};
   memcpy(current.root, tl_sa_root, sizeof current.root);
   return agent_source_authority_snapshot_clone(&current, snap);
}
void agent_source_authority_tls_capture(agent_source_authority_snapshot_t *snap)
{
   if (snap && agent_source_authority_tls_capture_checked(snap))
   {
      /* Legacy bookmarks cannot report OOM. Preserve a conservative explicit
       * scope instead of re-enabling the process-global fallback on restore. */
      memset(snap, 0, sizeof *snap);
      snap->active = 1;
   }
}

void agent_source_authority_tls_restore(agent_source_authority_snapshot_t *snap)
{
   if (!snap)
      return;
   tl_sa_active = snap->active;
   tl_sa_authority = snap->authority;
   snprintf(tl_sa_root, sizeof(tl_sa_root), "%s", snap->root);
   free(tl_sa_paths);
   tl_sa_paths = snap->paths; /* transfer ownership */
   snap->paths = NULL;
}

static const char *source_authority_root(void)
{
   if (tl_sa_active)
      return tl_sa_root[0] ? tl_sa_root : NULL;
   const char *root = getenv("AIMEE_DELEGATE_WORKTREE_ROOT");
   return root && root[0] ? root : NULL;
}

/* The checkout this thread's code questions are about: the delegate's worktree
 * when it has one, else the checkout of the directory this thread's tools run
 * in (a session's working directory, set with run_cmd_set_cwd), else the
 * process's own. Empty when none is a checkout; the caller then has only the
 * server's default-branch index. */
static int code_root(char *out, size_t cap)
{
   /* A delegate's worktree is its checkout as named: never widened to an
    * enclosing repository, which would answer from code outside it. */
   const char *root = source_authority_root();
   if (root && root[0])
   {
      char resolved[MAX_PATH_LEN];
      if (!realpath(root, resolved) || strlen(resolved) >= cap)
         return -1;
      memcpy(out, resolved, strlen(resolved) + 1);
      return 0;
   }
   char cwd[MAX_PATH_LEN];
   const char *dir = run_cmd_get_cwd();
   if (!dir || !dir[0])
      dir = getcwd(cwd, sizeof(cwd));
   if (!dir || code_local_index_root(dir, out, cap) != 0)
      return -1;
   char git[MAX_PATH_LEN + 8];
   struct stat st;
   snprintf(git, sizeof(git), "%s/.git", out);
   return lstat(git, &st) == 0 ? 0 : -1;
}

/* The local index for a question about `project` (NULL: this checkout), or
 * NULL when it is about another repository or there is no checkout. */
static code_local_index_t *open_local(const char *project)
{
   char root[MAX_PATH_LEN];
   if (code_root(root, sizeof(root)) != 0)
      return NULL;
   char err[256];
   code_local_index_t *x = code_local_index_open(root, 0, err, sizeof(err));
   if (!x || !project || !project[0])
      return x;
   const char *base = strrchr(root, '/');
   base = base ? base + 1 : root;
   const char *tail = strrchr(project, '/');
   if (strcmp(project, code_local_index_project(x)) == 0 || strcmp(project, base) == 0 ||
       (tail && strcmp(tail + 1, base) == 0))
      return x;
   code_local_index_close(x);
   return NULL;
}

char *agent_source_code_search(const char *query, const char *project, int max_results)
{
   code_local_index_t *x = open_local(project);
   if (!x)
      return NULL;
   cJSON *r = code_local_index_search(x, query, max_results);
   cJSON *arr = cJSON_CreateArray();
   const cJSON *h = NULL;
   cJSON_ArrayForEach(h, cJSON_GetObjectItemCaseSensitive(r, "hits"))
   {
      cJSON *o = cJSON_CreateObject();
      cJSON_AddStringToObject(o, "project", code_local_index_project(x));
      cJSON_AddItemToObject(o, "file",
                            cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(h, "file_path"), 1));
      cJSON_AddItemToObject(o, "line",
                            cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(h, "line"), 1));
      const cJSON *sym = cJSON_GetObjectItemCaseSensitive(h, "symbol");
      if (sym)
         cJSON_AddItemToObject(o, "symbol", cJSON_Duplicate(sym, 1));
      cJSON_AddItemToObject(o, "snippet",
                            cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(h, "snippet"), 1));
      cJSON_AddItemToObject(o, "rank",
                            cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(h, "score"), 1));
      cJSON_AddStringToObject(o, "source", "local");
      cJSON_AddItemToArray(arr, o);
   }
   cJSON_Delete(r);
   code_local_index_close(x);
   char *json = cJSON_PrintUnformatted(arr);
   cJSON_Delete(arr);
   return json ? json : safe_strdup("[]");
}

char *tool_find_symbol(const char *identifier)
{
   if (!identifier || !identifier[0])
      return safe_strdup("error: missing identifier");

   char buf[8192];
   int pos = 0;
   code_local_index_t *x = open_local(NULL);
   if (x)
   {
      cJSON *r = code_local_index_find(x, identifier, 20);
      const cJSON *hits = cJSON_GetObjectItemCaseSensitive(r, "hits");
      if (cJSON_GetArraySize(hits) == 0)
         pos += snprintf(buf + pos, sizeof(buf) - pos, "No symbol found for '%s'", identifier);
      else
         pos += snprintf(buf + pos, sizeof(buf) - pos, "Definitions of '%s' in %s:\n\n", identifier,
                         code_local_index_root_path(x));
      const cJSON *h = NULL;
      cJSON_ArrayForEach(h, hits)
      {
         if (pos >= (int)sizeof(buf) - 512)
            break;
         const char *path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "file_path"));
         const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "kind"));
         const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "name"));
         pos += snprintf(buf + pos, sizeof(buf) - pos, "- %s:%d-%d [%s] %s\n", path ? path : "",
                         (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(h, "line")),
                         (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(h, "line_end")),
                         kind ? kind : "", name ? name : "");
      }
      cJSON_Delete(r);
      code_local_index_close(x);
      return safe_strdup(buf);
   }

   /* No checkout: the server's index, which holds default branches. */
   term_hit_t hits[20];
   int count = kb_client_index_find(identifier, hits, 20);
   if (count <= 0)
   {
      /* The same words as a miss in a checkout: the exploration policy
       * recognises exactly this result as an indexed miss. */
      snprintf(buf, sizeof(buf), "No symbol found for '%s'", identifier);
      return safe_strdup(buf);
   }
   pos += snprintf(buf + pos, sizeof(buf) - pos,
                   "Definitions of '%s' on default branches (no checkout here):\n\n", identifier);
   for (int i = 0; i < count && pos < (int)sizeof(buf) - 512; i++)
      pos += snprintf(buf + pos, sizeof(buf) - pos, "- %s %s:%d [%s]\n", hits[i].project,
                      hits[i].file_path, hits[i].line, hits[i].kind);
   return safe_strdup(buf);
}
