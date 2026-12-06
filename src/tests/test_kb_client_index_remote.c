#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/* test_kb_client_index_remote.c: verify that kb_client_index_scan pushes file
 * contents when AIMEE_KB_API_URL is set (remote / containerized kb mode). */

#include "kb_client.h"
#include "cJSON.h"
#include "json_int64.h"
#include "server.h"
#include "kb_http_code.h"
#include "kb/kb_service_graph.h"
#include "modules/kb/c/code_projection.h"
#include "kb/kb_graph_analytics.h"
#include <stdint.h>

#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "platform_test_util.h" /* platform_tmpdir: honour TMPDIR, do not leak into /tmp */

/* ------------------------------------------------------------------ */
/* Stubs                                                               */
/* ------------------------------------------------------------------ */

int kb_client_local_code_enabled(void)
{
   return 0;
}

static int g_remote_mode = 0; /* controls kb_client_v1_base_url return */
static char *g_last_path = NULL;
static char *g_last_body = NULL;
static char *g_last_files_body = NULL;
static int g_post_calls = 0;
static int g_files_pushed_total = 0; /* rel_path entries summed across calls */
static size_t g_max_body_bytes = 0;  /* largest single request body seen */
static int g_next_status = 200;
static const char *g_next_get_response = "{}";
static const char *g_next_action_response = "{}";
static int g_actual_graph_producer;
static int64_t g_producer_generation;
static char *g_upstream_wire;
static const char *g_next_response =
    "{\"status\":\"ok\",\"skipped\":false,\"projects\":1,\"files\":0}";
/* Seals the store answers "pending" before one publishes; and the scan it
 * names, as a one-shot push learns it only from the reply. */
static int g_seal_pending = 0;
static int g_seals = 0;

const char *kb_client_v1_base_url(void)
{
   return g_remote_mode ? "http://127.0.0.1:18741" : NULL;
}

char *kb_client_v1_post_json(const char *path, cJSON *body, int timeout_ms, int *status_out)
{
   (void)timeout_ms;
   free(g_last_path);
   free(g_last_body);
   g_last_path = strdup(path ? path : "");
   g_last_body = body ? cJSON_PrintUnformatted(body) : strdup("{}");
   g_post_calls++;
   if (g_last_body && strlen(g_last_body) > g_max_body_bytes)
      g_max_body_bytes = strlen(g_last_body);
   cJSON *files = body ? cJSON_GetObjectItemCaseSensitive(body, "files") : NULL;
   if (cJSON_IsArray(files))
   {
      g_files_pushed_total += cJSON_GetArraySize(files);
      free(g_last_files_body);
      g_last_files_body = cJSON_PrintUnformatted(body);
   }
   if (status_out)
      *status_out = g_next_status;
   const char *phase =
       body ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "phase")) : NULL;
   if (!phase || !strcmp(phase, "seal"))
   {
      g_seals++;
      if (g_seal_pending > 0)
      {
         g_seal_pending--;
         return strdup("{\"status\":\"pending\",\"reason\":\"sealing\",\"project\":\"proj\","
                       "\"scan_id\":\"store-scan\",\"seal_step\":\"files\",\"files\":1}");
      }
   }
   return strdup(g_next_response);
}

char *kb_client_v1_post_json_keep_error(const char *path, cJSON *body, int timeout_ms,
                                        int *status_out)
{
   return kb_client_v1_post_json(path, body, timeout_ms, status_out);
}

char *kb_client_v1_get_json(const char *path, int timeout_ms, int *status_out)
{
   (void)path;
   (void)timeout_ms;
   if (status_out)
      *status_out = 200;
   return strdup(g_next_get_response);
}

char *kb_v1_action_request(const char *action, cJSON *request)
{
   assert(!strcmp(action, "graph.sync_code"));
   if (g_actual_graph_producer)
   {
      assert(kb_handle_graph_sync_code(0, request) == 0);
      cJSON_Delete(request);
      return strdup(g_upstream_wire);
   }
   cJSON_Delete(request);
   return strdup(g_next_action_response);
}

char *kb_client_query_escape(const char *s)
{
   return s ? strdup(s) : strdup("");
}

/* Graph storage is scripted here solely to qualify the real response producer's
 * integer wire encoding, not projection authorization or SQL transactionality. */
int kb_store_is_initialized(void)
{
   return 1;
}
int64_t kb_store_code_projection_generation_create(const char *project)
{
   assert(!strcmp(project, "p"));
   return g_producer_generation;
}
int64_t kb_store_code_projection_sync_project(const char *project, int64_t generation)
{
   assert(!strcmp(project, "p") && generation == g_producer_generation);
   return 0;
}
int kb_store_code_projection_generation_publish(int64_t generation, const char *project)
{
   assert(!strcmp(project, "p") && generation == g_producer_generation);
   return 0;
}
int kb_store_code_projection_generation_abort(int64_t generation, const char *error)
{
   (void)generation;
   (void)error;
   assert(0);
   return -1;
}
int kb_store_code_projection_list_edges_for_gen(int64_t generation, code_projection_edge_t *out,
                                                int max)
{
   (void)out;
   (void)max;
   assert(generation == g_producer_generation);
   return 0;
}
int kb_store_code_projection_communities_replace(int64_t generation, const char *project,
                                                 const code_projection_community_t *rows, int count)
{
   (void)rows;
   assert(!strcmp(project, "p") && generation == g_producer_generation && count == 0);
   return 0;
}
int kb_graph_communities(const kb_graph_edge_t *edges, int count, kb_graph_community_t *out,
                         int max)
{
   (void)edges;
   (void)count;
   (void)out;
   (void)max;
   assert(0);
   return -1;
}
int kb_send_response(int fd, cJSON *response)
{
   (void)fd;
   free(g_upstream_wire);
   g_upstream_wire = cJSON_PrintUnformatted(response);
   return g_upstream_wire ? 0 : -1;
}
int kb_send_error(int fd, const char *message)
{
   (void)fd;
   (void)message;
   return -1;
}

static char *g_server_wire;
int server_send_response(server_conn_t *connection, cJSON *response)
{
   (void)connection;
   free(g_server_wire);
   g_server_wire = cJSON_PrintUnformatted(response);
   return g_server_wire ? 0 : -1;
}
int server_send_error(server_conn_t *connection, const char *message, const char *request_id)
{
   (void)connection;
   (void)message;
   (void)request_id;
   return -1;
}

static void reset_stub(void)
{
   free(g_last_path);
   free(g_last_body);
   free(g_last_files_body);
   g_last_path = NULL;
   g_last_body = NULL;
   g_last_files_body = NULL;
   g_post_calls = 0;
   g_files_pushed_total = 0;
   g_max_body_bytes = 0;
   g_remote_mode = 0;
   g_next_status = 200;
   g_next_get_response = "{}";
   g_next_action_response = "{}";
   g_next_response = "{\"status\":\"ok\",\"skipped\":false,\"projects\":1,\"files\":0}";
}

/* ------------------------------------------------------------------ */
/* Temp directory helpers                                              */
/* ------------------------------------------------------------------ */

static void write_file(const char *path, const char *content, size_t len)
{
   FILE *fp = fopen(path, "wb");
   assert(fp != NULL);
   if (len > 0)
      assert(fwrite(content, 1, len, fp) == len);
   fclose(fp);
}

static void mkdir_p(const char *path)
{
   mkdir(path, 0755);
}

/* Recursively remove a directory tree (best-effort). */
static void rmdir_r(const char *path)
{
   DIR *dir = opendir(path);
   if (!dir)
   {
      remove(path);
      return;
   }
   struct dirent *ent;
   while ((ent = readdir(dir)) != NULL)
   {
      if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
         continue;
      char full[4096];
      snprintf(full, sizeof(full), "%s/%s", path, ent->d_name);
      struct stat st;
      if (stat(full, &st) == 0 && S_ISDIR(st.st_mode))
         rmdir_r(full);
      else
         remove(full);
   }
   closedir(dir);
   rmdir(path);
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

/* Local mode (no base URL): request must NOT include a "files" array. */
static void test_local_mode_no_files_array(void)
{
   reset_stub();
   g_remote_mode = 0;

   char tmpdir[256];
   snprintf(tmpdir, sizeof tmpdir, "%s/aimee_idx_test_XXXXXX", platform_tmpdir());
   assert(mkdtemp(tmpdir) != NULL);

   char p[4096];
   snprintf(p, sizeof(p), "%s/foo.c", tmpdir);
   write_file(p, "int x;\n", 7);

   kb_client_index_scan_result_t res;
   kb_client_index_scan("proj", tmpdir, 0, &res);

   assert(g_post_calls == 1);
   assert(g_last_body != NULL);

   cJSON *body = cJSON_Parse(g_last_body);
   assert(body != NULL);
   /* files array must be absent in local mode */
   assert(cJSON_GetObjectItemCaseSensitive(body, "files") == NULL);
   cJSON_Delete(body);

   rmdir_r(tmpdir);
   reset_stub();
}

/* Remote mode: request must include a "files" array with the indexed files. */
static void test_remote_mode_pushes_files(void)
{
   reset_stub();
   g_remote_mode = 1;

   char tmpdir[256];
   snprintf(tmpdir, sizeof tmpdir, "%s/aimee_idx_test_XXXXXX", platform_tmpdir());
   assert(mkdtemp(tmpdir) != NULL);

   /* Source files that should be collected. */
   char p[4096];
   snprintf(p, sizeof(p), "%s/main.c", tmpdir);
   write_file(p, "int main(){}\n", 13);

   snprintf(p, sizeof(p), "%s/header.h", tmpdir);
   write_file(p, "/* header */\n", 13);

   /* Subdirectory with a Markdown file. */
   char sub[4096];
   snprintf(sub, sizeof(sub), "%s/docs", tmpdir);
   mkdir_p(sub);
   snprintf(p, sizeof(p), "%s/README.md", sub);
   write_file(p, "# readme\n", 9);

   /* Binary file (null byte) — must be skipped. */
   snprintf(p, sizeof(p), "%s/blob.bin", tmpdir);
   const char bin[] = {'a', '\0', 'b'};
   write_file(p, bin, 3);

   /* Unsupported extension — must be skipped. */
   snprintf(p, sizeof(p), "%s/build.o", tmpdir);
   write_file(p, "not source\n", 11);

   /* node_modules dir — must be skipped. */
   char nm[4096];
   snprintf(nm, sizeof(nm), "%s/node_modules", tmpdir);
   mkdir_p(nm);
   snprintf(p, sizeof(p), "%s/dep.js", nm);
   write_file(p, "module.exports={}\n", 18);

   kb_client_index_scan_result_t res;
   kb_client_index_scan("proj", tmpdir, 0, &res);

   assert(g_post_calls == 3); /* begin, stage, seal */
   assert(g_last_files_body != NULL);

   cJSON *body = cJSON_Parse(g_last_files_body);
   assert(body != NULL);

   /* files array must be present. */
   cJSON *files = cJSON_GetObjectItemCaseSensitive(body, "files");
   assert(cJSON_IsArray(files));

   /* Collect rel_paths from the pushed payload. */
   int n = cJSON_GetArraySize(files);
   assert(n == 3); /* main.c, header.h, docs/README.md */

   int found_main = 0, found_header = 0, found_readme = 0, found_blob = 0, found_obj = 0,
       found_nm = 0;
   for (int i = 0; i < n; i++)
   {
      cJSON *entry = cJSON_GetArrayItem(files, i);
      cJSON *rp = cJSON_GetObjectItemCaseSensitive(entry, "rel_path");
      cJSON *ct = cJSON_GetObjectItemCaseSensitive(entry, "content");
      assert(cJSON_IsString(rp));
      assert(cJSON_IsString(ct));
      const char *rel = rp->valuestring;
      if (strcmp(rel, "main.c") == 0)
      {
         found_main = 1;
         assert(strstr(ct->valuestring, "int main"));
      }
      if (strcmp(rel, "header.h") == 0)
         found_header = 1;
      if (strcmp(rel, "docs/README.md") == 0)
         found_readme = 1;
      if (strstr(rel, "blob.bin"))
         found_blob = 1;
      if (strstr(rel, ".o"))
         found_obj = 1;
      if (strstr(rel, "node_modules"))
         found_nm = 1;
   }
   assert(found_main);
   assert(found_header);
   assert(found_readme);
   assert(!found_blob);
   assert(!found_obj);
   assert(!found_nm);

   cJSON_Delete(body);
   rmdir_r(tmpdir);
   reset_stub();
}

/* Remote mode: empty project root should still be handled safely
 * (the collect helper returns 0 files, not a crash). */
static void test_remote_mode_empty_dir(void)
{
   reset_stub();
   g_remote_mode = 1;

   char tmpdir[256];
   snprintf(tmpdir, sizeof tmpdir, "%s/aimee_idx_test_XXXXXX", platform_tmpdir());
   assert(mkdtemp(tmpdir) != NULL);

   kb_client_index_scan_result_t res;
   kb_client_index_scan("proj", tmpdir, 0, &res);

   assert(g_post_calls == 2); /* begin + an authoritative empty seal */
   cJSON *body = cJSON_Parse(g_last_body);
   assert(body != NULL);
   cJSON *phase = cJSON_GetObjectItemCaseSensitive(body, "phase");
   cJSON *expected = cJSON_GetObjectItemCaseSensitive(body, "expected_files");
   assert(cJSON_IsString(phase) && strcmp(phase->valuestring, "seal") == 0);
   assert(cJSON_IsNumber(expected) && expected->valueint == 0);
   cJSON_Delete(body);

   rmdir_r(tmpdir);
   reset_stub();
}

/* A store that publishes over several bounded requests answers "pending"
 * until the last seal: the client seals again, and reports the publication. */
static void test_a_pending_seal_is_repeated_until_it_publishes(void)
{
   reset_stub();
   g_remote_mode = 1;
   char tmpdir[256];
   snprintf(tmpdir, sizeof tmpdir, "%s/aimee_idx_test_XXXXXX", platform_tmpdir());
   assert(mkdtemp(tmpdir) != NULL);

   g_seal_pending = 2;
   g_seals = 0;
   kb_client_index_scan_result_t res;
   assert(kb_client_index_scan("proj", tmpdir, 0, &res) == 0);
   assert(g_seals == 3);
   assert(g_post_calls == 4); /* begin + three seals */
   assert(strcmp(res.reason, "sealing") != 0);
   cJSON *body = cJSON_Parse(g_last_body);
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "phase")), "seal"));
   cJSON_Delete(body);

   /* A one-shot push learns its scan from the reply and seals that one. */
   reset_stub();
   g_remote_mode = 1;
   g_seal_pending = 1;
   g_seals = 0;
   cJSON *files = cJSON_CreateArray();
   cJSON *f = cJSON_CreateObject();
   cJSON_AddStringToObject(f, "rel_path", "a.c");
   cJSON_AddStringToObject(f, "content", "int a;");
   cJSON_AddItemToArray(files, f);
   memset(&res, 0, sizeof(res));
   assert(kb_client_code_scan_push("proj", tmpdir, 0, files, &res) == 0);
   assert(g_seals == 2);
   body = cJSON_Parse(g_last_body);
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "phase")), "seal"));
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "scan_id")),
                  "store-scan"));
   assert(cJSON_GetObjectItemCaseSensitive(body, "expected_files")->valueint == 1);
   cJSON_Delete(body);

   /* A store that never finishes is reported, not waited on for ever. */
   reset_stub();
   g_remote_mode = 1;
   g_seal_pending = 1 << 30;
   memset(&res, 0, sizeof(res));
   assert(kb_client_index_scan("proj", tmpdir, 0, &res) != 0);
   assert(strstr(res.message, "still pending"));
   g_seal_pending = 0;

   rmdir_r(tmpdir);
   reset_stub();
}

/* Remote mode: a tree whose content exceeds the per-request batch budget must
 * be pushed as MULTIPLE /v1/code/scan requests, each under aimee-kb's 1 MB
 * request-body cap, with every file present across the batches. A single
 * whole-tree push would be truncated at the kb and 400 as invalid JSON. */
static void test_remote_mode_batches_large_tree(void)
{
   reset_stub();
   g_remote_mode = 1;

   char tmpdir[256];
   snprintf(tmpdir, sizeof tmpdir, "%s/aimee_idx_test_XXXXXX", platform_tmpdir());
   assert(mkdtemp(tmpdir) != NULL);

   /* 5 x 200 KB source files = ~1 MB of content against the 600 KB batch
    * budget (each file stays under CODE_COLLECT_MAX_FILE_BYTES). */
   enum
   {
      NFILES = 5,
      FBYTES = 200 * 1024
   };
   char *content = malloc(FBYTES + 1);
   assert(content != NULL);
   memset(content, 'x', FBYTES);
   content[FBYTES] = '\0';
   for (int i = 0; i < NFILES; i++)
   {
      char p[4096];
      snprintf(p, sizeof(p), "%s/big%d.c", tmpdir, i);
      write_file(p, content, FBYTES);
   }
   free(content);

   kb_client_index_scan_result_t res;
   int rc = kb_client_index_scan("proj", tmpdir, 0, &res);

   assert(rc == 0);
   assert(res.skipped == 0);
   assert(g_post_calls >= 4);              /* begin + multiple stages + seal */
   assert(g_files_pushed_total == NFILES); /* nothing dropped */
   assert(g_max_body_bytes < 1048576);     /* every body under the kb cap */

   rmdir_r(tmpdir);
   reset_stub();
}

/* Remote mode: missing/invalid project or root → error path, no crash. */
static void test_remote_mode_missing_args(void)
{
   reset_stub();
   g_remote_mode = 1;

   kb_client_index_scan_result_t res;
   int rc = kb_client_index_scan("proj", "", 0, &res);
   assert(rc == -1);
   assert(res.skipped == 1);

   rc = kb_client_index_scan("", "/some/path", 0, &res);
   assert(rc == -1);
   assert(res.skipped == 1);

   assert(g_post_calls == 0); /* no request fired */
   reset_stub();
}

/* A non-2xx response still carries the kb's refusal body. The production
 * transport deliberately retains it, so the scan layer must not replace a
 * precise policy/validation error with a bare HTTP status. */
static void test_scan_refusal_preserves_kb_error(void)
{
   reset_stub();
   g_next_status = 403;
   g_next_response = "{\"error\":\"project enrollment is required\","
                     "\"code\":\"project_not_enrolled\"}";

   kb_client_index_scan_result_t res;
   int rc = kb_client_index_scan("proj", "/some/path", 0, &res);
   assert(rc == -1);
   assert(res.skipped == 1);
   assert(strcmp(res.reason, "error") == 0);
   assert(strstr(res.message, "HTTP 403") != NULL);
   assert(strstr(res.message, "project enrollment is required") != NULL);
   assert(strstr(res.message, "project_not_enrolled") != NULL);
   reset_stub();
}

static void test_exact_retained_integer_tokens(void)
{
   const char *valid[] = {"9007199254740993", "9223372036854775807", "-9223372036854775808",
                          "-9007199254740993", "0"};
   const int64_t expected[] = {INT64_C(9007199254740993), INT64_MAX, INT64_MIN,
                               -INT64_C(9007199254740993), 0};
   for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); ++i)
   {
      cJSON *number = cJSON_Parse(valid[i]);
      int64_t value = 17;
      assert(number && jo_read_i64_token_exact(number, &value) && value == expected[i]);
      if (i < 4)
         assert(!jo_read_i64_exact(number, &value)); /* Portable reader unchanged. */
      cJSON *encoded = jo_i64_value_exact(expected[i]);
      char *wire = cJSON_PrintUnformatted(encoded);
      cJSON *decoded = cJSON_Parse(wire);
      assert(decoded && jo_read_i64_token_exact(decoded, &value) && value == expected[i]);
      cJSON_Delete(decoded);
      free(wire);
      cJSON_Delete(encoded);
      cJSON_Delete(number);
   }
   const char *invalid[] = {"9223372036854775808",
                            "-9223372036854775809",
                            "1.0",
                            "1e0",
                            "-0",
                            "\"+1\"",
                            "\"01\"",
                            "\"-0\"",
                            "null"};
   for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
   {
      cJSON *number = cJSON_Parse(invalid[i]);
      int64_t value = 17;
      assert(number && !jo_read_i64_token_exact(number, &value) && value == 17);
      cJSON_Delete(number);
   }
   cJSON *number = cJSON_CreateNumber(9007199254740993.0);
   int64_t value = 17;
   assert(!jo_read_i64_token_exact(number, &value) && value == 17);
   cJSON_Delete(number);
   number = cJSON_Parse("9007199254740993");
   number->valuedouble = 4; /* Stale original token must not restore old authority. */
   assert(!jo_read_i64_token_exact(number, &value) && value == 17);
   cJSON_Delete(number);
   number = cJSON_CreateNumber(-0.0); /* Existing safe constructed-zero contract. */
   assert(jo_read_i64_token_exact(number, &value) && value == 0);
   cJSON_Delete(number);
   /* Native FieldRef belief is u64; opaque forwarding must not use this i64 reader. */
   const char *temporal = "{\"source\":{\"version\":{\"belief\":18446744073709551615,"
                          "\"operation\":9007199254740993}},\"region\":{"
                          "\"00000000-0000-0000-0000-000000000001\":{"
                          "\"start\":1792929600000000001,\"end\":1792929600000000002}}}";
   cJSON *original = cJSON_Parse(temporal);
   cJSON *copy = cJSON_Duplicate(original, 1);
   char *printed = cJSON_PrintUnformatted(copy);
   assert(printed && !strcmp(printed, temporal));
   free(printed);
   cJSON_Delete(copy);
   cJSON_Delete(original);
}

static void test_blast_generations_survive_actual_transport(void)
{
   reset_stub();
   g_remote_mode = 1;
   g_next_get_response =
       "{\"project\":\"p\",\"generation\":9007199254740993,\"freshness\":\"current\","
       "\"resolved\":true,\"dependency_edges\":[{\"identity\":\"dep\",\"project\":\"p\","
       "\"generation\":9223372036854775807,\"freshness\":\"current\",\"provenance\":\"import\","
       "\"confidence\":\"high\"}],\"dependent_edges\":[{\"path\":\"a.c\",\"project\":\"p\","
       "\"generation\":\"9007199254740993\",\"freshness\":\"current\",\"provenance\":\"call\","
       "\"confidence\":\"high\"}]}";
   blast_radius_t out;
   assert(kb_client_index_blast_radius("p", "a.c", &out) == 0);
   assert(out.generation == INT64_C(9007199254740993));
   assert(out.dependency_count == 1 && out.dependency_meta[0].generation == INT64_MAX);
   assert(out.dependent_count == 1 &&
          out.dependent_meta[0].generation == INT64_C(9007199254740993));
   /* Actual upstream HTTP response encoder -> HTTP client, for all three fields. */
   cJSON *produced = cJSON_CreateObject();
   code_blast_radius_json_fields(produced, &out);
   char *produced_wire = cJSON_PrintUnformatted(produced);
   cJSON_Delete(produced);
   const char *original_wire = g_next_get_response;
   g_next_get_response = produced_wire;
   assert(kb_client_index_blast_radius("p", "a.c", &out) == 0 &&
          out.generation == INT64_C(9007199254740993) &&
          out.dependency_meta[0].generation == INT64_MAX &&
          out.dependent_meta[0].generation == INT64_C(9007199254740993));
   free(produced_wire);
   g_next_get_response = original_wire;
   cJSON *response = cJSON_Parse(g_next_get_response);
   char why[64];
   cJSON_ReplaceItemInObjectCaseSensitive(response, "generation",
                                          cJSON_CreateNumber(9007199254740992.0));
   assert(!kb_client_index_blast_response_valid(response, why, sizeof(why)));
   const char *invalid[] = {"0", "-1", "1.5", "1e0", "9223372036854775808"};
   for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
   {
      cJSON_ReplaceItemInObjectCaseSensitive(response, "generation", cJSON_Parse(invalid[i]));
      char *wire = cJSON_PrintUnformatted(response);
      g_next_get_response = wire;
      assert(kb_client_index_blast_radius("p", "a.c", &out) == -1);
      free(wire);
   }
   cJSON_ReplaceItemInObjectCaseSensitive(response, "generation", cJSON_Parse("9007199254740993"));
   cJSON *dependency =
       cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(response, "dependency_edges"), 0);
   cJSON *dependent =
       cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(response, "dependent_edges"), 0);
   cJSON *edges[] = {dependency, dependent};
   for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); ++i)
   {
      cJSON_ReplaceItemInObjectCaseSensitive(edges[i], "generation",
                                             cJSON_Parse("9223372036854775808"));
      assert(!kb_client_index_blast_response_valid(response, why, sizeof(why)));
      cJSON_ReplaceItemInObjectCaseSensitive(edges[i], "generation",
                                             cJSON_Parse("9007199254740993"));
      assert(kb_client_index_blast_response_valid(response, why, sizeof(why)));
   }
   cJSON_Delete(response);
   reset_stub();
}

static void test_graph_sync_generation_roundtrip(void)
{
   const char *valid[] = {"7", "9007199254740993", "9223372036854775807", "\"9007199254740993\""};
   const int64_t expected[] = {7, INT64_C(9007199254740993), INT64_MAX, INT64_C(9007199254740993)};
   for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); ++i)
   {
      char response[256];
      snprintf(response, sizeof(response),
               "{\"status\":\"ok\",\"project\":\"p\","
               "\"generation_id\":%s,\"edge_count\":0}",
               valid[i]);
      g_next_action_response = response;
      kb_client_graph_sync_result_t out;
      assert(kb_client_graph_sync_code("p", &out) == 0 && out.ok &&
             out.generation_id == expected[i] && out.edge_count == 0);
      cJSON *encoded = jo_i64_value_exact(out.generation_id);
      assert((expected[i] == 7 && cJSON_IsNumber(encoded)) ||
             (expected[i] != 7 && cJSON_IsString(encoded)));
      char *wire = cJSON_PrintUnformatted(encoded);
      cJSON *decoded = cJSON_Parse(wire);
      int64_t reread;
      assert(jo_read_i64_token_exact(decoded, &reread) && reread == expected[i]);
      free(wire);
      cJSON_Delete(decoded);
      cJSON_Delete(encoded);
      cJSON *request = cJSON_CreateObject();
      cJSON_AddStringToObject(request, "project", "p");
      assert(handle_graph_sync_code(NULL, NULL, request) == 0);
      cJSON *sent = cJSON_Parse(g_server_wire);
      assert(sent &&
             jo_read_i64_token_exact(cJSON_GetObjectItemCaseSensitive(sent, "generation_id"),
                                     &reread) &&
             reread == expected[i]);
      cJSON_Delete(sent);
      cJSON_Delete(request);
      /* Full real KB response producer -> actual client -> real server handler. */
      g_actual_graph_producer = 1;
      g_producer_generation = expected[i];
      request = cJSON_CreateObject();
      cJSON_AddStringToObject(request, "project", "p");
      assert(handle_graph_sync_code(NULL, NULL, request) == 0);
      sent = cJSON_Parse(g_server_wire);
      assert(sent &&
             jo_read_i64_token_exact(cJSON_GetObjectItemCaseSensitive(sent, "generation_id"),
                                     &reread) &&
             reread == expected[i]);
      cJSON_Delete(sent);
      cJSON_Delete(request);
      g_actual_graph_producer = 0;
   }
   free(g_upstream_wire);
   g_upstream_wire = NULL;
   free(g_server_wire);
   g_server_wire = NULL;
   const char *invalid[] = {"0", "-1", "1.5", "1e0", "9223372036854775808"};
   for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
   {
      char response[256];
      snprintf(response, sizeof(response),
               "{\"status\":\"ok\",\"generation_id\":%s,"
               "\"edge_count\":0}",
               invalid[i]);
      g_next_action_response = response;
      kb_client_graph_sync_result_t out;
      assert(kb_client_graph_sync_code("p", &out) == -1 && !out.ok);
   }
   g_next_action_response = "{\"status\":\"ok\",\"generation_id\":7,\"edge_count\":-1}";
   kb_client_graph_sync_result_t out;
   assert(kb_client_graph_sync_code("p", &out) == -1 && !out.ok);
   g_next_action_response = "{}";
}

int main(void)
{
   test_local_mode_no_files_array();
   test_remote_mode_pushes_files();
   test_remote_mode_empty_dir();
   test_a_pending_seal_is_repeated_until_it_publishes();
   test_remote_mode_batches_large_tree();
   test_remote_mode_missing_args();
   test_scan_refusal_preserves_kb_error();
   test_exact_retained_integer_tokens();
   test_blast_generations_survive_actual_transport();
   test_graph_sync_generation_roundtrip();
   printf("kb_client_index_remote: all tests passed\n");
   return 0;
}
