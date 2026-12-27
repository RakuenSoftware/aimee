/* kb_http_maintenance.c: /v1/maintenance HTTP route handlers split out of
 * kb_http.c (repair, reconcile, clear, and generation-fenced project purge). */
#include "kb_http_maintenance.h"
#include "kb_http_common.h"
#include "kb_http_json.h"
#include "kb_http.h"
#include "kb.h"
#include "kb_curator_queue.h"
#include "kb_service.h"
#include "kb_service_kb.h"
#include "config.h"
#include "log.h"
#include "cJSON.h"
#include "modules/kb/c/kb_service_backend.h"
#include "modules/kb/c/lifecycle.h"
#include "modules/kb/c/code_index.h"
#include "modules/kb/c/kb_vectors.h"
#include "modules/kb/c/vector_index_ops.h"
#include "modules/kb/c/kb_runtime_state.h"
#include "modules/kb/c/pgvec_kb_service.h"
#include "modules/kb/c/pgvec_transport.h"
#include "modules/kb/c/sketch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Append one purge fan-out store outcome: a plain count on success (0 for the
 * primitives that report no count), {"error":...} on failure. A failing store
 * clears *all_ok but never stops the fan-out. */
static void purge_store_add(cJSON *stores, const char *name, int rc, int *all_ok)
{
   if (rc < 0)
   {
      cJSON *e = cJSON_CreateObject();
      if (e)
         cJSON_AddStringToObject(e, "error", "delete failed");
      cJSON_AddItemToObject(stores, name, e);
      *all_ok = 0;
      return;
   }
   cJSON_AddNumberToObject(stores, name, rc);
}

/* Parse the shared purge-route body {project, generation, purge_id}. Returns 0
 * on success; otherwise writes a 400 body and returns -1. Generation/purge_id
 * become the space-separated fence value, so embedded spaces are rejected. */
static int purge_body_parse(const char *body, char *project, size_t project_cap, char *generation,
                            size_t generation_cap, char *purge_id, size_t purge_id_cap,
                            char *out_buf, int out_cap)
{
   project[0] = generation[0] = purge_id[0] = '\0';
   if (!kb_http_json_str(body, "project", project, project_cap) || !project[0])
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"missing project\"}");
      return -1;
   }
   if (!kb_http_json_str(body, "generation", generation, generation_cap) || !generation[0] ||
       strchr(generation, ' '))
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"missing or invalid generation\"}");
      return -1;
   }
   if (!kb_http_json_str(body, "purge_id", purge_id, purge_id_cap) || !purge_id[0] ||
       strchr(purge_id, ' '))
   {
      snprintf(out_buf, (size_t)out_cap, "{\"error\":\"missing or invalid purge_id\"}");
      return -1;
   }
   return 0;
}

/* Current fence rendered as its stored "generation purge_id" value (empty when
 * no fence row exists) — echoed by heartbeat/finalize/cancel mismatch paths. */
static void purge_fence_current(const char *project, char *out, size_t out_cap)
{
   char gen[128] = "", pid[128] = "";
   out[0] = '\0';
   if (kb_store_kb_purge_fence_read(project, gen, sizeof(gen), pid, sizeof(pid), NULL) == 1)
      snprintf(out, out_cap, "%s %s", gen, pid);
}

int kb_http_maintenance_route(const char *method, const char *path, const char *body, char *out_buf,
                              int out_cap)
{
   /* POST /v1/maintenance/repair */
   if (strcmp(path, "/v1/maintenance/repair") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      char kb_path[4096] = "";
      char project[256] = "";
      char embed_cmd[256] = "";
      if (!kb_http_json_str(body, "path", kb_path, sizeof(kb_path)) || !kb_path[0])
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"missing path\"}");
         return 400;
      }
      if (!kb_http_json_str(body, "project", project, sizeof(project)) || !project[0])
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"missing project\"}");
         return 400;
      }
      (void)kb_http_json_str(body, "embedding_command", embed_cmd, sizeof(embed_cmd));
      if (!embed_cmd[0])
      {
         snprintf(embed_cmd, sizeof(embed_cmd), "%s", config_embedder_command_current(NULL));
      }
      int kb_embed_dim = kb_store_embedding_dim();
      if (kb_embed_dim <= 0 || kb_embed_dim > EMBED_MAX_DIM)
         kb_embed_dim = 1024;
      if (pgvec_kb_service_ensure_kb_collection(kb_embed_dim) != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"vector store unavailable\"}");
         return 503;
      }
      if (!kb_store_is_initialized())
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"knowledge store unavailable\"}");
         return 503;
      }
      /* Repair queues for the same reason build does: it embeds, and embedding is
       * asynchronous, full stop. force=1 is preserved as the queued job's force flag. */
      kb_stats_t stats;
      memset(&stats, 0, sizeof(stats));
      if (kb_store_kb_ingest_queue_enqueue(project, kb_path, "", 1,
                                           KB_STORE_KB_INGEST_PRIO_INTERACTIVE) < 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"could not queue knowledge repair\"}");
         return 503;
      }
      cJSON *resp = cJSON_CreateObject();
      if (!resp)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"out of memory\"}");
         return 500;
      }
      cJSON_AddStringToObject(resp, "status", "ok");
      cJSON_AddStringToObject(resp, "project", project);
      cJSON_AddNumberToObject(resp, "files_scanned", stats.files_scanned);
      cJSON_AddNumberToObject(resp, "files_indexed", stats.files_indexed);
      cJSON_AddNumberToObject(resp, "files_skipped", stats.files_skipped);
      cJSON_AddNumberToObject(resp, "files_removed", stats.files_removed);
      cJSON_AddNumberToObject(resp, "chunks_added", stats.chunks_added);
      cJSON_AddNumberToObject(resp, "chunks_removed", stats.chunks_removed);
      cJSON_AddNumberToObject(resp, "embeddings_added", stats.embeddings_added);
      return kb_http_emit(resp, out_buf, out_cap, 200);
   }

   /* POST /v1/maintenance/reconcile */
   if (strcmp(path, "/v1/maintenance/reconcile") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      int dry_run = kb_http_json_bool(body, "dry_run", 0);
      pgvec_kb_service_reconcile_result_t reconcile;
      memset(&reconcile, 0, sizeof(reconcile));
      if (pgvec_kb_service_reconcile_orphans(kb_store_kb_service_kb_document_exists, dry_run,
                                             &reconcile) != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"reconcile failed\"}");
         return 500;
      }
      snprintf(out_buf, (size_t)out_cap,
               "{\"status\":\"ok\",\"rc\":%d,\"dry_run\":%s,"
               "\"kb\":{\"kept\":%lld,\"pruned\":%lld}}",
               reconcile.rc, dry_run ? "true" : "false", (long long)reconcile.kb_kept,
               (long long)reconcile.kb_pruned);
      return 200;
   }

   /* POST /v1/maintenance/clear */
   if (strcmp(path, "/v1/maintenance/clear") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      char project[256] = "";
      if (!kb_http_json_str(body, "project", project, sizeof(project)) || !project[0])
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"missing project\"}");
         return 400;
      }
      int deleted = kb_store_kb_service_clear_project(project);
      if (deleted < 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"kb clear failed\"}");
         return 500;
      }
      cJSON *resp = cJSON_CreateObject();
      if (!resp)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"out of memory\"}");
         return 500;
      }
      cJSON_AddStringToObject(resp, "status", "ok");
      cJSON_AddStringToObject(resp, "project", project);
      cJSON_AddNumberToObject(resp, "chunks_deleted", deleted);
      return kb_http_emit(resp, out_buf, out_cap, 200);
   }

   /* POST /v1/maintenance/purge-project {project, generation, purge_id, takeover?} */
   if (strcmp(path, "/v1/maintenance/purge-project") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      char project[256], generation[128], purge_id[128];
      if (purge_body_parse(body, project, sizeof(project), generation, sizeof(generation), purge_id,
                           sizeof(purge_id), out_buf, out_cap) != 0)
         return 400;
      int takeover = kb_http_json_bool(body, "takeover", 0);

      char cur_gen[128] = "", cur_pid[128] = "";
      int fence_replaced = 0;
      int arc = kb_store_kb_purge_fence_acquire(project, generation, purge_id, takeover, cur_gen,
                                                sizeof(cur_gen), cur_pid, sizeof(cur_pid),
                                                &fence_replaced);
      if (arc < 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"fence write failed\"}");
         return 500;
      }
      if (arc == 0)
      {
         cJSON *resp = cJSON_CreateObject();
         if (resp)
         {
            cJSON_AddStringToObject(resp, "error", "purge fence held");
            cJSON_AddStringToObject(resp, "generation", cur_gen);
            cJSON_AddStringToObject(resp, "purge_id", cur_pid);
         }
         return kb_http_emit(resp, out_buf, out_cap, 409);
      }

      cJSON *stores = cJSON_CreateObject();
      if (!stores)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"out of memory\"}");
         return 500;
      }
      typedef int (*purge_store_fn)(const char *);
      static const struct
      {
         const char *name;
         purge_store_fn fn;
      } purge_matrix[] = {
          {"chunks", kb_store_kb_service_clear_project},
          {"file_index", kb_store_kb_file_index_delete_project},
          {"vectors", pgvec_kb_vector_delete_project},
          {"code_embeddings", pgvec_code_delete_project},
          {"curator_code_unit_vectors", pgvec_curator_code_unit_delete_project},
          {"canonical_index", kb_store_code_index_project_delete},
          {"code_unit_jobs", kb_curator_code_unit_jobs_delete_project},
          {"pdf_vectors", pgvec_kbpdf_delete_project},
          {"minhash", kb_store_sketch_minhash_signature_delete_project},
      };
      int all_ok = 1, fence_lost = 0;
      for (size_t si = 0; si < sizeof(purge_matrix) / sizeof(purge_matrix[0]); si++)
      {
         purge_store_add(stores, purge_matrix[si].name, purge_matrix[si].fn(project), &all_ok);
         if (si + 1 < sizeof(purge_matrix) / sizeof(purge_matrix[0]) &&
             kb_store_kb_purge_fence_heartbeat(project, generation, purge_id) != 1)
         {
            fence_lost = 1;
            all_ok = 0;
            for (size_t sj = si + 1; sj < sizeof(purge_matrix) / sizeof(purge_matrix[0]); sj++)
            {
               cJSON *e = cJSON_CreateObject();
               if (e)
               {
                  cJSON_AddStringToObject(e, "error", "fence lost");
                  cJSON_AddItemToObject(stores, purge_matrix[sj].name, e);
               }
            }
            aimee_log(LOG_WARN, "kb.purge",
                      "purge-project '%s': fence ownership lost after store '%s' — remaining "
                      "stores aborted",
                      project, purge_matrix[si].name);
            break;
         }
      }

      cJSON *resp = cJSON_CreateObject();
      if (!resp)
      {
         cJSON_Delete(stores);
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"out of memory\"}");
         return 500;
      }
      cJSON_AddStringToObject(resp, "status", "ok");
      cJSON_AddBoolToObject(resp, "ok", all_ok);
      cJSON_AddStringToObject(resp, "project", project);
      cJSON_AddStringToObject(resp, "generation", generation);
      cJSON_AddStringToObject(resp, "purge_id", purge_id);
      cJSON_AddBoolToObject(resp, "fence_replaced", fence_replaced);
      if (fence_lost)
         cJSON_AddBoolToObject(resp, "fence_lost", 1);
      if (fence_replaced)
      {
         cJSON *displaced = cJSON_CreateObject();
         if (displaced)
         {
            cJSON_AddStringToObject(displaced, "generation", cur_gen);
            cJSON_AddStringToObject(displaced, "purge_id", cur_pid);
         }
         cJSON_AddItemToObject(resp, "displaced", displaced);
      }
      cJSON_AddItemToObject(resp, "stores", stores);
      return kb_http_emit(resp, out_buf, out_cap, 200);
   }

   /* POST /v1/maintenance/purge-heartbeat */
   if (strcmp(path, "/v1/maintenance/purge-heartbeat") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      char project[256], generation[128], purge_id[128];
      if (purge_body_parse(body, project, sizeof(project), generation, sizeof(generation), purge_id,
                           sizeof(purge_id), out_buf, out_cap) != 0)
         return 400;
      int rc = kb_store_kb_purge_fence_heartbeat(project, generation, purge_id);
      if (rc < 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"fence heartbeat failed\"}");
         return 500;
      }
      cJSON *resp = cJSON_CreateObject();
      if (resp)
      {
         cJSON_AddStringToObject(resp, "status", "ok");
         cJSON_AddBoolToObject(resp, "refreshed", rc == 1);
         if (rc != 1)
         {
            char fence[280] = "";
            purge_fence_current(project, fence, sizeof(fence));
            cJSON_AddStringToObject(resp, "fence", fence);
         }
      }
      return kb_http_emit(resp, out_buf, out_cap, 200);
   }

   /* POST /v1/maintenance/purge-finalize | purge-cancel */
   if (strcmp(path, "/v1/maintenance/purge-finalize") == 0 ||
       strcmp(path, "/v1/maintenance/purge-cancel") == 0)
   {
      if (strcmp(method, "POST") != 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"method not allowed\"}");
         return 405;
      }
      char project[256], generation[128], purge_id[128];
      if (purge_body_parse(body, project, sizeof(project), generation, sizeof(generation), purge_id,
                           sizeof(purge_id), out_buf, out_cap) != 0)
         return 400;
      int rc = kb_store_kb_purge_fence_clear(project, generation, purge_id);
      if (rc < 0)
      {
         snprintf(out_buf, (size_t)out_cap, "{\"error\":\"fence clear failed\"}");
         return 500;
      }
      cJSON *resp = cJSON_CreateObject();
      if (resp)
      {
         cJSON_AddStringToObject(resp, "status", "ok");
         cJSON_AddBoolToObject(resp, "cleared", rc == 1);
         if (rc != 1)
         {
            char fence[280] = "";
            purge_fence_current(project, fence, sizeof(fence));
            LOG_WARN("kb_http",
                     "%s: fence mismatch for project '%s' (presented %s %s, current '%s') — no-op",
                     path, project, generation, purge_id, fence);
            cJSON_AddStringToObject(resp, "fence", fence);
         }
      }
      return kb_http_emit(resp, out_buf, out_cap, 200);
   }

   return -1;
}
