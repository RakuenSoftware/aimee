/* server_api.c: native /v1 REST resource providers for aimee-server.
 *
 * The server_http listener is kept dependency-light: native resources backed
 * by subsystems (kb_client, memory, …) are exposed through JSON-provider seams
 * that this translation unit wires up at startup (server_native_register),
 * keeping those dependency closures out of server_http.c and its unit test.
 *
 * First native resource: GET /v1/rules — the active collaboration rules,
 * proxied from aimee-kb via kb_client. */
#include "server_http.h"
#include "server_native_primitive.h"
#include "server_native_runtime_helpers.h"
#include "server_http_internal.h" /* request capability context */
#include "server.h"               /* server_active_project_from_cwd */
#pragma weak server_memory_ingest_turn
#pragma weak server_http_identity_session_hdr
extern const char *server_http_identity_session_hdr(void);
#include "kb_client.h"
#include "server_internal.h"
#include "config.h"
#include "working_profile.h" /* working_profile_autoobserve_from_feedback */
#include "agent_config.h"
#include "agent_types.h"
#include <aimee/workspace/workspace.h>
#include "cJSON.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* GET /v1/rules provider: the active collab rules as a heap JSON object
 * ({"epoch":N,"rules":[...]}) or NULL when aimee-kb is unreachable. The route
 * frees the returned string. */
static char *rules_provider(void)
{
   char *absent = server_kb_required_error("rules");
   if (absent)
      return absent;
   return kb_client_collab_rules_list_active_json();
}

/* GET /v1/dashboard/memory provider: memory subsystem stats as a heap JSON
 * object, or NULL when aimee-kb is unreachable. The route frees it. */
static char *dashboard_memory_provider(void)
{
   char *absent = server_kb_required_error("the memory dashboard");
   if (absent)
      return absent;
   return kb_client_dashboard_memory_stats_json();
}

/* GET /v1/dashboard/reminders provider: reminders as a heap JSON object. */
static char *dashboard_reminders_provider(void)
{
   char *absent = server_kb_required_error("reminders");
   if (absent)
      return absent;
   return kb_client_dashboard_reminders_json();
}

/* GET /v1/kb/status provider: kb/vector status as a heap JSON object. */
static char *kb_status_provider(void)
{
   if (!kb_client_connection_configured())
      return strdup("{\"status\":\"not_configured\",\"configured\":false,\"detail\":\"no KB is "
                    "connected; personal memory is served by this Server\"}");
   return kb_client_status_json();
}

/* The runtime is the thin client's sole discovery endpoint. Fold the KB's
 * independently registered one-surface modules into that projection. */
static char *kb_agent_surfaces_provider(void)
{
   return kb_client_agent_surfaces_json();
}

/* GET /v1/kb/curator provider: the curator observability block (§4). */
static char *kb_curator_provider(void)
{
   char *absent = server_kb_required_error("the KB curator");
   if (absent)
      return absent;
   return kb_client_curator_json();
}

/* GET /v1/roadmap provider: the roadmap list as a heap JSON object. */
static char *roadmap_provider(void)
{
   char *absent = server_kb_required_error("the roadmap");
   if (absent)
      return absent;
   return kb_client_roadmap_list_json();
}

/* GET /v1/curiosity provider: open curiosity items (all states, capped). */
static char *curiosity_provider(void)
{
   char *absent = server_kb_required_error("curiosity items");
   if (absent)
      return absent;
   return kb_client_curiosity_list_json(NULL, 50);
}

/* GET /v1/notes provider: notes list (all tags, capped). */
static char *notes_list_provider(void)
{
   char *absent = server_kb_required_error("notes");
   if (absent)
      return absent;
   return kb_client_note_list_json(NULL, 50);
}

/* GET /v1/agents provider: the configured agents + default, built server-side
 * from agent config (not a kb proxy). Shape:
 *   {"default":"<name>","agents":[{"name","provider","model","enabled","roles":[...]}]}
 * A missing file is a first-run 404, while an existing config that cannot be
 * loaded is a 503. Neither is an upstream gateway failure. */
static char *agents_provider(void)
{
   agent_config_t acfg;
   if (agent_load_config(&acfg) != 0)
   {
      const char *path = agent_config_path();
      errno = 0;
      int missing = path && access(path, F_OK) != 0 && errno == ENOENT;
      cJSON *err = cJSON_CreateObject();
      if (!err)
         return NULL;
      cJSON_AddStringToObject(err, "status", "error");
      cJSON_AddStringToObject(
          err, "message",
          missing ? "no agents are configured yet: choose a provider in the setup wizard"
                  : "agent configuration exists but could not be loaded");
      cJSON_AddStringToObject(err, "kind", missing ? "not_found" : "unavailable");
      cJSON_AddNumberToObject(err, "http_status", missing ? 404 : 503);
      char *s = cJSON_PrintUnformatted(err);
      cJSON_Delete(err);
      return s;
   }
   cJSON *root = cJSON_CreateObject();
   if (!root)
      return NULL;
   cJSON_AddStringToObject(root, "default", acfg.default_agent);
   cJSON *arr = cJSON_AddArrayToObject(root, "agents");
   if (!arr)
   {
      cJSON_Delete(root);
      return NULL;
   }
   for (int i = 0; i < acfg.agent_count; i++)
   {
      const agent_t *a = &acfg.agents[i];
      cJSON *o = cJSON_CreateObject();
      if (!o)
         continue;
      cJSON_AddItemToArray(arr, o);
      cJSON_AddStringToObject(o, "name", a->name);
      cJSON_AddStringToObject(o, "provider", a->provider);
      cJSON_AddStringToObject(o, "model", a->model);
      cJSON_AddBoolToObject(o, "enabled", a->enabled);
      cJSON *roles = cJSON_AddArrayToObject(o, "roles");
      for (int r = 0; roles && r < a->role_count; r++)
         cJSON_AddItemToArray(roles, cJSON_CreateString(a->roles[r]));
   }
   char *s = cJSON_PrintUnformatted(root);
   cJSON_Delete(root);
   return s;
}

/* POST /v1/kb/search: parse {query, project?|cwd?|scope, max_results?, format?} and run a
 * knowledge search via aimee-kb. Returns the kb_client JSON envelope verbatim;
 * 400 on a missing query, 502 when aimee-kb is unreachable. */
static int kb_search_handler(const char *body, char *resp, int cap)
{
   cJSON *req = body ? cJSON_Parse(body) : NULL;
   cJSON *jq = req ? cJSON_GetObjectItemCaseSensitive(req, "query") : NULL;
   if (!cJSON_IsString(jq) || !jq->valuestring[0])
   {
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"error\":{\"message\":\"missing `query`\",\"type\":\"invalid_request_error\"}}");
      return 400;
   }

   const cJSON *jp = cJSON_GetObjectItemCaseSensitive(req, "project");
   const cJSON *jc = cJSON_GetObjectItemCaseSensitive(req, "cwd");
   const cJSON *js = cJSON_GetObjectItemCaseSensitive(req, "scope");
   const char *scope = cJSON_IsString(js) ? js->valuestring : "current";
   char resolved_project[MAX_PATH_LEN] = "";
   const char *project = (cJSON_IsString(jp) && jp->valuestring[0]) ? jp->valuestring : NULL;
   int all_projects = strcmp(scope, "all") == 0;
   if ((js && !cJSON_IsString(js)) || (strcmp(scope, "current") != 0 && strcmp(scope, "all") != 0))
   {
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"error\":{\"message\":\"scope must be current or all\","
               "\"type\":\"invalid_scope\"}}");
      return 400;
   }
   if (all_projects)
   {
      if ((g_rpc_conn_caps & CAP_CROSS_SCOPE_READ) == 0)
      {
         cJSON_Delete(req);
         snprintf(resp, (size_t)cap,
                  "{\"error\":{\"message\":\"scope=all requires operator authority\","
                  "\"type\":\"forbidden\"}}");
         return 403;
      }
      if (!project && cJSON_IsString(jc) && jc->valuestring[0] &&
          server_active_project_from_cwd(jc->valuestring, resolved_project,
                                         sizeof(resolved_project)) == 0)
         project = resolved_project;
   }
   else if (!project)
   {
      if (!cJSON_IsString(jc) || !jc->valuestring[0] ||
          server_active_project_from_cwd(jc->valuestring, resolved_project,
                                         sizeof(resolved_project)) != 0)
      {
         cJSON_Delete(req);
         snprintf(resp, (size_t)cap,
                  "{\"error\":{\"message\":\"no active project; pass project, cwd, or "
                  "scope=all\",\"type\":\"scope_required\"}}");
         return 409;
      }
      project = resolved_project;
   }
   const cJSON *jm = cJSON_GetObjectItemCaseSensitive(req, "max_results");
   int max_results = (cJSON_IsNumber(jm) && jm->valuedouble >= 1.0 && jm->valuedouble <= 100.0)
                         ? (int)jm->valuedouble
                         : 10;
   const cJSON *jf = cJSON_GetObjectItemCaseSensitive(req, "format");
   const char *format =
       (cJSON_IsString(jf) && strcmp(jf->valuestring, "text") == 0) ? "text" : "json";

   /* Let the kb embed the query with ITS OWN configured embedder — the kb owns
    * the corpus and its embedder. Forward the server's embedding_command only
    * when one is explicitly set (co-located deploy, shared config); pass NULL
    * otherwise. NEVER default to "builtin": in a split deploy the server has no
    * embedder, and a 384-dim builtin query vector cannot match a real-embedder
    * corpus (1024/2560-dim) — the dim mismatch yields zero hits even though the
    * corpus is fully embedded. */
   const char *emb = config_embedder_command_field()[0] ? config_embedder_command_field() : NULL;

   char *j = kb_client_search_json_scoped_ex(project, all_projects, jq->valuestring, emb,
                                             max_results, format, NULL);
   cJSON_Delete(req);
   if (!j)
   {
      snprintf(resp, (size_t)cap,
               "{\"error\":{\"message\":\"knowledge backend unavailable\",\"type\":\"upstream_"
               "error\"}}");
      return 502;
   }
   snprintf(resp, (size_t)cap, "%s", j);
   free(j);
   return 200;
}

/* Recall from the selected memory module: personal by default, shared on an
 * explicit store=kb request. Session start does not require a task hint. */
static int memory_recall_handler(const char *body, char *resp, int cap)
{
   cJSON *req = body ? cJSON_Parse(body) : NULL;
   /* This is a model-neutral, enrolled-client read. The model and its weights
    * remain on the inference host; this endpoint only releases source rows. */
   const int primitive = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(req, "native_primitive"));
   /* accept either "task_hint" or "query" as the hint */
   const cJSON *jh = req ? cJSON_GetObjectItemCaseSensitive(req, "task_hint") : NULL;
   if (!cJSON_IsString(jh) || !jh->valuestring[0])
      jh = req ? cJSON_GetObjectItemCaseSensitive(req, "query") : NULL;
   const cJSON *js = cJSON_GetObjectItemCaseSensitive(req, "session_start");
   int session_start = cJSON_IsTrue(js) ? 1 : 0;
   const char *hint = cJSON_IsString(jh) ? jh->valuestring : "";
   if (!hint[0] && !session_start)
   {
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"error\":{\"message\":\"missing `task_hint`\",\"type\":\"invalid_request_"
               "error\"}}");
      return 400;
   }

   const cJSON *jl = cJSON_GetObjectItemCaseSensitive(req, "limit_tokens");
   int limit_tokens = (cJSON_IsNumber(jl) && jl->valuedouble >= 1.0 && jl->valuedouble <= 32768.0)
                          ? (int)jl->valuedouble
                          : 1024;

   /* Learn how to work with THIS user from their own turns: the UserPromptSubmit
    * hook posts each turn's prompt here as task_hint, and this handler runs in the
    * DB1-owning aimee-server, so it is the right seam to observe interaction
    * preferences (e.g. "be terse", "ask first") into the DB1-local working
    * profile. Personal and strictly local — nothing leaves for the shared KB.
    * Only real user turns (not the session-start context fetch); best-effort, and
    * never affects the recall response. Gated by the working-profile switch. */
   if (!session_start && !primitive)
   {
      if (config_identity_working_profile_injection_enabled())
         (void)working_profile_autoobserve_from_feedback(hint);
      if (server_memory_ingest_turn)
      {
         const char *sid =
             server_http_identity_session_hdr ? server_http_identity_session_hdr() : NULL;
         (void)server_memory_ingest_turn("session", sid, hint, NULL);
      }
   }

   /* For /v1/native/primitive, accept store="user" (default), "kb", or "all".
    * "all" merges personal memory with general/peer memory when attached,
    * degrading cleanly to personal-only on an independent Aimee instance. */
   int primitive_store = 0; /* 0=user, 1=kb, 2=all */
   if (primitive)
   {
      const cJSON *jstore = cJSON_GetObjectItemCaseSensitive(req, "store");
      if (!jstore)
         primitive_store = 0;
      else if (cJSON_IsString(jstore) && strcmp(jstore->valuestring, "user") == 0)
         primitive_store = 0;
      else if (cJSON_IsString(jstore) && strcmp(jstore->valuestring, "kb") == 0)
         primitive_store = 1;
      else if (cJSON_IsString(jstore) && strcmp(jstore->valuestring, "all") == 0)
         primitive_store = 2;
      else
      {
         cJSON_Delete(req);
         snprintf(resp, (size_t)cap,
                  "{\"error\":{\"message\":\"native primitive store must be user, kb, or "
                  "all\",\"type\":\"invalid_request_error\"}}");
         return 400;
      }
   }

   int store_selection = primitive ? primitive_store : server_memory_store_selection(req);
   if (!primitive && store_selection < 0)
   {
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"status\":\"error\",\"message\":\"memory store must be user or kb\"}");
      return 400;
   }

   int native_budget_tokens = AIMEE_NATIVE_DEFAULT_BUDGET_TOKENS;
   int slot0_tokens = 0;
   int slot1_tokens = 0;
   int native_remaining_tokens = 0;
   int prefetch_enabled = 1;
   if (primitive)
   {
      const cJSON *jnb = cJSON_GetObjectItemCaseSensitive(req, "native_budget_tokens");
      const cJSON *js0 = cJSON_GetObjectItemCaseSensitive(req, "slot0_tokens");
      const cJSON *js1 = cJSON_GetObjectItemCaseSensitive(req, "slot1_tokens");
      const cJSON *jpf = cJSON_GetObjectItemCaseSensitive(req, "prefetch");
      if (jnb)
      {
         if (!cJSON_IsNumber(jnb) || jnb->valuedouble < 512.0 || jnb->valuedouble > 262144.0)
         {
            cJSON_Delete(req);
            snprintf(resp, (size_t)cap,
                     "{\"error\":{\"message\":\"invalid native_budget_tokens\","
                     "\"type\":\"invalid_request_error\"}}");
            return 400;
         }
         native_budget_tokens = (int)jnb->valuedouble;
      }
      if (js0)
      {
         if (!cJSON_IsNumber(js0) || js0->valuedouble < 0.0)
         {
            cJSON_Delete(req);
            snprintf(resp, (size_t)cap,
                     "{\"error\":{\"message\":\"invalid slot0_tokens\","
                     "\"type\":\"invalid_request_error\"}}");
            return 400;
         }
         slot0_tokens = (int)js0->valuedouble;
      }
      if (js1)
      {
         if (!cJSON_IsNumber(js1) || js1->valuedouble < 0.0)
         {
            cJSON_Delete(req);
            snprintf(resp, (size_t)cap,
                     "{\"error\":{\"message\":\"invalid slot1_tokens\","
                     "\"type\":\"invalid_request_error\"}}");
            return 400;
         }
         slot1_tokens = (int)js1->valuedouble;
      }
      if (jpf && cJSON_IsBool(jpf))
         prefetch_enabled = cJSON_IsTrue(jpf) ? 1 : 0;

      if (!server_native_budget_check(native_budget_tokens, slot0_tokens, slot1_tokens,
                                      limit_tokens, 0, &native_remaining_tokens))
      {
         cJSON_Delete(req);
         snprintf(resp, (size_t)cap,
                  "{\"error\":{\"message\":\"combined aimee-native slots exceed configured "
                  "native_budget_tokens\",\"type\":\"invalid_request_error\"}}");
         return 400;
      }
   }

   if (primitive && (primitive_store == 0 || primitive_store == 2))
   {
      char *local = server_user_memory_recall_json(hint, limit_tokens, session_start);
      if (!local)
      {
         cJSON_Delete(req);
         snprintf(resp, (size_t)cap,
                  "{\"status\":\"error\",\"message\":\"user memory module unavailable\"}");
         return 502;
      }
      int status = server_http_declared_status(local);
      if (status != 200)
      {
         cJSON_Delete(req);
         snprintf(resp, (size_t)cap, "%s", local);
         free(local);
         return status ? status : 502;
      }
      cJSON *envelope = cJSON_Parse(local);
      cJSON *recall = envelope ? cJSON_GetObjectItemCaseSensitive(envelope, "recall") : NULL;
      cJSON *user_rows = server_native_primitive_rows(recall);
      cJSON_Delete(envelope);
      free(local);
      if (!user_rows)
      {
         cJSON_Delete(req);
         snprintf(resp, (size_t)cap, "{\"error\":\"native primitive unavailable\"}");
         return 502;
      }

      cJSON *kb_rows = NULL;
      if (primitive_store == 2)
      {
         char project[MAX_PATH_LEN] = "";
         char workspace[MAX_PATH_LEN] = "";
         const cJSON *jp = cJSON_GetObjectItemCaseSensitive(req, "project");
         const cJSON *jw = cJSON_GetObjectItemCaseSensitive(req, "workspace");
         const cJSON *jc = cJSON_GetObjectItemCaseSensitive(req, "cwd");
         if (cJSON_IsString(jp))
            snprintf(project, sizeof(project), "%s", jp->valuestring);
         if (cJSON_IsString(jw))
            snprintf(workspace, sizeof(workspace), "%s", jw->valuestring);
         if ((!project[0] || !workspace[0]) && cJSON_IsString(jc) && jc->valuestring[0])
         {
            char resolved_project[MAX_PATH_LEN] = "";
            char resolved_workspace[MAX_PATH_LEN] = "";
            if (workspace_repo_identity(jc->valuestring, resolved_project, sizeof(resolved_project),
                                        resolved_workspace, sizeof(resolved_workspace)) == 0)
            {
               if (!project[0])
                  snprintf(project, sizeof(project), "%s", resolved_project);
               if (!workspace[0])
                  snprintf(workspace, sizeof(workspace), "%s", resolved_workspace);
            }
         }
         int include_all =
             (!project[0] && !workspace[0] && (g_rpc_conn_caps & CAP_CROSS_SCOPE_READ) != 0);
         if (include_all || project[0] || workspace[0])
         {
            kb_client_memory_scope_context_set(workspace, project, include_all);
            char *kj = kb_client_memory_recall_shared_json(hint, limit_tokens, session_start);
            kb_client_memory_scope_context_clear();
            if (kj && server_http_declared_status(kj) == 200)
            {
               cJSON *kenv = cJSON_Parse(kj);
               kb_rows = server_native_primitive_rows_from_envelope(kenv);
               cJSON_Delete(kenv);
            }
            free(kj);
         }
      }
      cJSON *prefetch_hints =
          (prefetch_enabled && hint[0]) ? server_native_extract_prefetch_hints(hint, 4) : NULL;
      cJSON_Delete(req);

      cJSON *rows = kb_rows ? server_native_primitive_merge_rows(user_rows, kb_rows) : user_rows;
      if (kb_rows)
      {
         cJSON_Delete(user_rows);
         cJSON_Delete(kb_rows);
      }
      int valid = rows != NULL;
      cJSON *out = valid ? cJSON_CreateObject() : NULL;
      if (!out)
         valid = 0;
      if (out)
      {
         cJSON_AddNumberToObject(out, "schema", 1);
         cJSON_AddItemToObject(out, "records", rows);
         rows = NULL;
         cJSON *nb = cJSON_AddObjectToObject(out, "native_budget");
         if (nb)
         {
            cJSON_AddNumberToObject(nb, "configured_tokens", native_budget_tokens);
            cJSON_AddNumberToObject(nb, "slot0_tokens", slot0_tokens);
            cJSON_AddNumberToObject(nb, "slot1_tokens", slot1_tokens);
            cJSON_AddNumberToObject(nb, "slot2_budget_tokens", limit_tokens);
            cJSON_AddNumberToObject(nb, "remaining_tokens", native_remaining_tokens);
         }
         if (prefetch_hints && cJSON_GetArraySize(prefetch_hints) > 0)
         {
            cJSON_AddItemToObject(out, "prefetch_hints", prefetch_hints);
            prefetch_hints = NULL;
         }
         char *wire = cJSON_PrintUnformatted(out);
         if (wire && strlen(wire) < (size_t)cap)
            snprintf(resp, (size_t)cap, "%s", wire);
         else
            valid = 0;
         free(wire);
      }
      cJSON_Delete(prefetch_hints);
      cJSON_Delete(rows);
      cJSON_Delete(out);
      if (!valid)
      {
         snprintf(resp, (size_t)cap, "{\"error\":\"native primitive unavailable\"}");
         return 502;
      }
      return 200;
   }

   if (!store_selection)
   {
      char *local = server_user_memory_recall_json(hint, limit_tokens, session_start);
      cJSON_Delete(req);
      if (!local)
      {
         snprintf(resp, (size_t)cap,
                  "{\"status\":\"error\",\"message\":\"user memory module unavailable\"}");
         return 502;
      }
      int status = server_http_declared_status(local);
      snprintf(resp, (size_t)cap, "%s", local);
      free(local);
      return status ? status : 502;
   }

   /* Graph-code fusion is always on for recall. */
   char project[MAX_PATH_LEN] = "";
   char workspace[MAX_PATH_LEN] = "";
   const cJSON *jp = cJSON_GetObjectItemCaseSensitive(req, "project");
   const cJSON *jw = cJSON_GetObjectItemCaseSensitive(req, "workspace");
   const cJSON *jc = cJSON_GetObjectItemCaseSensitive(req, "cwd");
   const cJSON *jscope = cJSON_GetObjectItemCaseSensitive(req, "scope");
   int include_all = cJSON_IsString(jscope) && strcmp(jscope->valuestring, "all") == 0;
   if (primitive && !include_all && !cJSON_IsString(jp) && !cJSON_IsString(jw) &&
       !cJSON_IsString(jc) && (g_rpc_conn_caps & CAP_CROSS_SCOPE_READ) != 0)
      include_all = 1;
   if (include_all && (g_rpc_conn_caps & CAP_CROSS_SCOPE_READ) == 0)
   {
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"error\":{\"message\":\"scope=all requires operator authority\","
               "\"type\":\"forbidden\"}}");
      return 403;
   }
   if (cJSON_IsString(jp))
      snprintf(project, sizeof(project), "%s", jp->valuestring);
   if (cJSON_IsString(jw))
      snprintf(workspace, sizeof(workspace), "%s", jw->valuestring);
   if ((!project[0] || !workspace[0]) && cJSON_IsString(jc) && jc->valuestring[0])
   {
      char resolved_project[MAX_PATH_LEN] = "";
      char resolved_workspace[MAX_PATH_LEN] = "";
      if (workspace_repo_identity(jc->valuestring, resolved_project, sizeof(resolved_project),
                                  resolved_workspace, sizeof(resolved_workspace)) == 0)
      {
         if (!project[0])
            snprintf(project, sizeof(project), "%s", resolved_project);
         if (!workspace[0])
            snprintf(workspace, sizeof(workspace), "%s", resolved_workspace);
      }
   }
   if (!include_all && !project[0] && !workspace[0])
   {
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"error\":{\"message\":\"an authorized project or workspace is required\","
               "\"type\":\"scope_required\"}}");
      return 409;
   }
   kb_client_memory_scope_context_set(workspace, project, include_all);
   char *j = kb_client_memory_recall_shared_json(hint, limit_tokens, session_start);
   kb_client_memory_scope_context_clear();
   cJSON_Delete(req);
   if (!j)
   {
      snprintf(resp, (size_t)cap,
               "{\"error\":{\"message\":\"memory backend unavailable\",\"type\":\"upstream_"
               "error\"}}");
      return 502;
   }
   int status = server_http_declared_status(j);
   if (primitive && status == 200)
   {
      cJSON *envelope = cJSON_Parse(j);
      cJSON *rows = server_native_primitive_rows_from_envelope(envelope);
      cJSON_Delete(envelope);
      free(j);
      int valid = rows != NULL;
      cJSON *out = valid ? cJSON_CreateObject() : NULL;
      if (!out)
         valid = 0;
      if (out)
      {
         cJSON_AddNumberToObject(out, "schema", 1);
         cJSON_AddItemToObject(out, "records", rows);
         rows = NULL;
         char *wire = cJSON_PrintUnformatted(out);
         if (wire && strlen(wire) < (size_t)cap)
            snprintf(resp, (size_t)cap, "%s", wire);
         else
            valid = 0;
         free(wire);
      }
      cJSON_Delete(rows);
      cJSON_Delete(out);
      if (!valid)
      {
         snprintf(resp, (size_t)cap, "{\"error\":\"native primitive unavailable\"}");
         return 502;
      }
      return 200;
   }
   snprintf(resp, (size_t)cap, "%s", j);
   free(j);
   return status ? status : 502;
}

/* POST /v1/notes/search: parse {query, limit?} and search notes via aimee-kb.
 * Returns the kb_client JSON envelope verbatim; 400 on a missing query, 502
 * when aimee-kb is unreachable. */
static int notes_search_handler(const char *body, char *resp, int cap)
{
   cJSON *req = body ? cJSON_Parse(body) : NULL;
   cJSON *jq = req ? cJSON_GetObjectItemCaseSensitive(req, "query") : NULL;
   if (!cJSON_IsString(jq) || !jq->valuestring[0])
   {
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"error\":{\"message\":\"missing `query`\",\"type\":\"invalid_request_error\"}}");
      return 400;
   }
   const cJSON *jl = cJSON_GetObjectItemCaseSensitive(req, "limit");
   int limit = (cJSON_IsNumber(jl) && jl->valuedouble >= 1.0 && jl->valuedouble <= 100.0)
                   ? (int)jl->valuedouble
                   : 20;

   char *j = kb_client_note_search_json(jq->valuestring, limit);
   cJSON_Delete(req);
   if (!j)
   {
      snprintf(resp, (size_t)cap,
               "{\"error\":{\"message\":\"notes backend unavailable\",\"type\":\"upstream_"
               "error\"}}");
      return 502;
   }
   snprintf(resp, (size_t)cap, "%s", j);
   free(j);
   return 200;
}

void server_native_register(void)
{
   server_http_set_kb_agent_surfaces_provider(kb_agent_surfaces_provider);
   server_http_set_rules_provider(rules_provider);
   server_http_set_dashboard_memory_provider(dashboard_memory_provider);
   server_http_set_dashboard_reminders_provider(dashboard_reminders_provider);
   server_http_set_kb_status_provider(kb_status_provider);
   server_http_set_kb_curator_provider(kb_curator_provider);
   server_http_set_agents_provider(agents_provider);
   server_http_set_roadmap_provider(roadmap_provider);
   server_http_set_curiosity_provider(curiosity_provider);
   server_http_set_notes_list_provider(notes_list_provider);
   server_http_set_kb_search_handler(kb_search_handler);
   server_http_set_memory_recall_handler(memory_recall_handler);
   server_http_set_notes_search_handler(notes_search_handler);
   /* Readiness samples db1 + aimee-kb on a background interval and registers
    * its own provider; see server/server_ready.c. */
   server_ready_register();
}
