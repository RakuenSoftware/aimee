/* test_server_code_index_batch.c: a staged code-scan batch sends every file to
 * the memory module as source and extracted structure only, one file per
 * frame, as the `code-index` memory data operation, and stops at the first
 * refusal.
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
static int g_stages, g_other_routes, g_refuse_stage, g_files_with_vectors;

cJSON *server_module_memory_data(const cJSON *wire)
{
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(wire, "operation")),
                  "code-index"));
   cJSON *req = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(wire, "code_index"), 1);
   assert(req);
   const char *route = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "route"));
   if (strcmp(route, "/v1/code/scan") != 0)
   {
      g_other_routes++;
      cJSON_Delete(req);
      return cJSON_Parse("{\"error\":\"unexpected route\"}");
   }
   g_stages++;
   const cJSON *files = cJSON_GetObjectItemCaseSensitive(req, "files");
   assert(cJSON_GetArraySize(files) == 1); /* one file per frame */
   const cJSON *file = cJSON_GetArrayItem(files, 0);
   assert(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(file, "content")));
   assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(file, "definitions")));
   const char *vector_fields[] = {"embedding", "embedding_serving", "embedding_policy"};
   for (unsigned k = 0; k < sizeof(vector_fields) / sizeof(vector_fields[0]); k++)
      if (cJSON_GetObjectItemCaseSensitive(file, vector_fields[k]))
         g_files_with_vectors++;
   assert(!cJSON_GetObjectItemCaseSensitive(req, "embedding"));
   cJSON *out = cJSON_Parse(g_refuse_stage && g_stages == 1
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
int code_index_source_is_worktree(void)
{
   return 0;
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
   g_stages = g_other_routes = g_refuse_stage = g_files_with_vectors = 0;
}

static void test_every_file_is_staged_without_vectors(void)
{
   reset();
   cJSON *body = batch();
   int status = 0;
   char *reply = local_code("/v1/code/scan", body, &status);
   assert(status == 200);
   assert(g_stages == 3 && g_other_routes == 0);
   assert(g_files_with_vectors == 0);
   cJSON *out = cJSON_Parse(reply);
   assert(cJSON_GetObjectItemCaseSensitive(out, "files")->valueint == 3);
   assert(!cJSON_GetObjectItemCaseSensitive(out, "embeddings_reused"));
   cJSON_Delete(out);
   free(reply);
   cJSON_Delete(body);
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

int main(void)
{
   test_every_file_is_staged_without_vectors();
   test_refusal_stops_the_batch_with_409();
   printf("server code index: batch stages source without vectors, stops on refusal\n");
   return 0;
}
