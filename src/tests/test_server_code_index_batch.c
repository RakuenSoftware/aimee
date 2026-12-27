/* test_server_code_index_batch.c: a staged code-scan batch sends every file to
 * the memory module as source and extracted structure only, many files per
 * frame within a file count and a source size, as the `code-index` memory
 * data operation, and stops at the first
 * refusal or failure. A failure memory reports in its reply body is one, with
 * memory's reason passed on. The project list is asked of memory once per
 * project this Server has published, since a user's grant opens one exact
 * project per request. A project delete memory answers "pending" is asked
 * again until it is done.
 *
 * Code is memory: aims-db keeps and indexes it, vectors included. The batch
 * never attaches an embedding to a file. This drives the real batch path
 * (local_code -> call_code -> extract_file -> memory) against a fake module. */
#include "cJSON.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../server/server_code_index.c"

/* ---- fake memory module ---------------------------------------------------- */
static int g_stages, g_other_routes, g_refuse_stage, g_fail_stage, g_files_with_vectors;
static int g_staged_files, g_largest_frame;
static size_t g_largest_frame_bytes;
static int g_deletes, g_delete_pending;
static int g_listed;
static const char *g_registered[] = {"acme/api", "tools", NULL};
static const char *g_unindexed = "tools"; /* registered, not yet published */
static const char *g_down;                /* memory does not answer for this one */

cJSON *server_module_memory_data(const cJSON *wire)
{
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(wire, "operation")),
                  "code-index"));
   cJSON *req = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(wire, "code_index"), 1);
   assert(req);
   const char *route = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "route"));
   if (!strncmp(route, "/v1/code/projects?", strlen("/v1/code/projects?")))
   {
      /* Memory reads only the addressed project's scope. */
      const char *project = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "project"));
      assert(project && project[0]);
      g_listed++;
      cJSON *out = NULL;
      if (g_down && !strcmp(project, g_down))
         out = NULL;
      else if (!strcmp(project, g_unindexed))
         out = cJSON_Parse("{\"projects\":[]}");
      else
      {
         out = cJSON_Parse("{\"projects\":[]}");
         cJSON *row = cJSON_CreateObject();
         cJSON_AddStringToObject(row, "name", project);
         cJSON_AddNumberToObject(row, "generation", 1);
         cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(out, "projects"), row);
      }
      cJSON_Delete(req);
      return out;
   }
   if (!strcmp(route, "/v1/code/project/delete"))
   {
      g_deletes++;
      cJSON_Delete(req);
      return cJSON_Parse(g_deletes <= g_delete_pending
                             ? "{\"status\":\"pending\",\"reason\":\"deleting\"}"
                             : "{\"status\":\"ok\"}");
   }
   if (strcmp(route, "/v1/code/scan") != 0)
   {
      g_other_routes++;
      cJSON_Delete(req);
      return cJSON_Parse("{\"error\":\"unexpected route\"}");
   }
   g_stages++;
   const cJSON *files = cJSON_GetObjectItemCaseSensitive(req, "files");
   int in_frame = cJSON_GetArraySize(files);
   assert(in_frame >= 1 && in_frame <= 16);
   g_staged_files += in_frame;
   if (in_frame > g_largest_frame)
      g_largest_frame = in_frame;
   size_t frame_bytes = 0;
   const cJSON *file;
   cJSON_ArrayForEach(file, files)
   {
      assert(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(file, "content")));
      assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(file, "definitions")));
      frame_bytes +=
          strlen(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(file, "content")));
      const char *vector_fields[] = {"embedding", "embedding_serving", "embedding_policy"};
      for (unsigned k = 0; k < sizeof(vector_fields) / sizeof(vector_fields[0]); k++)
         if (cJSON_GetObjectItemCaseSensitive(file, vector_fields[k]))
            g_files_with_vectors++;
   }
   if (frame_bytes > g_largest_frame_bytes)
      g_largest_frame_bytes = frame_bytes;
   assert(!cJSON_GetObjectItemCaseSensitive(req, "embedding"));
   if (g_fail_stage && g_stages == 1)
   {
      /* How the memory module reports a request it could not carry out. */
      cJSON_Delete(req);
      return cJSON_Parse("{\"records\":[],\"failure\":{\"kind\":\"invalid_request\","
                         "\"message\":\"code index request cancelled\",\"retryable\":false}}");
   }
   cJSON *out =
       cJSON_Parse(g_refuse_stage && g_stages == 1
                       ? "{\"status\":\"error\",\"code\":\"scan_superseded\",\"error\":\"taken "
                         "over\"}"
                       : "{\"status\":\"ok\",\"files\":1}");
   cJSON_Delete(req);
   return out;
}

/* ---- everything else the file touches -------------------------------------- */
int aimee_kb_index_observer_required(void)
{
   return 0;
}
int server_module_memory_ready(void)
{
   return 1;
}
void aimee_log(log_level_t level, const char *module, const char *fmt, ...)
{
   (void)level;
   (void)module;
   (void)fmt;
}
int code_collect_discover_repos(const char *root, code_collect_repo_cb cb, void *ctx)
{
   (void)root;
   (void)cb;
   (void)ctx;
   return 0;
}
int code_import_identity(const char *importer_path, const char *raw_import, char *out,
                         size_t out_cap)
{
   (void)importer_path;
   (void)raw_import;
   (void)out;
   (void)out_cap;
   return -1;
}
int code_path_import_identity(const char *path, char *out, size_t out_cap)
{
   (void)path;
   snprintf(out, out_cap, "fixture");
   return 0;
}
void code_span_set_index_reader(code_span_index_reader_fn reader)
{
   (void)reader;
}
int extract_calls(const char *ext, const char *content, call_ref_t *out, int max)
{
   (void)ext;
   (void)content;
   (void)out;
   (void)max;
   return 0;
}
int extract_definitions(const char *ext, const char *content, definition_t *out, int max)
{
   (void)ext;
   (void)content;
   (void)out;
   (void)max;
   return 0;
}
int extract_imports_sys(const char *ext, const char *content, char **out, int *sys, int max)
{
   (void)ext;
   (void)content;
   (void)out;
   (void)sys;
   (void)max;
   return 0;
}
int git_resolve_default_sha(const char *root, char *out, size_t outlen)
{
   (void)root;
   (void)out;
   (void)outlen;
   return -1;
}
int kb_client_index_scan(const char *name, const char *root, int force,
                         kb_client_index_scan_result_t *out)
{
   (void)name;
   (void)root;
   (void)force;
   (void)out;
   return -1;
}
int kb_client_local_code_enabled(void)
{
   return 1;
}
void kb_client_set_local_code_provider(kb_client_local_code_fn provider)
{
   (void)provider;
}
int ws_reg_lock(const char *ref)
{
   (void)ref;
   return -1;
}
int ws_reg_lookup(const char *ref, char *remote, size_t remote_cap)
{
   (void)ref;
   (void)remote;
   (void)remote_cap;
   return 0;
}
int ws_reg_ready(void)
{
   return 0;
}
int ws_reg_each(int (*fn)(const char *ref, void *ctx), void *ctx)
{
   int visited = 0;
   for (int i = 0; g_registered[i]; i++)
   {
      visited++;
      if (fn(g_registered[i], ctx))
         break;
   }
   return visited;
}
int ws_scope_environment_root(char *out, size_t cap)
{
   (void)out;
   (void)cap;
   return -1;
}
int ws_scope_project_ref_valid(const char *buf, size_t len)
{
   (void)buf;
   (void)len;
   return 0;
}

/* ---- the batch ------------------------------------------------------------- */
static cJSON *batch(void)
{
   cJSON *body = cJSON_CreateObject();
   cJSON_AddStringToObject(body, "project", "fixture");
   cJSON_AddStringToObject(body, "root_path", "/owned/fixture");
   cJSON_AddStringToObject(body, "phase", "stage");
   cJSON_AddStringToObject(body, "scan_id", "scan-1");
   cJSON *files = cJSON_AddArrayToObject(body, "files");
   const char *paths[] = {"unchanged.c", "changed.c", "new.c"};
   for (int i = 0; i < 3; i++)
   {
      cJSON *f = cJSON_CreateObject();
      cJSON_AddStringToObject(f, "rel_path", paths[i]);
      cJSON_AddStringToObject(f, "content", "int f(void) { return 0; }");
      cJSON_AddItemToArray(files, f);
   }
   return body;
}

static void reset(void)
{
   g_stages = g_other_routes = g_refuse_stage = g_fail_stage = g_files_with_vectors = 0;
   g_staged_files = g_largest_frame = 0;
   g_largest_frame_bytes = 0;
   g_deletes = g_delete_pending = 0;
}

static void test_every_file_is_staged_without_vectors(void)
{
   reset();
   cJSON *body = batch();
   int status = 0;
   char *reply = local_code("/v1/code/scan", body, &status);
   assert(status == 200);
   /* The whole batch is one frame. */
   assert(g_stages == 1 && g_staged_files == 3 && g_other_routes == 0);
   assert(g_files_with_vectors == 0);
   cJSON *out = cJSON_Parse(reply);
   assert(cJSON_GetObjectItemCaseSensitive(out, "files")->valueint == 3);
   assert(!cJSON_GetObjectItemCaseSensitive(out, "embeddings_reused"));
   cJSON_Delete(out);
   free(reply);
   cJSON_Delete(body);
}

/* A batch past a frame's file count or source size goes over several frames,
 * every file in exactly one of them. */
static void test_a_large_batch_goes_in_bounded_frames(void)
{
   reset();
   cJSON *body = batch();
   cJSON *files = cJSON_GetObjectItemCaseSensitive(body, "files");
   for (int i = 3; i < 130; i++)
   {
      char path[32];
      snprintf(path, sizeof(path), "f%d.c", i);
      cJSON *f = cJSON_CreateObject();
      cJSON_AddStringToObject(f, "rel_path", path);
      cJSON_AddStringToObject(f, "content", "int g(void) { return 1; }");
      cJSON_AddItemToArray(files, f);
   }
   int status = 0;
   char *reply = local_code("/v1/code/scan", body, &status);
   assert(status == 200);
   assert(g_stages == 9 && g_staged_files == 130 && g_largest_frame == 16);
   cJSON *out = cJSON_Parse(reply);
   assert(cJSON_GetObjectItemCaseSensitive(out, "files")->valueint == 130);
   cJSON_Delete(out);
   free(reply);
   cJSON_Delete(body);

   /* Three 3 MiB files: no two fit one frame's 384 KiB budget. */
   reset();
   body = batch();
   files = cJSON_GetObjectItemCaseSensitive(body, "files");
   size_t big = (size_t)3 * 1024 * 1024;
   char *text = malloc(big + 1);
   assert(text);
   memset(text, 'x', big);
   text[big] = 0;
   cJSON *item;
   cJSON_ArrayForEach(item, files)
   {
      cJSON_ReplaceItemInObjectCaseSensitive(item, "content", cJSON_CreateString(text));
   }
   free(text);
   reply = local_code("/v1/code/scan", body, &status);
   assert(status == 200);
   assert(g_stages == 3 && g_staged_files == 3 && g_largest_frame_bytes == big);
   free(reply);
   cJSON_Delete(body);
}

/* A repository whose scan keeps failing waits one pass, then twice as long
 * each time, never more than an hour. */
static void test_a_failing_scan_backs_off_to_an_hour(void)
{
   assert(code_index_retry_delay(1) == 60);
   assert(code_index_retry_delay(2) == 120);
   assert(code_index_retry_delay(3) == 240);
   assert(code_index_retry_delay(6) == 1920);
   assert(code_index_retry_delay(7) == 3600);
   assert(code_index_retry_delay(1000) == 3600);
}

static void test_refusal_stops_the_batch_with_409(void)
{
   reset();
   g_refuse_stage = 1;
   cJSON *body = batch();
   int status = 0;
   char *reply = local_code("/v1/code/scan", body, &status);
   assert(status == 409);
   assert(g_stages == 1); /* no file is staged into a scan that was taken over */
   cJSON *out = cJSON_Parse(reply);
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(out, "code")),
                  "scan_superseded"));
   cJSON_Delete(out);
   free(reply);
   cJSON_Delete(body);
}

static void test_a_failure_memory_reports_stops_the_batch_with_its_reason(void)
{
   reset();
   g_fail_stage = 1;
   cJSON *body = batch();
   int status = 0;
   char *reply = local_code("/v1/code/scan", body, &status);
   /* Before, an OK frame carrying a failure body read as a staged file. */
   assert(status == 503);
   assert(g_stages == 1);
   cJSON *out = cJSON_Parse(reply);
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(out, "status")), "error"));
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(out, "error")),
                  "code index request cancelled"));
   cJSON_Delete(out);
   free(reply);
   cJSON_Delete(body);
}

static void test_a_pending_delete_is_asked_again_until_done(void)
{
   reset();
   g_delete_pending = 2;
   assert(gp_local_index_delete("acme/api") == 0);
   assert(g_deletes == 3);
}

static void test_projects_are_listed_one_project_at_a_time(void)
{
   reset();
   g_listed = 0;
   g_down = NULL;
   int status = 0;
   char *reply = local_code("/v1/code/projects?max_results=50", NULL, &status);
   assert(status == 200);
   assert(g_listed == 2); /* one request per registered project */
   cJSON *out = cJSON_Parse(reply);
   const cJSON *projects = cJSON_GetObjectItemCaseSensitive(out, "projects");
   assert(cJSON_GetArraySize(projects) == 1); /* only the published one */
   assert(!strcmp(cJSON_GetStringValue(
                      cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(projects, 0), "name")),
                  "acme/api"));
   cJSON_Delete(out);
   free(reply);
}

static void test_an_unanswered_project_is_an_outage_not_a_shorter_list(void)
{
   reset();
   g_listed = 0;
   g_down = "tools";
   int status = 0;
   char *reply = local_code("/v1/code/projects?max_results=50", NULL, &status);
   assert(status == 503);
   cJSON *out = cJSON_Parse(reply);
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(out, "status")), "error"));
   assert(!cJSON_GetObjectItemCaseSensitive(out, "projects"));
   cJSON_Delete(out);
   free(reply);
   g_down = NULL;
}

static atomic_int g_gate_writer_ran;

static void *gate_writer_thread(void *arg)
{
   (void)arg;
   code_write_gate_enter();
   atomic_store(&g_gate_writer_ran, 1);
   code_write_gate_leave();
   return NULL;
}

static void test_recall_gate_and_published_state_persistence(void)
{
   /* A personal-recall read holds off code-index write frames until done. */
   atomic_store(&g_gate_writer_ran, 0);
   server_code_index_recall_enter();
   pthread_t th;
   assert(pthread_create(&th, NULL, gate_writer_thread, NULL) == 0);
   usleep(80000);
   assert(atomic_load(&g_gate_writer_ran) == 0);
   server_code_index_recall_leave();
   assert(pthread_join(th, NULL) == 0);
   assert(atomic_load(&g_gate_writer_ran) == 1);

   /* Published (root, sha) state persists across server restarts. */
   const char *tmp_base = getenv("TMPDIR");
   if (!tmp_base || !tmp_base[0])
      tmp_base = "/tmp";
   char tmpdir[4096];
   snprintf(tmpdir, sizeof(tmpdir), "%s/aimee-code-idx-state-XXXXXX", tmp_base);
   assert(mkdtemp(tmpdir) != NULL);
   const char *prev_home = getenv("AIMEE_HOME");
   char saved_home[4096] = "";
   if (prev_home)
      snprintf(saved_home, sizeof(saved_home), "%s", prev_home);
   assert(setenv("AIMEE_HOME", tmpdir, 1) == 0);

   assert(scanned_repos_grow() == 0);
   scanned_count = 1;
   memset(&scanned_repos[0], 0, sizeof(scanned_repos[0]));
   snprintf(scanned_repos[0].root, sizeof(scanned_repos[0].root), "/var/lib/ws/rakuen/aimee");
   snprintf(scanned_repos[0].sha, sizeof(scanned_repos[0].sha),
            "0123456789abcdef0123456789abcdef01234567");
   scanned_repos[0].published = 1;
   code_index_state_save();

   /* Simulate fresh restart: clear in-memory table and reload from disk. */
   free(scanned_repos);
   scanned_repos = NULL;
   scanned_cap = 0;
   scanned_count = 0;
   scanned_state_loaded = 0;
   code_index_state_load();
   assert(scanned_count == 1);
   assert(scanned_repos[0].published == 1);
   assert(scanned_repos[0].inode == 0);
   assert(strcmp(scanned_repos[0].root, "/var/lib/ws/rakuen/aimee") == 0);
   assert(strcmp(scanned_repos[0].sha, "0123456789abcdef0123456789abcdef01234567") == 0);

   char state_file[4200];
   snprintf(state_file, sizeof(state_file), "%s/code-index-published.tsv", tmpdir);
   (void)unlink(state_file);
   (void)rmdir(tmpdir);
   if (prev_home)
      setenv("AIMEE_HOME", saved_home, 1);
   else
      unsetenv("AIMEE_HOME");
   free(scanned_repos);
   scanned_repos = NULL;
   scanned_cap = 0;
   scanned_count = 0;
   scanned_state_loaded = 0;
}

int main(void)
{
   test_every_file_is_staged_without_vectors();
   test_a_large_batch_goes_in_bounded_frames();
   test_a_failing_scan_backs_off_to_an_hour();
   test_refusal_stops_the_batch_with_409();
   test_a_failure_memory_reports_stops_the_batch_with_its_reason();
   test_a_pending_delete_is_asked_again_until_done();
   test_projects_are_listed_one_project_at_a_time();
   test_an_unanswered_project_is_an_outage_not_a_shorter_list();
   test_recall_gate_and_published_state_persistence();
   printf("server code index: batch stages source without vectors, stops on refusal or "
          "failure; pending delete repeated; projects listed per registered project; "
          "recall gate and published state persistence pass\n");
   return 0;
}
