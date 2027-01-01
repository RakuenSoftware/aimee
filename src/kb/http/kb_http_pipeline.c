/* kb_http_pipeline.c: ingest, pipeline, queue, jobs, entities, docs,
 * review, releases, and reflection HTTP route dispatchers. */
#include "json_fluent.h"
#include "aimee.h"
#include "config.h"
#include "kb_http.h"
#include "kb_http_common.h"
#include "kb_http_ingest.h"
#include "kb_http_jobs.h"
#include "kb_http_json.h"
#include "kb_http_pipeline.h"
#include "kb_http_reflections.h"
#include "kb_http_releases.h"
#include "kb_http_search.h"
#include "kb_scope.h"
#include "kb_service.h"
#include "kb_service_kb.h"
#include "modules/kb/c/corpus_jobs.h"
#include "modules/kb/c/kb_service_backend.h"
#include "modules/kb/c/kb_vectors.h"
#include "modules/kb/c/lifecycle.h"
#include "modules/kb/c/pgvec_kb_service.h"
#include "modules/kb/c/pgvec_transport.h"
#include "modules/kb/c/vector_index_ops.h"
#include <aimee/workspace/workspace.h>
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern kb_service_ctx_t *g_kb_ctx;
int kb_dispatch_action_json(const char *action, const char *body, int body_len, char *out_buf,
                            int out_cap);

static int kb_http_vector_upsert_document(int64_t document_id, const float *vec, int dim,
                                          const char *payload_json, void *ctx)
{
   (void)ctx;
   return pgvec_kb_vector_upsert_document(document_id, vec, dim, payload_json);
}

static const char *kb_http_queue_state(const kb_store_kb_service_async_queue_stats_t *stats)
{
   if (stats->running > 0)
      return "running";
   if (stats->pending > 0)
      return "queued";
   if (stats->failed > 0)
      return "failed";
   return "idle";
}

static void kb_http_corpus_pipeline_json(char *out_buf, int out_cap,
                                         const kb_store_corpus_pipeline_stats_t *stats)
{
   cJSON *root = cJSON_CreateObject();
   cJSON_AddStringToObject(
       root, "state",
       stats->failed > 0 ? "failed" : (stats->pending + stats->running > 0 ? "active" : "idle"));
   if (stats->processed > 0)
      cJSON_AddNumberToObject(root, "processed", stats->processed);
   /* ALWAYS emitted, including zero. "processed: 14, failed: 0" read as a fully
    * processed document when eight of those fourteen transitions did nothing; an
    * absent field would leave the same impression for anyone who did not know to
    * look for it. See kb_store_corpus_pipeline_stats_t.skipped. */
   cJSON_AddNumberToObject(root, "skipped", stats->skipped);
   cJSON_AddNumberToObject(root, "pending", stats->pending);
   cJSON_AddNumberToObject(root, "running", stats->running);
   cJSON_AddNumberToObject(root, "done", stats->complete);
   cJSON_AddNumberToObject(root, "failed", stats->failed);
   cJSON_AddNumberToObject(root, "total", stats->total);
   cJSON *stages = cJSON_AddArrayToObject(root, "stages");
   kb_store_corpus_pipeline_stage_count_t rows[64];
   int n = kb_store_corpus_pipeline_stage_counts(rows, 64);
   for (int i = 0; i < n; i++)
   {
      cJSON *row = cJSON_CreateObject();
      cJSON_AddStringToObject(row, "stage", rows[i].stage);
      cJSON_AddStringToObject(row, "status", rows[i].stage_status);
      cJSON_AddNumberToObject(row, "count", rows[i].count);
      cJSON_AddItemToArray(stages, row);
   }
   char *json = cJSON_PrintUnformatted(root);
   cJSON_Delete(root);
   snprintf(out_buf, (size_t)out_cap, "%s", json ? json : "{\"error\":\"out of memory\"}");
   free(json);
}

static int kb_http_enqueue_workspace_projects(const char *workspace, int force,
                                              char (*projects)[MAX_PATH_LEN])
{
   int queued = 0;
   int n = workspace_discover_projects(workspace, 3, projects, MAX_DISCOVERED_PROJECTS);
   for (int i = 0; i < n; i++)
   {
      char pname[256];
      char pws[256];
      if (workspace_repo_index_keys(projects[i], workspace, pname, sizeof(pname), pws,
                                    sizeof(pws)) != 0)
         continue;
      if (force)
      {
         pgvec_kb_vector_delete_current_project(pname);
         kb_store_kb_service_clear_current_project(pname);
         kb_store_kb_file_index_delete_current_project(pname);
      }
      kb_store_kb_ingest_queue_enqueue(pname, projects[i], pws, force,
                                       KB_STORE_KB_INGEST_PRIO_INTERACTIVE);
      queued++;
   }
   return queued;
}

int kb_http_pipeline_route(const char *method, const char *path, const char *body,
                           const char *scope_kind, char *out_buf, int out_cap)
{
   /* POST /v1/ingest */
   if (strcmp(path, "/v1/ingest") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      if (!kb_store_is_initialized())
      {
         snprintf(out_buf, (size_t)out_cap,
                  "{\"error\":\"failed to open knowledge service store\"}");
         return 503;
      }

      char workspace[MAX_PATH_LEN] = "";
      (void)kb_http_json_str(body, "workspace", workspace, sizeof(workspace));
      int force = kb_http_json_bool(body, "force", 0);
      int use_all = !workspace[0] || strcmp(workspace, "all") == 0;

      /* An absent or "all" workspace names NO scope, so the scope layer above
       * has nothing to deny against — and with force:true this clears the
       * vectors, kb rows and file index of every project in every configured
       * workspace. A scoped credential must not reach that: same rule as
       * "a scoped credential cannot search all projects" on /v1/search.
       * A `service` credential MAY: indexing the whole deployment is the job it
       * exists for, and it is still refused every administrative route. */
      if (use_all && scope_kind && scope_kind[0] && strcmp(scope_kind, KB_SCOPE_KIND_SERVICE) != 0)
      {
         snprintf(out_buf, (size_t)out_cap,
                  "{\"error\":\"forbidden: a scoped credential cannot ingest all projects; "
                  "name a workspace\"}");
         return 403;
      }

      char(*projects)[MAX_PATH_LEN] = calloc(MAX_DISCOVERED_PROJECTS, MAX_PATH_LEN);
      if (!projects)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"out of memory\"}");
         return 500;
      }

      int total_queued = 0;
      if (!use_all)
      {
         total_queued += kb_http_enqueue_workspace_projects(workspace, force, projects);
      }
      else
      {
         for (int w = 0; w < config_workspace_count(); w++)
            total_queued +=
                kb_http_enqueue_workspace_projects(config_workspaces(w), force, projects);
      }
      free(projects);

      if (g_kb_ctx)
         kb_worker_notify(g_kb_ctx);

      snprintf(out_buf, (size_t)out_cap,
               "{\"status\":\"ok\",\"projects_queued\":%d,\"message\":\"%s queued for %d "
               "project(s). Run `aimee kb ingest status` to monitor.\"}",
               total_queued, force ? "Force re-index" : "Incremental ingest", total_queued);
      return 202;
   }

   /* GET /v1/ingest/status */
   if (strcmp(path, "/v1/ingest/status") == 0)
   {
      if (strcmp(method, "GET") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      char *json = kb_service_ingest_status_json();
      if (!json)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"ingest status unavailable\"}");
         return 503;
      }
      snprintf(out_buf, (size_t)out_cap, "%s", json);
      free(json);
      return 200;
   }

   /* GET /v1/workers */
   if (strcmp(path, "/v1/workers") == 0)
   {
      if (strcmp(method, "GET") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      if (!g_kb_ctx)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"workers unavailable\"}");
         return 503;
      }
      char *json = kb_service_workers_json(g_kb_ctx);
      if (!json)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"workers unavailable\"}");
         return 503;
      }
      snprintf(out_buf, (size_t)out_cap, "%s", json);
      free(json);
      return 200;
   }

   /* GET /v1/pipeline/status */
   if (strcmp(path, "/v1/pipeline/status") == 0)
   {
      if (strcmp(method, "GET") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      kb_store_kb_service_async_queue_stats_t stats;
      if (kb_store_kb_service_async_queue_status(&stats) != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"queue unavailable\"}");
         return 503;
      }
      snprintf(out_buf, (size_t)out_cap,
               "{\"state\":\"%s\",\"queue_depth\":%d,\"active_jobs\":[],"
               "\"queue\":{\"pending\":%d,\"running\":%d,\"done\":%d,\"failed\":%d,"
               "\"total\":%d}}",
               kb_http_queue_state(&stats), stats.pending + stats.running, stats.pending,
               stats.running, stats.done, stats.failed, stats.total);
      return 200;
   }

   /* GET /v1/corpus/pipeline/status */
   if (strcmp(path, "/v1/corpus/pipeline/status") == 0)
   {
      if (strcmp(method, "GET") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      kb_store_corpus_pipeline_stats_t stats;
      if (kb_store_corpus_pipeline_status(&stats) != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"corpus pipeline unavailable\"}");
         return 503;
      }
      kb_http_corpus_pipeline_json(out_buf, out_cap, &stats);
      return 200;
   }

   /* POST /v1/corpus/pipeline/drain */
   if (strcmp(path, "/v1/corpus/pipeline/drain") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      int limit = kb_http_json_int(body, "limit", 0);
      if (limit < 0)
         limit = 0;
      kb_store_corpus_pipeline_stats_t stats;
      if (kb_store_corpus_pipeline_drain(limit, &stats) != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"corpus pipeline drain failed\"}");
         return 500;
      }
      kb_http_corpus_pipeline_json(out_buf, out_cap, &stats);
      return 200;
   }

   /* POST /v1/drain */
   if (strcmp(path, "/v1/drain") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      char embed_cmd[256] = "";
      (void)kb_http_json_str(body, "embedding_command", embed_cmd, sizeof(embed_cmd));
      if (!embed_cmd[0])
         snprintf(embed_cmd, sizeof(embed_cmd), "%s", config_embedder_command_current(NULL));
      int timeout = kb_http_json_int(body, "timeout", 0);
      if (timeout < 0)
         timeout = 0;

      kb_store_kb_service_async_queue_stats_t stats;
      int rc = kb_store_kb_service_async_queue_drain(session_id(), embed_cmd, timeout,
                                                     pgvec_kb_vector_collection_name(),
                                                     kb_http_vector_upsert_document, NULL, &stats);
      if (rc != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"queue drain failed\"}");
         return 500;
      }
      snprintf(out_buf, (size_t)out_cap,
               "{\"state\":\"%s\",\"processed\":%d,\"pending\":%d,\"running\":%d,"
               "\"done\":%d,\"failed\":%d,\"total\":%d}",
               kb_http_queue_state(&stats), stats.processed, stats.pending, stats.running,
               stats.done, stats.failed, stats.total);
      return 200;
   }

   return -1;
}

int kb_http_content_route(const char *method, const char *path, const char *query_string,
                          const char *body, int body_len, char *out_buf, int out_cap)
{
   /* GET /v1/jobs/{id} */
   if (strncmp(path, "/v1/jobs/", 9) == 0 && path[9])
   {
      if (strcmp(method, "GET") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      return handle_get_job_status(path, out_buf, out_cap);
   }

   /* POST /v1/entities/search (must match before GET /v1/entities/{id}) */
   if (strcmp(path, "/v1/entities/search") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      char query[512] = "";
      if (!kb_http_json_str(body, "query", query, sizeof(query)) || !query[0])
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"missing query\"}");
         return 400;
      }
      int limit = kb_http_json_int(body, "limit", 10);
      if (limit < 1)
         limit = 1;
      if (limit > 50)
         limit = 50;

      cJSON *request = cJSON_CreateObject();
      cJSON_AddStringToObject(request, "query", query);
      cJSON_AddNumberToObject(request, "limit", limit);
      char *encoded = cJSON_PrintUnformatted(request);
      cJSON_Delete(request);
      if (!encoded)
         return 500;
      int status = kb_dispatch_action_json("memory.search_graph", encoded, (int)strlen(encoded),
                                           out_buf, out_cap);
      free(encoded);
      if (status != 200)
         return status;
      cJSON *response = cJSON_Parse(out_buf);
      cJSON *relations = cJSON_GetObjectItemCaseSensitive(response, "relations");
      if (strcmp(jo_cstr(response, "status"), "ok") || !cJSON_IsArray(relations))
      {
         status = strcmp(jo_cstr(response, "kind"), "forbidden") == 0 ? 403 : 503;
         cJSON_Delete(response);
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"entity search unavailable\"}");
         return status;
      }
      cJSON *result = cJSON_CreateObject(), *entities = cJSON_AddArrayToObject(result, "entities");
      cJSON *relation;
      cJSON_ArrayForEach(relation, relations)
      {
         cJSON *entity = cJSON_CreateObject();
         cJSON_AddStringToObject(entity, "entity", jo_cstr(relation, "src_entity"));
         cJSON_AddStringToObject(entity, "kind", "");
         cJSON_AddStringToObject(entity, "summary", jo_cstr(relation, "fact_text"));
         cJSON_AddNumberToObject(entity, "score", jo_num(relation, "weight", 0));
         cJSON_AddItemToArray(entities, entity);
      }
      cJSON_AddNullToObject(result, "next_cursor");
      cJSON_Delete(response);
      return kb_http_emit(result, out_buf, out_cap, 200);
   }

   /* GET /v1/entities/{id} */
   {
      char seg0[32] = "", seg1[32] = "", seg2[256] = "", seg3[32] = "";
      kb_http_path_seg(path, 0, seg0, sizeof(seg0));
      kb_http_path_seg(path, 1, seg1, sizeof(seg1));
      kb_http_path_seg(path, 2, seg2, sizeof(seg2));
      kb_http_path_seg(path, 3, seg3, sizeof(seg3));

      if (strcmp(seg0, "v1") == 0 && strcmp(seg1, "entities") == 0 && seg2[0] && !seg3[0])
      {
         if (strcmp(method, "GET") != 0)
         {
            snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
            return 405;
         }
         cJSON *request = cJSON_CreateObject();
         cJSON_AddStringToObject(request, "entity", seg2);
         char *encoded = cJSON_PrintUnformatted(request);
         cJSON_Delete(request);
         if (!encoded)
            return 500;
         int status = kb_dispatch_action_json("memory.entity_profile", encoded,
                                              (int)strlen(encoded), out_buf, out_cap);
         free(encoded);
         if (status != 200)
            return status;
         cJSON *response = cJSON_Parse(out_buf);
         cJSON *profile = cJSON_GetObjectItemCaseSensitive(response, "profile");
         if (strcmp(jo_cstr(response, "status"), "ok") || !cJSON_IsObject(profile))
         {
            status = strcmp(jo_cstr(response, "kind"), "not_found") == 0   ? 404
                     : strcmp(jo_cstr(response, "kind"), "forbidden") == 0 ? 403
                                                                           : 503;
            cJSON_Delete(response);
            snprintf(out_buf, (size_t)out_cap, "{\"error\":\"%s\"}",
                     status == 404 ? "not found" : "entity lookup unavailable");
            return status;
         }
         cJSON *result = cJSON_CreateObject();
         cJSON_AddStringToObject(result, "entity", jo_cstr(profile, "entity"));
         cJSON_AddStringToObject(result, "kind", "");
         cJSON_AddStringToObject(result, "summary", jo_cstr(profile, "summary"));
         cJSON_AddArrayToObject(result, "facts");
         cJSON_AddArrayToObject(result, "tags");
         cJSON_AddStringToObject(result, "updated_at", "");
         cJSON_Delete(response);
         return kb_http_emit(result, out_buf, out_cap, 200);
      }
   }

   /* ── Phase 3: Ingest API routes ──────────────────────────────────────── */
   if (strcmp(path, "/v1/docs") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      return handle_post_docs(body, body_len, out_buf, out_cap);
   }
   if (strcmp(path, "/v1/docs/manifest") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      return handle_post_docs_manifest(body, body_len, out_buf, out_cap);
   }
   if (strcmp(path, "/v1/review") == 0)
   {
      if (strcmp(method, "GET") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      return handle_get_review(query_string, out_buf, out_cap);
   }
   if (strcmp(path, "/v1/releases/active") == 0)
   {
      if (strcmp(method, "GET") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      return handle_get_active_release(out_buf, out_cap);
   }
   if (strcmp(path, "/v1/releases") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      return handle_post_releases(body, body_len, out_buf, out_cap);
   }

   {
      char seg0[32] = "", seg1[32] = "", seg2[256] = "", seg3[64] = "";
      kb_http_path_seg(path, 0, seg0, sizeof(seg0));
      kb_http_path_seg(path, 1, seg1, sizeof(seg1));
      kb_http_path_seg(path, 2, seg2, sizeof(seg2));
      kb_http_path_seg(path, 3, seg3, sizeof(seg3));
      /* GET /v1/docs/{id} or DELETE /v1/docs/{id} */
      if (strcmp(seg0, "v1") == 0 && strcmp(seg1, "docs") == 0 && seg2[0] && !seg3[0])
      {
         if (strcmp(method, "GET") == 0)
            return handle_get_doc(seg2, out_buf, out_cap);
         if (strcmp(method, "DELETE") == 0)
            return handle_delete_doc(seg2, out_buf, out_cap);
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      /* POST /v1/review/{id}/accept or /reject */
      if (strcmp(seg0, "v1") == 0 && strcmp(seg1, "review") == 0 && seg2[0] && seg3[0])
      {
         if (strcmp(method, "POST") != 0)
         {
            snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
            return 405;
         }
         if (strcmp(seg3, "accept") == 0)
            return handle_post_review_accept(seg2, body, body_len, out_buf, out_cap);
         if (strcmp(seg3, "reject") == 0)
            return handle_post_review_reject(seg2, body, body_len, out_buf, out_cap);
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"not found\"}");
         return 404;
      }
      /* POST /v1/releases/{id}/promote or /rollback */
      if (strcmp(seg0, "v1") == 0 && strcmp(seg1, "releases") == 0 && seg2[0] && seg3[0])
      {
         if (strcmp(method, "POST") != 0)
         {
            snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
            return 405;
         }
         if (strcmp(seg3, "promote") == 0)
            return handle_post_promote(seg2, out_buf, out_cap);
         if (strcmp(seg3, "rollback") == 0)
            return handle_post_rollback(seg2, body, body_len, out_buf, out_cap);
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"not found\"}");
         return 404;
      }
   }

   /* ── Phase 6: Reflection HTTP surface ───────────────────────────────────── */
   if (strcmp(path, "/v1/reflections") == 0 && strcmp(method, "POST") == 0)
      return handle_post_reflections(body, body_len, out_buf, out_cap);
   if (strcmp(path, "/v1/reflections") == 0 && strcmp(method, "GET") == 0)
      return handle_get_reflections(query_string, out_buf, out_cap);
   if (strcmp(path, "/v1/feedback/in-session") == 0 && strcmp(method, "POST") == 0)
      return handle_post_feedback_in_session(body, body_len, out_buf, out_cap);

   {
      char seg0[32] = "", seg1[32] = "", seg2[64] = "", seg3[32] = "";
      kb_http_path_seg(path, 0, seg0, sizeof(seg0));
      kb_http_path_seg(path, 1, seg1, sizeof(seg1));
      kb_http_path_seg(path, 2, seg2, sizeof(seg2));
      kb_http_path_seg(path, 3, seg3, sizeof(seg3));

      /* POST /v1/reflections/{id}/accept or /reject */
      if (strcmp(seg0, "v1") == 0 && strcmp(seg1, "reflections") == 0 && seg2[0] && seg3[0])
      {
         if (strcmp(method, "POST") != 0)
         {
            snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
            return 405;
         }
         if (strcmp(seg3, "accept") == 0)
            return handle_post_reflection_accept(seg2, body, body_len, out_buf, out_cap);
         if (strcmp(seg3, "reject") == 0)
            return handle_post_reflection_reject(seg2, body, body_len, out_buf, out_cap);
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"not found\"}");
         return 404;
      }
   }

   return -1;
}
