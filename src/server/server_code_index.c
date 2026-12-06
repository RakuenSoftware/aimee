#include "aimee/kb/index_observer.h"
/* Private code indexing: reuse the shipping collector and language extractors.
 * Code is memory: each request goes over the ring to the memory module, which
 * keeps default-branch source as records in aims-db beside the memories that
 * link to it, and indexes it there for text and vector retrieval. */
#include "server_code_index.h"
#include "code_span.h"
#include "module_stage_adapters.h"
#include "aimee.h"
#include "index.h"
#include "kb_client.h"
#include "code_collect.h"
#include "json_fluent.h"
#include "modules/workspace/workspace_scope.h"
#include "ws_registry.h"
#include "log.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static pthread_t scan_thread;
static int scan_started;
static atomic_int scan_stop;
static pthread_mutex_t scan_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t scan_wake = PTHREAD_COND_INITIALIZER;

static cJSON *extract_file(const cJSON *file)
{
   const cJSON *path_j = cJSON_GetObjectItemCaseSensitive(file, "rel_path");
   const cJSON *content_j = cJSON_GetObjectItemCaseSensitive(file, "content");
   const char *path = cJSON_IsString(path_j) ? path_j->valuestring : "";
   const char *content = cJSON_IsString(content_j) ? content_j->valuestring : "";
   const char *ext = strrchr(path, '.');
   if (!ext)
      ext = "";
   cJSON *out = cJSON_CreateObject();
   cJSON_AddStringToObject(out, "rel_path", path);
   cJSON_AddStringToObject(out, "content", content);
   char identity[MAX_PATH_LEN] = "";
   (void)code_path_import_identity(path, identity, sizeof(identity));
   cJSON_AddStringToObject(out, "module_identity", identity);
   definition_t defs[256];
   int n = extract_definitions(ext, content, defs, 256);
   cJSON *array = cJSON_AddArrayToObject(out, "definitions");
   for (int i = 0; i < n; ++i)
   {
      cJSON *d = cJSON_CreateObject();
      cJSON_AddStringToObject(d, "name", defs[i].name);
      cJSON_AddStringToObject(d, "kind", defs[i].kind);
      cJSON_AddNumberToObject(d, "line", defs[i].line);
      cJSON_AddNumberToObject(d, "line_end", defs[i].line_end);
      cJSON_AddItemToArray(array, d);
   }
   call_ref_t calls[512];
   n = extract_calls(ext, content, calls, 512);
   array = cJSON_AddArrayToObject(out, "calls");
   for (int i = 0; i < n; ++i)
   {
      cJSON *d = cJSON_CreateObject();
      cJSON_AddStringToObject(d, "caller", calls[i].caller);
      cJSON_AddStringToObject(d, "callee", calls[i].callee);
      cJSON_AddNumberToObject(d, "line", calls[i].line);
      cJSON_AddItemToArray(array, d);
   }
   char *imports[128];
   int system_import[128] = {0};
   n = extract_imports_sys(ext, content, imports, system_import, 128);
   array = cJSON_AddArrayToObject(out, "imports");
   for (int i = 0; i < n; ++i)
   {
      if (!system_import[i] &&
          code_import_identity(path, imports[i], identity, sizeof(identity)) == 0)
         cJSON_AddItemToArray(array, cJSON_CreateString(identity));
      free(imports[i]);
   }
   return out;
}

/* Why the last code request on this thread failed, for the reply to its client. */
static __thread char code_failure[256];

/* The memory module answers a request it could not carry out with
 * {"records":[],"failure":{"kind":...,"message":...}} on an OK frame. Taken as
 * a reply, that read as success: a scan whose begin had failed went on to stage
 * into a scan the store did not hold, every stage was refused as superseded,
 * and the cause was logged nowhere. Say it here, once for every code route, and
 * hand callers the NULL they already treat as a failure. */
static cJSON *code_reply_or_failure(cJSON *reply, const char *route, const cJSON *body)
{
   const cJSON *failure = cJSON_GetObjectItemCaseSensitive(reply, "failure");
   if (!reply || !cJSON_IsObject(failure))
      return reply;
   const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(failure, "kind"));
   const char *message = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(failure, "message"));
   const char *phase = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "phase"));
   const char *project = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "project"));
   snprintf(code_failure, sizeof(code_failure), "%s", message && message[0] ? message : "");
   LOG_WARN("code-index", "%s %s of '%s' failed in memory: %s: %s", route, phase ? phase : "-",
            project ? project : "?", kind ? kind : "error",
            message && message[0] ? message : "(no message)");
   cJSON_Delete(reply);
   return NULL;
}

static cJSON *call_code(const char *route, const cJSON *body, const cJSON *file)
{
   code_failure[0] = 0;
   if (aimee_kb_index_observer_required())
      return NULL; /* independent legacy user-code owner is not source-qualified */

   cJSON *index = cJSON_CreateObject();
   cJSON_AddStringToObject(index, "route", route);
   const char *fields[] = {"project", "root_path", "phase", "scan_id", "file_path"};
   for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i)
   {
      const cJSON *v = cJSON_GetObjectItemCaseSensitive(body, fields[i]);
      if (cJSON_IsString(v))
         cJSON_AddStringToObject(index, fields[i], v->valuestring);
   }
   const cJSON *count = cJSON_GetObjectItemCaseSensitive(body, "expected_files");
   if (cJSON_IsNumber(count))
      cJSON_AddNumberToObject(index, "expected_files", count->valuedouble);
   const char *line_fields[] = {"line_start", "line_end", "max_lines"};
   for (unsigned i = 0; i < sizeof(line_fields) / sizeof(line_fields[0]); ++i)
   {
      const cJSON *v = cJSON_GetObjectItemCaseSensitive(body, line_fields[i]);
      if (cJSON_IsNumber(v))
         cJSON_AddNumberToObject(index, line_fields[i], v->valuedouble);
   }
   if (file)
   {
      cJSON *files = cJSON_AddArrayToObject(index, "files");
      cJSON_AddItemToArray(files, extract_file(file));
   }
   cJSON *request = cJSON_CreateObject();
   if (!request)
   {
      cJSON_Delete(index);
      return NULL;
   }
   cJSON_AddStringToObject(request, "operation", "code-index");
   cJSON_AddItemToObject(request, "code_index", index);
   cJSON *reply = server_module_memory_data(request);
   cJSON_Delete(request);
   return code_reply_or_failure(reply, route, body);
}

/* A structured refusal from the store ({"status":"error","code":...}): a scan
 * another client holds, or one that was taken over. Not a store failure. */
static int code_reply_refused(const cJSON *reply)
{
   const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "status"));
   return status && strcmp(status, "error") == 0 &&
          cJSON_IsString(cJSON_GetObjectItemCaseSensitive(reply, "code"));
}

static cJSON *local_code_span(const char *project, const char *path, int start, int end, int max)
{
   cJSON *body = cJSON_CreateObject();
   cJSON_AddStringToObject(body, "project", project);
   cJSON_AddStringToObject(body, "file_path", path);
   cJSON_AddNumberToObject(body, "line_start", start);
   cJSON_AddNumberToObject(body, "line_end", end);
   cJSON_AddNumberToObject(body, "max_lines", max);
   cJSON *reply = call_code("/v1/code/span", body, NULL);
   cJSON_Delete(body);
   if (!reply)
   {
      reply = cJSON_CreateObject();
      cJSON_AddStringToObject(reply, "error", "published source index unavailable");
   }
   return reply;
}

typedef struct
{
   cJSON *projects;
   int limit;
   int failed;
} project_listing_t;

static int list_one_project(const char *ref, void *ctx_v)
{
   project_listing_t *ctx = ctx_v;
   if (cJSON_GetArraySize(ctx->projects) >= ctx->limit)
      return 1;
   cJSON *body = cJSON_CreateObject();
   cJSON_AddStringToObject(body, "project", ref);
   cJSON *reply = call_code("/v1/code/projects?max_results=1", body, NULL);
   cJSON_Delete(body);
   if (!reply || code_reply_refused(reply))
   {
      cJSON_Delete(reply);
      ctx->failed = 1;
      return 1;
   }
   cJSON *rows = cJSON_GetObjectItemCaseSensitive(reply, "projects");
   cJSON *row;
   cJSON_ArrayForEach(row, rows)
   {
      /* Only the addressed project is readable, but name it to be sure. */
      const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "name"));
      if (name && strcmp(name, ref) == 0)
         cJSON_AddItemToArray(ctx->projects, cJSON_Duplicate(row, 1));
   }
   cJSON_Delete(reply);
   return 0;
}

/* Which of this Server's repositories memory holds an index of. Memory keeps
 * each project's code in that project's own scope, and a user's grant opens
 * one exact project per request, never all of them; so the list is asked per
 * project the Server has published, from its workspace registry. NULL when
 * memory did not answer for one of them, so an outage is reported as one, not
 * as a shorter list. */
static cJSON *list_projects(const char *route)
{
   int limit = 50;
   const char *max = strstr(route, "max_results=");
   if (max)
      limit = atoi(max + strlen("max_results="));
   if (limit <= 0 || limit > 512)
      limit = 512;
   project_listing_t ctx = {.projects = cJSON_CreateArray(), .limit = limit};
   if (!ctx.projects || ws_reg_each(list_one_project, &ctx) < 0 || ctx.failed)
   {
      cJSON_Delete(ctx.projects);
      return NULL;
   }
   cJSON *reply = cJSON_CreateObject();
   cJSON_AddItemToObject(reply, "projects", ctx.projects);
   return reply;
}

static int route_is(const char *route, const char *path)
{
   size_t n = strlen(path);
   return strncmp(route, path, n) == 0 && (route[n] == 0 || route[n] == '?');
}

static char *local_code(const char *route, const void *body_v, int *status)
{
   if (atomic_load(&scan_stop))
   {
      *status = 503;
      return strdup("{\"status\":\"error\",\"error\":\"server is stopping\"}");
   }
   const cJSON *body = body_v;
   const cJSON *files = cJSON_GetObjectItemCaseSensitive(body, "files");
   cJSON *reply = NULL;
   int n = cJSON_IsArray(files) ? cJSON_GetArraySize(files) : 0;
   if (n)
   {
      /* One file per frame keeps extraction metadata within the bus limit. */
      for (int i = 0; i < n; ++i)
      {
         cJSON_Delete(reply);
         reply = call_code(route, body, cJSON_GetArrayItem(files, i));
         if (!reply || code_reply_refused(reply))
            break;
      }
      if (reply && !code_reply_refused(reply))
      {
         /* Replace, or add when the store's reply lacks the key: a failed
          * replace does not take ownership and leaked the new number. */
         const char *counts[] = {"files", "inspected"};
         for (unsigned k = 0; k < sizeof(counts) / sizeof(counts[0]); k++)
         {
            cJSON_DeleteItemFromObjectCaseSensitive(reply, counts[k]);
            cJSON_AddNumberToObject(reply, counts[k], n);
         }
      }
   }
   else if (route && route_is(route, "/v1/code/projects") && !strstr(route, "project="))
      reply = list_projects(route);
   else
      reply = call_code(route, body, NULL);
   const char *phase = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "phase"));
   const char *project = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "project"));
   *status = reply ? 200 : 503;
   if (reply && code_reply_refused(reply))
   {
      /* Concurrent scans of one project: expected, and the client acts on it.
       * Say which scan and why here, where the operator looks. */
      const char *code = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "code"));
      const char *why = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "error"));
      LOG_INFO("code-index", "%s %s of '%s' refused: %s (%s)", route, phase ? phase : "-",
               project ? project : "?", code ? code : "error", why ? why : "");
      *status = 409;
   }
   if (!reply)
   {
      /* The line above says why: memory's own refusal, or the call that did
       * not complete. The client gets the same reason. */
      LOG_WARN("code-index", "%s %s of '%s' failed: %s", route, phase ? phase : "-",
               project ? project : "?",
               code_failure[0] ? code_failure : "memory did not answer (see the line above)");
      reply = cJSON_CreateObject();
      cJSON_AddStringToObject(reply, "status", "error");
      cJSON_AddStringToObject(reply, "error",
                              code_failure[0] ? code_failure : "local code index unavailable");
   }
   char *encoded = cJSON_PrintUnformatted(reply);
   cJSON_Delete(reply);
   return encoded;
}

/* The clone lifecycle calls this before removing files, under its existing lock. */
int gp_local_index_delete(const char *ref)
{
   if (!kb_client_local_code_enabled())
      return 0;
   cJSON *body = cJSON_CreateObject();
   cJSON_AddStringToObject(body, "project", ref);
   /* Memory deletes a large project over several bounded requests, answering
    * "pending" until nothing is left. */
   int rc = -1;
   for (int round = 0; round < 4096; ++round)
   {
      cJSON *reply = call_code("/v1/code/project/delete", body, NULL);
      const char *state = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "status"));
      int pending = state && strcmp(state, "pending") == 0;
      rc = reply && !pending ? 0 : -1;
      cJSON_Delete(reply);
      if (!pending)
         break;
   }
   cJSON_Delete(body);
   return rc;
}

typedef struct
{
   char root[4096];
   char sha[64];
   ino_t inode;
   time_t created;
} scanned_repo_t;
static scanned_repo_t scanned_repos[512];
static int scanned_count;

static void scan_repo(const char *root, void *base_v)
{
   if (atomic_load(&scan_stop) || !kb_client_local_code_enabled())
      return;
   struct stat root_stat;
   if (lstat(root, &root_stat) != 0 || !S_ISDIR(root_stat.st_mode))
      return;
   char sha[64] = "";
   int stable = git_resolve_default_sha(root, sha, sizeof(sha)) == 0;
   int slot = -1;
   for (int i = 0; i < scanned_count; ++i)
      if (strcmp(scanned_repos[i].root, root) == 0)
      {
         slot = i;
         if (stable && scanned_repos[i].inode == root_stat.st_ino &&
             scanned_repos[i].created == root_stat.st_ctime &&
             strcmp(scanned_repos[i].sha, sha) == 0)
            return;
         break;
      }
   const char *base = base_v;
   size_t length = strlen(base);
   if (strncmp(root, base, length) != 0 || root[length] != '/')
      return;
   const char *ref = root + length + 1;
   if (!ws_scope_project_ref_valid(ref, strlen(ref)))
      return;
   int lock = ws_reg_lock(ref);
   if (lock < 0)
      return;
   char remote[4096];
   struct stat st;
   if (ws_reg_lookup(ref, remote, sizeof(remote)) == 1 && lstat(root, &st) == 0 &&
       S_ISDIR(st.st_mode))
   {
      kb_client_index_scan_result_t result;
      if (kb_client_index_scan(ref, root, 0, &result) != 0)
         aimee_log(LOG_WARN, "code-index", "scan of '%s' did not publish (%s: %s); will retry", ref,
                   result.reason[0] ? result.reason : "error",
                   result.message[0] ? result.message : "no detail from the scan");
      else if (stable)
      {
         if (slot < 0 && scanned_count < 512)
            slot = scanned_count++;
         if (slot >= 0)
         {
            snprintf(scanned_repos[slot].root, sizeof(scanned_repos[slot].root), "%s", root);
            snprintf(scanned_repos[slot].sha, sizeof(scanned_repos[slot].sha), "%s", sha);
            scanned_repos[slot].inode = root_stat.st_ino;
            scanned_repos[slot].created = root_stat.st_ctime;
         }
      }
   }
   close(lock);
}

static void *scan_main(void *unused)
{
   (void)unused;
   while (!atomic_load(&scan_stop))
   {
      char base[4096];
      /* Not before memory answers: a pass at startup otherwise failed every
       * repository at once, before the database module had registered. */
      if (kb_client_local_code_enabled() && ws_reg_ready() && server_module_memory_ready() &&
          ws_scope_environment_root(base, sizeof(base)) == 0)
         code_collect_discover_repos(base, scan_repo, base);
      pthread_mutex_lock(&scan_mutex);
      if (!atomic_load(&scan_stop))
      {
         struct timespec next;
         clock_gettime(CLOCK_REALTIME, &next);
         next.tv_sec += 60;
         pthread_cond_timedwait(&scan_wake, &scan_mutex, &next);
      }
      pthread_mutex_unlock(&scan_mutex);
   }
   return NULL;
}

void server_code_index_start(void)
{
   kb_client_set_local_code_provider(local_code);
   if (kb_client_local_code_enabled())
      code_span_set_index_reader(local_code_span);
   atomic_store(&scan_stop, 0);
   scan_started = pthread_create(&scan_thread, NULL, scan_main, NULL) == 0;
}

void server_code_index_wake(void)
{
   pthread_mutex_lock(&scan_mutex);
   pthread_cond_signal(&scan_wake);
   pthread_mutex_unlock(&scan_mutex);
}

void server_code_index_stop(void)
{
   atomic_store(&scan_stop, 1);
   pthread_mutex_lock(&scan_mutex);
   pthread_cond_signal(&scan_wake);
   pthread_mutex_unlock(&scan_mutex);
   if (scan_started)
      pthread_join(scan_thread, NULL);
   scan_started = 0;
}
