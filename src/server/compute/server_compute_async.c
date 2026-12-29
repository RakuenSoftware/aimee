/* server_compute_async.c: dedicated async lanes for tool.execute and chat.send_stream */
#include "server_compute_impl.h"
#include "aimee.h"
#include "agent_exec.h"
#include "agent_coord.h"
#include "agent_config.h" /* agent_set_request_codex_creds */
#include "json_fluent.h"  /* jo_ok, jo_str */
#include <aimee/tools/agent_tools.h>
#include "compute_pool.h"
#include "guardrails.h"
#include "presence.h"
#include "turn_registry.h"
#include "log.h"
#include "modules/workspace/workspace_turn.h"
#include "cJSON.h"
#include "tool_args_coerce.h"
#include "platform_random.h"
#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SERVER_TOOL_THREAD_MAX 4
#define SERVER_ASYNC_SLOT_MAX  SERVER_MAX_CONNECTIONS

typedef struct
{
   int active;
   char lane[16];
   char session_id[128];
   char provider_session_id[128];
   char descriptor[160];
   time_t started_at;
} async_slot_t;

static pthread_mutex_t g_chat_threads_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_chat_threads_idle = PTHREAD_COND_INITIALIZER;
static int g_chat_threads_active = 0;
static pthread_mutex_t g_tool_threads_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_tool_threads_idle = PTHREAD_COND_INITIALIZER;
static int g_tool_threads_active = 0;
static pthread_mutex_t g_async_slots_lock = PTHREAD_MUTEX_INITIALIZER;
static async_slot_t g_async_slots[SERVER_ASYNC_SLOT_MAX];

static const char *async_request_session_id(cJSON *req, char *fallback, size_t fallback_len)
{
   cJSON *item = cJSON_GetObjectItemCaseSensitive(req, "session_id");
   if (cJSON_IsString(item) && item->valuestring[0])
      return item->valuestring;
   item = cJSON_GetObjectItemCaseSensitive(req, "aimee_session_id");
   if (cJSON_IsString(item) && item->valuestring[0])
      return item->valuestring;
   item = cJSON_GetObjectItemCaseSensitive(req, "claude_session_id");
   if (cJSON_IsString(item) && item->valuestring[0])
      return item->valuestring;
   item = cJSON_GetObjectItemCaseSensitive(req, "provider_session_id");
   if (cJSON_IsString(item) && item->valuestring[0])
      return item->valuestring;

   if (fallback && fallback_len > 0)
   {
      snprintf(fallback, fallback_len, "request-%p", (void *)req);
      return fallback;
   }
   return NULL;
}

static const char *json_string(cJSON *obj, const char *name)
{
   cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, name);
   return cJSON_IsString(item) ? item->valuestring : "";
}

static int async_slot_claim(const char *lane, compute_ctx_t *cctx)
{
   if (!lane || !cctx || !cctx->req)
      return -1;

   char session_id[128] = "";
   char provider_session_id[128] = "";
   char descriptor[160] = "";

   if (strcmp(lane, "tool") == 0)
   {
      const char *tool = json_string(cctx->req, "tool");
      const char *sid = json_string(cctx->req, "session_id");
      snprintf(session_id, sizeof(session_id), "%s", sid && sid[0] ? sid : "?");
      snprintf(descriptor, sizeof(descriptor), "tool=%s", tool && tool[0] ? tool : "?");
   }
   else
   {
      const char *asid = json_string(cctx->req, "aimee_session_id");
      const char *psid = json_string(cctx->req, "provider_session_id");
      const char *csid = json_string(cctx->req, "claude_session_id");
      const char *model = json_string(cctx->req, "model");
      int compact = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cctx->req, "compact"));
      if (!psid[0] && csid[0])
         psid = csid;
      snprintf(session_id, sizeof(session_id), "%s", asid && asid[0] ? asid : "?");
      snprintf(provider_session_id, sizeof(provider_session_id), "%s", psid && psid[0] ? psid : "");
      snprintf(descriptor, sizeof(descriptor), "%s%s%s", compact ? "compact" : "chat",
               model && model[0] ? " model=" : "", model && model[0] ? model : "");
   }

   pthread_mutex_lock(&g_async_slots_lock);
   int slot = -1;
   for (int i = 0; i < SERVER_ASYNC_SLOT_MAX; i++)
   {
      if (!g_async_slots[i].active)
      {
         slot = i;
         break;
      }
   }
   if (slot >= 0)
   {
      async_slot_t *s = &g_async_slots[slot];
      memset(s, 0, sizeof(*s));
      s->active = 1;
      s->started_at = time(NULL);
      snprintf(s->lane, sizeof(s->lane), "%s", lane);
      snprintf(s->session_id, sizeof(s->session_id), "%s", session_id);
      snprintf(s->provider_session_id, sizeof(s->provider_session_id), "%s", provider_session_id);
      snprintf(s->descriptor, sizeof(s->descriptor), "%s", descriptor);
   }
   pthread_mutex_unlock(&g_async_slots_lock);

   cctx->async_slot = slot;
   return slot;
}

static void async_slot_release(int slot)
{
   if (slot < 0 || slot >= SERVER_ASYNC_SLOT_MAX)
      return;
   pthread_mutex_lock(&g_async_slots_lock);
   memset(&g_async_slots[slot], 0, sizeof(g_async_slots[slot]));
   pthread_mutex_unlock(&g_async_slots_lock);
}

/* --- tool.execute worker --- */

static cJSON *tool_execute_arguments(const aimee_tool_t *definition, const char *wire)
{
   cJSON *raw = aimee_ir_json_parse_frame(wire, strlen(wire));
   cJSON *canonical = cJSON_IsObject(raw) ? tool_args_canonicalize(definition->schema, raw) : NULL;
   cJSON_Delete(raw);
   return canonical;
}

static void tool_execute_worker(void *arg)
{
   compute_ctx_t *cctx = (compute_ctx_t *)arg;
   char *arguments_view = NULL;
   compute_ctx_begin_budget(cctx);
   cJSON *req = cctx->req;

   cJSON *jtool = cJSON_GetObjectItemCaseSensitive(req, "tool");
   cJSON *jargs = cJSON_GetObjectItemCaseSensitive(req, "arguments");
   cJSON *jcwd = cJSON_GetObjectItemCaseSensitive(req, "cwd");
   cJSON *jsid = cJSON_GetObjectItemCaseSensitive(req, "session_id");
   cJSON *jtimeout = cJSON_GetObjectItemCaseSensitive(req, "timeout_ms");

   const char *tool = cJSON_IsString(jtool) ? jtool->valuestring : "";
   const char *args = cJSON_GetStringValue(jargs);
   const char *cwd = cJSON_IsString(jcwd) ? jcwd->valuestring : "";
   const char *sid = cJSON_IsString(jsid) ? jsid->valuestring : "unknown";
   int timeout_ms = cJSON_IsNumber(jtimeout) ? (int)jtimeout->valuedouble : 30000;

   compute_pool_set_job(POOL_JOB_TOOL, "tool=%s sess=%s", tool[0] ? tool : "?",
                        sid && sid[0] ? sid : "?");

   if (!tool[0])
   {
      compute_error(cctx, "missing tool");
      free(arguments_view);
      compute_ctx_free(cctx);
      return;
   }
   if (!is_safe_id(sid))
   {
      compute_error(cctx, "invalid session_id");
      free(arguments_view);
      compute_ctx_free(cctx);
      return;
   }

   if (jargs && !cJSON_IsString(jargs))
   {
      compute_error(cctx, "tool arguments must be a JSON string");
      free(arguments_view);
      compute_ctx_free(cctx);
      return;
   }
   if (!args)
      args = "{}";
   aimee_tool_t admitted = {0};
   char admission_error[256] = {0}, attempt[33];
   cJSON *canonical = NULL;
   if (agent_tools_execution_definition(tool, &admitted) != 0 ||
       !(canonical = tool_execute_arguments(&admitted, args)) ||
       !(arguments_view = cJSON_PrintUnformatted(canonical)) ||
       tool_validate_ir(&admitted, arguments_view, admission_error, sizeof admission_error) != 0 ||
       directive_check_tool(tool, arguments_view, admission_error, sizeof admission_error) != 0 ||
       platform_random_hex(attempt, 32) != 0)
   {
      cJSON_Delete(canonical);
      aimee_tool_free(&admitted);
      compute_error(cctx, admission_error[0]
                              ? admission_error
                              : "tool is not in current execution catalog or admission failed");
      free(arguments_view);
      compute_ctx_free(cctx);
      return;
   }
   cJSON *canonical_value = canonical;
   cJSON_DeleteItemFromObjectCaseSensitive(req, "arguments");
   if (!canonical_value || !cJSON_AddItemToObject(req, "arguments", canonical_value))
   {
      cJSON_Delete(canonical_value);
      aimee_tool_free(&admitted);
      compute_error(cctx, "cannot retain admitted tool arguments");
      free(arguments_view);
      compute_ctx_free(cctx);
      return;
   }
   args = arguments_view;

   /* If the tool's cwd is a registered `detached` workspace, bind that workspace's
    * provider so the tool's file/exec ops marshal to the serving client (just as
    * a chat turn does). AC #6: a remote peer with a raw foreign cwd that binds no
    * detached workspace is refused — the server must not open it on its own fs. */
   int detached_bound = workspace_turn_bind_active(cwd);
   int trusted_local = (cctx->conn_caps == (uint32_t)CAPS_ALL);
   if (workspace_turn_reject_foreign_cwd(detached_bound, trusted_local, cwd))
   {
      workspace_turn_unbind_active();
      aimee_tool_free(&admitted);
      compute_error(cctx, "workspace: a remote session must act within a registered `detached` "
                          "workspace; raw server-side path not accepted");
      free(arguments_view);
      compute_ctx_free(cctx);
      return;
   }

   /* Set thread-local CWD for tool execution (validate: absolute, no traversal).
    * A `mirror` workspace remaps into the server-side reconstructed worktree. */
   const char *eff_cwd = workspace_turn_active_cwd();
   const char *use_cwd = eff_cwd ? eff_cwd : cwd;
   if (aimee_path_is_absolute(use_cwd) && !strstr(use_cwd, "/../") && !strstr(use_cwd, "/.."))
      run_cmd_set_cwd(use_cwd);

   /* Guardrail pre-check */
   session_state_t state;
   session_state_load(&state, sid);

   char msg[1024] = "";
   int rc = agent_tools_is_mcp_derived(tool)
                ? pre_tool_check_registered_tool(tool, args, &state, config_guardrail_mode(), cwd,
                                                 msg, sizeof msg)
                : pre_tool_check(tool, args, &state, config_guardrail_mode(), cwd, msg, sizeof msg);
   session_state_save(&state, sid);

   /* 1 and 3 are ALLOW-with-rewrite verdicts, not refusals: 1 carries a rewritten
    * path, 3 a rewritten command ("cd <worktree> && …"). Treating them as blocked
    * refused every tool call the guardrail merely wanted to redirect into the
    * session worktree — for rc==1 that is an ordinary Write/Edit, the common case.
    *
    * They are let through rather than applied here because dispatch_tool_call
    * runs pre_tool_check again and applies both rewrites to the arguments it
    * passes on; re-deriving them here would be a second copy of that logic, free
    * to drift from the one that actually decides. */
   if (rc != 0 && rc != 1 && rc != 3)
   {
      cJSON *resp = cJSON_CreateObject();
      cJSON_AddStringToObject(resp, "status", "blocked");
      cJSON_AddStringToObject(resp, "message", msg);
      cJSON_AddNumberToObject(resp, "exit_code", rc);
      compute_respond(cctx, resp);
      run_cmd_set_cwd(NULL);
      workspace_turn_unbind_active();
      aimee_tool_free(&admitted);
      free(arguments_view);
      compute_ctx_free(cctx);
      return;
   }

   (void)policy_bind_session_exploration(sid);
   char policy_reason[256] = "";
   aimee_tool_metadata_t metadata;
   char effect[32];
   if (tool_policy_metadata(tool, &metadata, effect, sizeof effect, policy_reason,
                            sizeof policy_reason) != 0 ||
       policy_check_tool_metadata_attempt(tool, &metadata, effect, args, attempt, policy_reason,
                                          sizeof policy_reason) != 0)
   {
      cJSON *blocked = cJSON_CreateObject();
      cJSON_AddStringToObject(blocked, "status", "blocked");
      cJSON_AddStringToObject(blocked, "message", policy_reason);
      compute_respond(cctx, blocked);
      run_cmd_set_cwd(NULL);
      workspace_turn_unbind_active();
      aimee_tool_free(&admitted);
      free(arguments_view);
      compute_ctx_free(cctx);
      return;
   }

   /* Execute tool. External mutations require an authorization decision carried
    * out-of-band from their model-supplied arguments. The local operator socket
    * arrives with CAPS_ALL and is the trusted execution-policy boundary for this
    * first-class API; capability-limited remote callers do not inherit it. */
   agent_tools_set_effect_authorized(trusted_local);
   int is_error = 1;
   char *result =
       dispatch_tool_call_ir_ctx_status(&admitted, canonical_value, timeout_ms, &is_error);
   agent_tools_set_effect_authorized(0);
   result = policy_annotate_indexed(tool, args, attempt, result);

   /* Clear thread-local CWD + the detached provider binding */
   run_cmd_set_cwd(NULL);
   workspace_turn_unbind_active();

   cJSON *resp = jo_ok();
   cJSON_AddBoolToObject(resp, "is_error", is_error);
   cJSON_AddStringToObject(resp, "result", result ? result : "");
   free(result);
   aimee_tool_free(&admitted);
   compute_respond(cctx, resp);
   free(arguments_view);
   compute_ctx_free(cctx);
}

static int tool_thread_limit(server_ctx_t *ctx)
{
   return ctx && ctx->session_threads > 0 ? ctx->session_threads : CONFIG_DEFAULT_SESSION_THREADS;
}

static int tool_thread_reserve(server_ctx_t *ctx)
{
   (void)ctx;
   pthread_mutex_lock(&g_tool_threads_lock);
   g_tool_threads_active++;
   pthread_mutex_unlock(&g_tool_threads_lock);
   return 0;
}

static void tool_thread_release(void)
{
   pthread_mutex_lock(&g_tool_threads_lock);
   if (g_tool_threads_active > 0)
      g_tool_threads_active--;
   if (g_tool_threads_active == 0)
      pthread_cond_broadcast(&g_tool_threads_idle);
   pthread_mutex_unlock(&g_tool_threads_lock);
}

static void tool_thread_drain(void)
{
   pthread_mutex_lock(&g_tool_threads_lock);
   while (g_tool_threads_active > 0)
      pthread_cond_wait(&g_tool_threads_idle, &g_tool_threads_lock);
   pthread_mutex_unlock(&g_tool_threads_lock);
}

static void tool_execute_worker_pooled(void *arg)
{
   aimee_ir_session_begin_task();
   int async_slot = ((compute_ctx_t *)arg)->async_slot;
   const workspace_turn_mirror_lease_t *previous =
       workspace_turn_mirror_bind(((compute_ctx_t *)arg)->source_mirror);
   compute_ctx_bind_request_context(arg);
   /* The same authenticated session must reach both the pre-check and native
    * dispatch. A worker's process-derived session is not this request's owner. */
   const char *sid = json_string(((compute_ctx_t *)arg)->req, "session_id");
   session_id_set_override(sid);
   agent_set_request_session(sid);
   agent_set_request_codex_creds(NULL, NULL);
   tool_execute_worker(arg);
   compute_ctx_clear_request_context();
   workspace_turn_mirror_bind(previous);
   session_id_clear_override();
   async_slot_release(async_slot);
   tool_thread_release();
}

int (*g_tool_dispatch_override)(compute_ctx_t *cctx) = NULL;

int tool_execute_dispatch(server_ctx_t *ctx, compute_ctx_t *cctx)
{
   if (g_tool_dispatch_override)
      return g_tool_dispatch_override(cctx);

   char fallback[64];
   const char *sid = async_request_session_id(cctx->req, fallback, sizeof(fallback));
   cctx->compute_executor_threads =
       ctx && ctx->session_threads > 0 ? ctx->session_threads : CONFIG_DEFAULT_SESSION_THREADS;
   if (tool_thread_reserve(ctx) != 0)
      return -1;

   async_slot_claim("tool", cctx);

   if (server_session_pool_submit(ctx, sid, tool_execute_worker_pooled, cctx, NULL) != 0)
   {
      async_slot_release(cctx->async_slot);
      cctx->async_slot = -1;
      tool_thread_release();
      cctx->compute_executor_threads = 0;
      return -1;
   }
   return 0;
}

/* --- chat.send_stream worker --- */

/* chat_stream_worker is implemented in posix/server_compute.c. */

/* Streaming providers can make MCP/tool callbacks into aimee-server while
 * their primary request is still blocked on provider I/O. If those streams
 * occupy the fixed compute pool, the callbacks queue behind them and both
 * sides wait forever. Run chat streams on tracked pthreads so the compute
 * pool remains available for callbacks.
 *
 * Chat streams run on the session's dedicated pool. That gives each aimee
 * session its own bounded lanes while preserving independent progress across
 * sessions. */
static int chat_thread_limit(server_ctx_t *ctx)
{
   return ctx && ctx->session_threads > 0 ? ctx->session_threads : CONFIG_DEFAULT_SESSION_THREADS;
}

static int chat_thread_reserve(server_ctx_t *ctx)
{
   (void)ctx;
   pthread_mutex_lock(&g_chat_threads_lock);
   g_chat_threads_active++;
   pthread_mutex_unlock(&g_chat_threads_lock);
   return 0;
}

static void chat_thread_release(void)
{
   pthread_mutex_lock(&g_chat_threads_lock);
   if (g_chat_threads_active > 0)
      g_chat_threads_active--;
   if (g_chat_threads_active == 0)
      pthread_cond_broadcast(&g_chat_threads_idle);
   pthread_mutex_unlock(&g_chat_threads_lock);
}

static void chat_thread_drain(void)
{
   pthread_mutex_lock(&g_chat_threads_lock);
   while (g_chat_threads_active > 0)
      pthread_cond_wait(&g_chat_threads_idle, &g_chat_threads_lock);
   pthread_mutex_unlock(&g_chat_threads_lock);
}

void server_compute_async_drain(void)
{
   chat_thread_drain();
   tool_thread_drain();
}

cJSON *server_compute_async_json(server_ctx_t *ctx)
{
   cJSON *obj = cJSON_CreateObject();
   if (!obj)
      return NULL;

   cJSON_AddStringToObject(obj, "role", "async");
   cJSON_AddNumberToObject(obj, "chat_limit", chat_thread_limit(ctx));
   cJSON_AddNumberToObject(obj, "tool_limit", tool_thread_limit(ctx));

   pthread_mutex_lock(&g_chat_threads_lock);
   cJSON_AddNumberToObject(obj, "chat_active", g_chat_threads_active);
   pthread_mutex_unlock(&g_chat_threads_lock);

   pthread_mutex_lock(&g_tool_threads_lock);
   cJSON_AddNumberToObject(obj, "tool_active", g_tool_threads_active);
   pthread_mutex_unlock(&g_tool_threads_lock);

   cJSON *slots = cJSON_AddArrayToObject(obj, "slots");
   if (slots)
   {
      pthread_mutex_lock(&g_async_slots_lock);
      time_t now = time(NULL);
      for (int i = 0; i < SERVER_ASYNC_SLOT_MAX; i++)
      {
         async_slot_t *s = &g_async_slots[i];
         if (!s->active)
            continue;
         cJSON *slot = cJSON_CreateObject();
         if (!slot)
            continue;
         cJSON_AddNumberToObject(slot, "index", i);
         cJSON_AddBoolToObject(slot, "active", 1);
         cJSON_AddStringToObject(slot, "lane", s->lane);
         cJSON_AddStringToObject(slot, "session_id", s->session_id);
         if (s->provider_session_id[0])
            cJSON_AddStringToObject(slot, "provider_session_id", s->provider_session_id);
         cJSON_AddStringToObject(slot, "descriptor", s->descriptor);
         cJSON_AddNumberToObject(slot, "elapsed_secs", (double)(now - s->started_at));
         cJSON_AddItemToArray(slots, slot);
      }
      pthread_mutex_unlock(&g_async_slots_lock);
   }

   return obj;
}

/* Monotonic per-chat-turn id source for the presence-event stream. */
static atomic_ulong g_chat_turn_seq;

static int chat_stream_dispatch(server_ctx_t *ctx, compute_ctx_t *cctx);
static char *chat_sanitize_message_transcript_tail(const char *message);

typedef struct
{
   compute_ctx_t **context;
   compute_ctx_t **previous_lifetime;
   cJSON *steer;
   request_context_snapshot_t *request;
   const workspace_turn_mirror_lease_t *previous_mirror;
   turn_entry_t *cancel_entry;
   int async_slot, locked;
   const char *session, *turn;
} chat_worker_cleanup;
static void chat_worker_cancelled(void *state)
{
   chat_worker_cleanup *scope = state;
   pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
   compute_ctx_free(*scope->context);
   compute_ctx_lifetime_bind(scope->previous_lifetime);
   compute_ctx_clear_request_context();
   workspace_turn_mirror_bind(scope->previous_mirror);
   agent_set_request_cancel(NULL);
   if (scope->locked)
      presence_turn_release(scope->session, scope->turn);
   else if (scope->session[0])
      presence_emit_turn_done(scope->session, scope->turn);
   turn_registry_clear(scope->cancel_entry);
   cJSON_Delete(scope->steer);
   request_context_snapshot_clear(scope->request);
   async_slot_release(scope->async_slot);
   chat_thread_release();
}

static void session_wake_record(const char *sid, const cJSON *tmpl,
                                const request_context_snapshot_t *req_ctx, const char *principal,
                                server_ctx_t *server);

static void chat_stream_worker_pooled(void *arg)
{
   int previous_cancel;
   pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &previous_cancel);
   aimee_ir_session_begin_task();
   compute_ctx_t *cctx = (compute_ctx_t *)arg;
   int async_slot = cctx->async_slot;

   /* Capture what the steer auto-continue needs BEFORE chat_stream_worker frees
    * cctx: the request template (to clone with the steer message swapped in), the
    * session's attested principal, and the server ctx. Cheap clone per turn;
    * freed below unless a steer is dispatched. */
   int original_mode = cctx->original_submission != NULL;
   cJSON *steer_tmpl = original_mode ? NULL : cJSON_Duplicate(cctx->req, 1);
   request_context_snapshot_t steer_request = cctx->request_context;
   char steer_principal[128];
   snprintf(steer_principal, sizeof(steer_principal), "%.*s", (int)sizeof(steer_principal) - 1,
            cctx->vault_principal);
   server_ctx_t *steer_ctx = cctx->server;

   /* Copy what we need before chat_stream_worker runs — its sub-workers free
    * cctx (and its req) on completion.
    *
    * Turn boundaries on the presence-event stream (GET /v1/sessions/{id}/events)
    * come from one of two sources, never both:
    *   - Arbitration path (cctx->presence_locked): the turn lock was acquired in
    *     handle_chat_send_stream, which already published turn_started; we
    *     release it here, which publishes turn_done.
    *   - Default path: no attach_id / no presence, so we emit synthesized
    *     turn_started/turn_done bracketing events. presence_emit_* is a no-op
    *     when nothing is attached, so the ordinary single-connection path is
    *     unchanged. */
   int locked = cctx->presence_locked;
   char lock_session[128];
   char lock_turn[64];
   snprintf(lock_session, sizeof(lock_session), "%s", cctx->presence_session);
   snprintf(lock_turn, sizeof(lock_turn), "%s", cctx->presence_turn_id);

   char fallback[64];
   char sid[PRESENCE_SESSION_ID_MAX];
   snprintf(sid, sizeof(sid), "%s",
            async_request_session_id(cctx->req, fallback, sizeof(fallback)));
   char turn_id[48];
   snprintf(turn_id, sizeof(turn_id), "turn-%lu",
            (unsigned long)atomic_fetch_add(&g_chat_turn_seq, 1) + 1);

   /* Always mirror the full turn stream to the presence ring for any
    * presence-tracked session (not only when a 2nd surface is attached): the
    * ring is the durable source of truth so a dropped connection detaches
    * without losing the turn, and a reconnecting client replays from it. The
    * worker reads presence_session / presence_turn_id / presence_emit_deltas
    * from cctx; set them before it runs. On the locked path they were already
    * set by handle_chat_send_stream (real turn id). */
   const char *delta_session = locked ? lock_session : sid;
   const char *delta_turn = locked ? lock_turn : turn_id;
   if (delta_session[0])
   {
      cctx->presence_emit_deltas = 1;
      if (!locked)
      {
         snprintf(cctx->presence_session, sizeof(cctx->presence_session), "%s", delta_session);
         snprintf(cctx->presence_turn_id, sizeof(cctx->presence_turn_id), "%s", delta_turn);
      }
   }

   /* Register this turn in the per-turn cancel registry BEFORE turn_started /
    * dispatch, so a cancel arriving in the window right after turn_started is
    * never dropped. The worker caches cctx->turn_entry (CLI path polls it;
    * in-process path is driven via agent_set_request_cancel). NULL = collision
    * (should be impossible under the turn lock) or table full: run the turn
    * without a registry entry rather than failing it — the turn still has
    * intrinsic token/deadline bounds; the condition is logged. */
   turn_entry_t *cancel_entry = NULL;
   atomic_int shutdown_cancel;
   atomic_init(&shutdown_cancel, 0);
   atomic_int *request_cancel = NULL;
   if (delta_session[0])
   {
      cancel_entry = turn_registry_publish(delta_session, cctx->ir_turn);
      if (cancel_entry)
      {
         cctx->turn_entry = cancel_entry; /* owner is set inside publish, under the lock */
         request_cancel = &cancel_entry->cancel;
         (void)ti_turn_manifest_init(&cancel_entry->integrity, cctx->ir_turn, delta_session,
                                     delta_session);
         (void)ti_turn_transition(&cancel_entry->integrity, TI_TURN_CONTEXTUALIZED,
                                  "async turn admitted");
      }
      else if (turn_registry_is_shutting_down())
      {
         /* A turn racing with shutdown is born cancelled. This local flag lives
          * through chat_stream_worker and prevents a late unregistered provider
          * call from escaping the shutdown drain. */
         atomic_store(&shutdown_cancel, 1);
         request_cancel = &shutdown_cancel;
      }
      else
         LOG_WARN("chat", "turn registry rejected session %s; turn not cancellable", delta_session);
   }
   agent_set_request_cancel(request_cancel);

   if (!locked && sid[0])
      presence_emit_turn_started(sid, turn_id);
   /* Per-turn credential context: the credential-session id (for the RAM
    * keyring the client pushed once per session — a dedicated field decoupled
    * from the chat session id) + any per-turn Codex creds (legacy direct push).
    * Empty/absent clears the thread-locals so a turn on this pooled thread can't
    * reuse a prior turn's creds. */
   {
      const char *cred_sid = jo_str(cctx->req, "cred_session_id", NULL);
      agent_set_request_session((cred_sid && cred_sid[0]) ? cred_sid : sid);
   }
   /* Clear any per-turn codex creds on this pooled thread; the vault is the source
    * now (delegate_credential_retry sets them from the vault) and the client no
    * longer pushes a codex token in the request body (P4b). */
   agent_set_request_codex_creds(NULL, NULL);
   /* WP-C.2c(3): carry the attested vault principal across the conn-decoupled
    * agent loop so a delegate this chat spawns reaches the user's vault — both a
    * same-thread delegate (via create_compute_ctx's thread-local fallback when its
    * loopback conn carries no restored identity) and a parallel fan-out delegate
    * (which inherits it via agent_request_creds_snapshot, now extended to capture
    * this thread-local). Two layers keep it from leaking across turns on this
    * pooled thread: (1) this set is UNCONDITIONAL at the top of every turn — an
    * empty cctx->vault_principal clears it, so the next turn never sees a prior
    * turn's value; (2) we clear it after the worker. chat_stream_worker is a plain
    * call with no longjmp/pthread_exit/cancellation in its tree, so the post-call
    * clear always runs on return; together the two make the guard robust. */
   const workspace_turn_mirror_lease_t *previous = workspace_turn_mirror_bind(cctx->source_mirror);
   compute_ctx_bind_request_context(cctx);
   compute_ctx_t *live_context = cctx;
   compute_ctx_t **previous_lifetime = compute_ctx_lifetime_bind(&live_context);
   chat_worker_cleanup cleanup = {&live_context,
                                  previous_lifetime,
                                  steer_tmpl,
                                  &steer_request,
                                  previous,
                                  cancel_entry,
                                  async_slot,
                                  locked,
                                  locked ? lock_session : sid,
                                  locked ? lock_turn : turn_id};
   pthread_cleanup_push(chat_worker_cancelled, &cleanup);
   pthread_setcancelstate(previous_cancel, NULL);
   chat_stream_worker(arg);
   pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
   pthread_cleanup_pop(0);
   compute_ctx_lifetime_bind(previous_lifetime);
   compute_ctx_clear_request_context();
   workspace_turn_mirror_bind(previous);
   agent_set_request_cancel(NULL);
   if (locked)
      presence_turn_release(lock_session, lock_turn);
   else if (sid[0])
      presence_emit_turn_done(sid, turn_id); /* turn_done reaches the ring even on cancel */
   if (cancel_entry)
   {
      ti_turn_state_t final_state =
          turn_entry_cancelled(cancel_entry) ? TI_TURN_CANCELLED : TI_TURN_COMPLETED;
      (void)ti_turn_transition(&cancel_entry->integrity, final_state,
                               final_state == TI_TURN_CANCELLED ? "turn cancelled"
                                                                : "turn worker returned");
   }
   /* Clear the cancel-registry entry after the worker reaped its child and
    * turn_done was published. cancel_entry is a LOCAL pointer into the static
    * turn registry table (NOT into cctx, which the worker already freed), so
    * this is not a use-after-free. */
   turn_registry_clear(cancel_entry);

   /* Accepted steering is either dispatched once with its actual message or
    * retained as an explicit failed admission. It must never resend the old
    * request after a clone/replacement failure, nor vanish on a busy handoff. */
   cJSON *steer_msg = NULL;
   if (!original_mode && sid[0] && chat_steer_take(sid, &steer_msg) && steer_msg)
   {
      int dispatched = 0;
      if (steer_tmpl && !server_chat_ir_replace_steer(steer_tmpl, steer_msg))
      {
         /* Only the saved attested request context can authorize this input. */
         request_context_restore(&steer_request);
         agent_set_request_vault_principal(steer_principal);
         compute_ctx_t *nctx = create_compute_ctx(steer_ctx, NULL, steer_tmpl);
         compute_ctx_clear_request_context();
         if (nctx)
         {
            dispatched = chat_stream_dispatch(steer_ctx, nctx) == 0;
            if (!dispatched)
               compute_ctx_free(nctx);
         }
      }
      if (!dispatched)
      {
         int recorded = !server_chat_ir_reject_steer(sid, steer_principal, steer_msg);
         LOG_WARN("chat", "steering continuation not dispatched for session %s; durable failure=%d",
                  sid, recorded);
         if (!recorded)
            presence_publish(sid, PRESENCE_EV_TURN, "steer_failed",
                             "{\"status\":\"failed\",\"durable\":false,\"reason\":\"continuation_"
                             "not_dispatched\"}");
      }
      cJSON_Delete(steer_msg);
   }
   if (!original_mode && sid[0] && steer_tmpl && steer_ctx)
      session_wake_record(sid, steer_tmpl, &steer_request, steer_principal, steer_ctx);
   cJSON_Delete(steer_tmpl);
   request_context_snapshot_clear(&steer_request);

   async_slot_release(async_slot);
   chat_thread_release();
   pthread_setcancelstate(previous_cancel, NULL);
}

#define SESSION_WAKE_MAX 64

typedef struct
{
   int active;
   char session_id[PRESENCE_SESSION_ID_MAX];
   char principal[128];
   cJSON *req_tmpl;
   request_context_snapshot_t request_ctx;
   server_ctx_t *server;
   uint64_t touched;
} session_wake_anchor_t;

static pthread_mutex_t g_wake_mu = PTHREAD_MUTEX_INITIALIZER;
static session_wake_anchor_t g_wake_anchors[SESSION_WAKE_MAX];
static uint64_t g_wake_seq = 0;

static void session_wake_record(const char *sid, const cJSON *tmpl,
                                const request_context_snapshot_t *req_ctx, const char *principal,
                                server_ctx_t *server)
{
   if (!sid || !sid[0] || !tmpl || !server)
      return;
   cJSON *copy = cJSON_Duplicate(tmpl, 1);
   if (!copy)
      return;
   pthread_mutex_lock(&g_wake_mu);
   int slot = -1;
   uint64_t oldest = UINT64_MAX;
   for (int i = 0; i < SESSION_WAKE_MAX; i++)
   {
      if (g_wake_anchors[i].active && strcmp(g_wake_anchors[i].session_id, sid) == 0)
      {
         slot = i;
         break;
      }
      if (!g_wake_anchors[i].active && slot < 0)
         slot = i;
   }
   if (slot < 0)
   {
      slot = 0;
      for (int i = 0; i < SESSION_WAKE_MAX; i++)
         if (g_wake_anchors[i].touched < oldest)
         {
            oldest = g_wake_anchors[i].touched;
            slot = i;
         }
   }
   if (g_wake_anchors[slot].active)
   {
      cJSON_Delete(g_wake_anchors[slot].req_tmpl);
      request_context_snapshot_clear(&g_wake_anchors[slot].request_ctx);
   }
   memset(&g_wake_anchors[slot], 0, sizeof(g_wake_anchors[slot]));
   g_wake_anchors[slot].active = 1;
   snprintf(g_wake_anchors[slot].session_id, sizeof(g_wake_anchors[slot].session_id), "%s", sid);
   snprintf(g_wake_anchors[slot].principal, sizeof(g_wake_anchors[slot].principal), "%s",
            principal ? principal : "");
   g_wake_anchors[slot].req_tmpl = copy;
   if (req_ctx)
      g_wake_anchors[slot].request_ctx = *req_ctx;
   g_wake_anchors[slot].server = server;
   g_wake_anchors[slot].touched = ++g_wake_seq;
   pthread_mutex_unlock(&g_wake_mu);
}

void server_session_wake_clear_all(void)
{
   pthread_mutex_lock(&g_wake_mu);
   for (int i = 0; i < SESSION_WAKE_MAX; i++)
   {
      if (g_wake_anchors[i].active)
      {
         cJSON_Delete(g_wake_anchors[i].req_tmpl);
         request_context_snapshot_clear(&g_wake_anchors[i].request_ctx);
         memset(&g_wake_anchors[i], 0, sizeof(g_wake_anchors[i]));
      }
   }
   pthread_mutex_unlock(&g_wake_mu);
}

int server_session_wake(const char *session_id, const char *message_text)
{
   if (!session_id || !session_id[0] || !message_text || !message_text[0])
      return -1;

   cJSON *msg = cJSON_CreateObject();
   cJSON *blocks = msg ? cJSON_AddArrayToObject(msg, "blocks") : NULL;
   cJSON *blk = blocks ? cJSON_CreateObject() : NULL;
   if (!msg || !blocks || !blk)
   {
      cJSON_Delete(blk);
      cJSON_Delete(msg);
      return -1;
   }
   cJSON_AddStringToObject(msg, "role", "user");
   cJSON_AddStringToObject(blk, "type", "text");
   cJSON_AddStringToObject(blk, "text", message_text);
   cJSON_AddItemToArray(blocks, blk);

   /* If a turn is currently running for this session, queue via chat_steer_set
    * so the wakeup executes immediately when the active turn ends. */
   if (presence_turn_inflight_age(session_id, NULL, 0) >= 0)
   {
      int rc = chat_steer_set(session_id, msg);
      cJSON_Delete(msg);
      return rc == 0 ? 1 : -1;
   }

   /* Session is idle: clone its last attested request template and dispatch a
    * fresh continuation turn automatically. */
   cJSON *tmpl = NULL;
   request_context_snapshot_t req_ctx = {0};
   char principal[128] = "";
   server_ctx_t *srv = NULL;

   pthread_mutex_lock(&g_wake_mu);
   for (int i = 0; i < SESSION_WAKE_MAX; i++)
   {
      if (g_wake_anchors[i].active && strcmp(g_wake_anchors[i].session_id, session_id) == 0)
      {
         tmpl = cJSON_Duplicate(g_wake_anchors[i].req_tmpl, 1);
         req_ctx = g_wake_anchors[i].request_ctx;
         snprintf(principal, sizeof(principal), "%s", g_wake_anchors[i].principal);
         srv = g_wake_anchors[i].server;
         g_wake_anchors[i].touched = ++g_wake_seq;
         break;
      }
   }
   pthread_mutex_unlock(&g_wake_mu);

   if (!tmpl || !srv)
   {
      cJSON_Delete(tmpl);
      cJSON_Delete(msg);
      return 0;
   }

   int dispatched = 0;
   if (server_chat_ir_replace_steer(tmpl, msg) == 0)
   {
      request_context_restore(&req_ctx);
      agent_set_request_vault_principal(principal);
      compute_ctx_t *nctx = create_compute_ctx(srv, NULL, tmpl);
      compute_ctx_clear_request_context();
      if (nctx)
      {
         dispatched = chat_stream_dispatch(srv, nctx) == 0;
         if (!dispatched)
            compute_ctx_free(nctx);
      }
   }
   cJSON_Delete(tmpl);
   cJSON_Delete(msg);
   request_context_snapshot_clear(&req_ctx);
   return dispatched ? 1 : -1;
}

int (*g_chat_dispatch_override)(compute_ctx_t *cctx) = NULL;

static const char *chat_skip_ws(const char *p)
{
   while (p && *p && isspace((unsigned char)*p))
      p++;
   return p;
}

static int chat_json_is_transcript_record(const cJSON *obj)
{
   if (!cJSON_IsObject(obj))
      return 0;
   cJSON *text = cJSON_GetObjectItemCaseSensitive((cJSON *)obj, "text");
   cJSON *ts = cJSON_GetObjectItemCaseSensitive((cJSON *)obj, "ts");
   return cJSON_IsString(text) && (cJSON_IsNumber(ts) || cJSON_IsString(ts));
}

static int chat_transcript_jsonl_record_count(const char *suffix)
{
   int records = 0;
   const char *p = chat_skip_ws(suffix);
   while (p && *p)
   {
      const char *end = NULL;
      cJSON *obj = cJSON_ParseWithOpts(p, &end, 0);
      if (!obj || !end || end == p)
      {
         cJSON_Delete(obj);
         return 0;
      }
      int is_record = chat_json_is_transcript_record(obj);
      cJSON_Delete(obj);
      if (!is_record)
         return 0;
      records++;
      p = chat_skip_ws(end);
   }
   return records;
}

static const char *chat_trim_boundary_before(const char *message, const char *boundary)
{
   while (boundary > message && isspace((unsigned char)boundary[-1]))
      boundary--;
   return boundary;
}

static const char *chat_find_valid_transcript_tail(const char *message, int *record_count)
{
   const char *p = message;
   if (record_count)
      *record_count = 0;

   while ((p = strstr(p, "{\"text\"")) != NULL)
   {
      if (p > message)
      {
         int records = chat_transcript_jsonl_record_count(p);
         if (records > 0)
         {
            if (record_count)
               *record_count = records;
            return p;
         }
      }
      p++;
   }

   return NULL;
}

static const char *chat_find_malformed_transcript_tail(const char *message)
{
   int records = 0;
   const char *json_tail = chat_find_valid_transcript_tail(message, &records);
   if (!json_tail || records <= 0 || json_tail <= message)
      return NULL;

   const char *line = json_tail;
   while (line > message && line[-1] != '\n' && line[-1] != '\r')
      line--;
   if (line <= message)
      return NULL;

   const char *prev_end = line;
   while (prev_end > message && (prev_end[-1] == '\n' || prev_end[-1] == '\r'))
      prev_end--;
   const char *prev_start = prev_end;
   while (prev_start > message && prev_start[-1] != '\n' && prev_start[-1] != '\r')
      prev_start--;

   if (!strstr(prev_start, "\",\"ts\":"))
      return NULL;

   const char *q = strstr(prev_start, "\":\"");
   if (!q || q <= message || q >= prev_end)
      return NULL;

   return q - 1;
}

static char *chat_sanitize_message_transcript_tail(const char *message)
{
   if (!message || !message[0])
      return NULL;

   const char *boundary = chat_find_malformed_transcript_tail(message);
   if (!boundary)
   {
      int records = 0;
      const char *json_tail = chat_find_valid_transcript_tail(message, &records);
      if (json_tail)
      {
         int preceded_by_line_break =
             json_tail > message && (json_tail[-1] == '\n' || json_tail[-1] == '\r');
         int preceded_by_ws = json_tail > message && isspace((unsigned char)json_tail[-1]);
         if (preceded_by_line_break || (preceded_by_ws && records > 1))
            boundary = json_tail;
      }
   }
   if (!boundary)
      return NULL;

   boundary = chat_trim_boundary_before(message, boundary);
   if (boundary <= message)
      return NULL;

   size_t len = (size_t)(boundary - message);
   char *clean = malloc(len + 1);
   if (!clean)
      return NULL;
   memcpy(clean, message, len);
   clean[len] = '\0';
   return clean;
}

static int chat_stream_dispatch(server_ctx_t *ctx, compute_ctx_t *cctx)
{
   /* All subscriber versions share one canonical producer. No-attachment callers
    * receive a real host turn rather than an unowned legacy transcript path. */
   const char *sid = json_string(cctx->req, "aimee_session_id");
   const char *alias = json_string(cctx->req, "session_id");
   if (!sid[0])
      sid = alias;
   if (!cctx->vault_principal[0] || !sid[0] || (alias[0] && strcmp(sid, alias)))
      goto fail;
   if (!json_string(cctx->req, "aimee_session_id")[0])
   {
      cJSON *canonical_id = cJSON_CreateString(sid);
      int added =
          canonical_id &&
          (cJSON_GetObjectItemCaseSensitive(cctx->req, "aimee_session_id")
               ? cJSON_ReplaceItemInObjectCaseSensitive(cctx->req, "aimee_session_id", canonical_id)
               : cJSON_AddItemToObject(cctx->req, "aimee_session_id", canonical_id));
      if (!added)
      {
         cJSON_Delete(canonical_id);
         goto fail;
      }
      sid = json_string(cctx->req, "aimee_session_id");
   }
   if (!cctx->presence_locked)
   {
      if (presence_turn_acquire_host(sid, cctx->vault_principal, cctx->presence_turn_id,
                                     sizeof cctx->presence_turn_id, NULL,
                                     0) != PRESENCE_TURN_ACQUIRED)
         goto fail;
      cctx->presence_locked = 1;
      snprintf(cctx->presence_session, sizeof cctx->presence_session, "%s", sid);
   }
   if (strcmp(cctx->presence_session, sid) || !presence_turn_host_own(sid, cctx->presence_turn_id))
      goto fail;
   if (server_chat_ir_prepare_turn(cctx))
      goto fail;
   if (g_chat_dispatch_override)
   {
      if (g_chat_dispatch_override(cctx))
         goto fail;
      return 0;
   }
   cctx->compute_executor_threads = chat_thread_limit(ctx);
   if (chat_thread_reserve(ctx) != 0)
      goto fail;

   async_slot_claim("chat", cctx);
   if (server_session_pool_submit(ctx, sid, chat_stream_worker_pooled, cctx, NULL) != 0)
   {
      async_slot_release(cctx->async_slot);
      cctx->async_slot = -1;
      chat_thread_release();
      cctx->compute_executor_threads = 0;
      goto fail;
   }
   return 0;
fail:
   if (cctx->presence_locked)
   {
      presence_turn_release(cctx->presence_session, cctx->presence_turn_id);
      cctx->presence_locked = 0;
   }
   return -1;
}

/* How long an in-flight turn may go without a worker owning it before it is
 * treated as abandoned.
 *
 * NOT a cap on turn length. A turn may legitimately run for hours — an agent
 * loop is many provider calls and tool steps — and it keeps a registry entry
 * for the whole of it, so age alone never reclaims anything. This bounds only
 * the window between presence acquiring the lock (handler thread) and the
 * pooled worker publishing its registry entry. That is a per-session pool with
 * one turn in flight by construction, so the gap is milliseconds; two minutes
 * is slack for a badly loaded box, not an estimate of normal. */
#define PRESENCE_TURN_ORPHAN_GRACE_SECS 120

/* A turn is released by whoever acquired it, which is right up until that party
 * stops existing. Nothing then releases it: turn_in_flight was a bare flag, so
 * a session whose worker died declined every later submit with presence_busy
 * FOREVER — the operator's browser spinning on "Working…", and the only cure a
 * server restart.
 *
 * The turn registry is the evidence. chat_stream_worker_pooled publishes an
 * entry before the turn runs and clears it after, so "presence says a turn is
 * in flight, and no worker owns it" is a leaked lock rather than a slow one.
 * Require the grace period as well: the two disagree briefly and legitimately
 * while a just-acquired turn is still queued for its pool thread.
 *
 * Returns the result of a single retry, or PRESENCE_TURN_BUSY unchanged when
 * there was nothing to reclaim. Only one retry: if the reclaim raced a real
 * holder and lost, the session is genuinely busy and saying so is correct. */
static presence_turn_result_t retry_after_reclaiming_abandoned_turn(const char *session_id,
                                                                    const char *attach_id,
                                                                    int want_queue, int wait_ms,
                                                                    char *turn_id, size_t id_n,
                                                                    char *inflight, size_t infl_n)
{
   char stuck[64] = "";
   long age = presence_turn_inflight_age(session_id, stuck, sizeof(stuck));
   if (age < PRESENCE_TURN_ORPHAN_GRACE_SECS || !stuck[0])
      return PRESENCE_TURN_BUSY;

   /* Not under any presence lock: the registry mutex is a leaf and callers may
    * not hold a presence lock across a registry call (turn_registry.h). */
   /* Registry identity is canonical; the presence lease has its own transport
    * identity. One published worker per session remains evidence of ownership. */
   if (turn_registry_find(session_id))
      return PRESENCE_TURN_BUSY; /* a worker owns it; it is slow, not lost */

   if (!presence_turn_reclaim(session_id, stuck))
      return PRESENCE_TURN_BUSY; /* it finished under us — nothing was wrong */

   LOG_WARN("chat",
            "reclaimed abandoned turn %s on session %s: in flight %lds with no worker owning it; "
            "the session was wedged and every submit was being declined",
            stuck, session_id, age);

   return want_queue ? presence_turn_acquire_wait(session_id, attach_id, wait_ms, turn_id, id_n,
                                                  inflight, infl_n)
                     : presence_turn_acquire(session_id, attach_id, 0, turn_id, id_n, inflight,
                                             infl_n, NULL);
}

static void chat_send_cancelled(void *state)
{
   compute_ctx_t **slot = state;
   if (*slot && (*slot)->presence_locked)
      presence_turn_release((*slot)->presence_session, (*slot)->presence_turn_id);
   compute_ctx_free(*slot);
   compute_ctx_lifetime_bind(NULL);
}
static int chat_send_with_context(server_ctx_t *ctx, server_conn_t *conn, cJSON *req,
                                  compute_ctx_t *cctx, compute_ctx_t **live)
{
   /* (see retry_after_reclaiming_abandoned_turn above)
    *
    * An identified attachment uses its existing arbitration/queueing contract.
    * No-attachment callers acquire a temporary host turn in dispatch. Serialize turns:
    * acquire the per-session turn lock before dispatch and decline with
    * presence_busy if another surface holds it. Invalid attachments cannot
    * silently bypass arbitration. */
   const cJSON *attachment = cJSON_GetObjectItemCaseSensitive(req, "attach_id");
   const char *attach_id = json_string(req, "attach_id");
   if (attachment && (!cJSON_IsString(attachment) || !attach_id[0]))
   {
      compute_ctx_free(cctx);
      return server_send_error(conn, "invalid chat attachment", NULL);
   }
   if (attach_id[0])
   {
      char fb[64];
      const char *sid = async_request_session_id(cctx->req, fb, sizeof(fb));
      char turn_id[64] = "";
      char inflight[64] = "";
      /* Optional queueing: with "queue":true the submit waits (FIFO-fair) up to
       * queue_wait_ms for the in-flight turn to finish rather than being
       * declined immediately. Bounded + capped; the wait runs here on the
       * handler thread (pre-dispatch), never on a turn worker. Default off →
       * phase-4 immediate presence_busy. */
      cJSON *jq = cJSON_GetObjectItemCaseSensitive(req, "queue");
      int want_queue = cJSON_IsTrue(jq);
      cJSON *jw = cJSON_GetObjectItemCaseSensitive(req, "queue_wait_ms");
      int wait_ms = cJSON_IsNumber(jw) ? (int)jw->valuedouble : 30000;
      if (wait_ms < 0)
         wait_ms = 0;
      if (wait_ms > 120000)
         wait_ms = 120000;
      presence_turn_result_t tr =
          want_queue ? presence_turn_acquire_wait(sid, attach_id, wait_ms, turn_id, sizeof(turn_id),
                                                  inflight, sizeof(inflight))
                     : presence_turn_acquire(sid, attach_id, 0, turn_id, sizeof(turn_id), inflight,
                                             sizeof(inflight), NULL);
      if (tr == PRESENCE_TURN_BUSY)
         tr = retry_after_reclaiming_abandoned_turn(sid, attach_id, want_queue, wait_ms, turn_id,
                                                    sizeof(turn_id), inflight, sizeof(inflight));
      if (tr == PRESENCE_TURN_BUSY)
      {
         char msg[160];
         snprintf(msg, sizeof(msg),
                  "presence_busy: a turn (%s) is already in flight for this "
                  "session",
                  inflight[0] ? inflight : "unknown");
         /* Say so. The turn lock published nothing at all — not acquire, not
          * release, not this decline — so a session that wedged left an
          * operator with a browser spinning and a log that never mentions the
          * turn holding it up. */
         LOG_WARN("chat", "presence_busy: session %s declined; turn %s is in flight (%lds)", sid,
                  inflight[0] ? inflight : "unknown", presence_turn_inflight_age(sid, NULL, 0));
         compute_ctx_free(cctx);
         return server_send_error(conn, msg, NULL);
      }
      if (tr == PRESENCE_TURN_ACQUIRED)
      {
         cctx->presence_locked = 1;
         snprintf(cctx->presence_session, sizeof(cctx->presence_session), "%s", sid ? sid : "");
         snprintf(cctx->presence_turn_id, sizeof(cctx->presence_turn_id), "%s", turn_id);
      }
      if (tr != PRESENCE_TURN_ACQUIRED)
      {
         compute_ctx_free(cctx);
         return server_send_error(conn, "invalid chat attachment", NULL);
      }
   }

   int previous_cancel;
   pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &previous_cancel);
   int dispatched = chat_stream_dispatch(ctx, cctx);
   if (!dispatched)
      *live = NULL; /* Ownership was published; never dereference cctx again. */
   pthread_setcancelstate(previous_cancel, NULL);
   if (dispatched != 0)
   {
      if (cctx->presence_locked)
         presence_turn_release(cctx->presence_session, cctx->presence_turn_id);
      compute_ctx_free(cctx);
      return server_send_error(conn, "chat worker unavailable", NULL);
   }

   return 0;
}

int handle_chat_send_stream(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   int previous_cancel;
   pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &previous_cancel);
   host_original_submission *original = host_original_submission_pending_take();
   cJSON *dispatch_req = req;
   cJSON *owned_req = NULL;
   char *clean_message = NULL;
   cJSON *jmessage = cJSON_GetObjectItemCaseSensitive(req, "message");
   if (!original && cJSON_IsString(jmessage))
      clean_message = chat_sanitize_message_transcript_tail(jmessage->valuestring);
   if (clean_message)
   {
      owned_req = cJSON_Duplicate(req, 1);
      if (owned_req)
      {
         cJSON *replacement = cJSON_CreateString(clean_message);
         if (replacement)
         {
            cJSON_ReplaceItemInObjectCaseSensitive(owned_req, "message", replacement);
            dispatch_req = owned_req;
         }
      }
   }

   compute_ctx_t *cctx = create_compute_ctx(ctx, conn, dispatch_req);
   cJSON_Delete(owned_req);
   free(clean_message);
   if (!cctx)
   {
      host_original_submission_destroy(&original);
      pthread_setcancelstate(previous_cancel, NULL);
      return server_send_error(conn, "out of memory", NULL);
   }
   cctx->original_submission = original;
   /* Legacy text callers cross once into canonical IR; browser IR is retained. */
   cJSON *input = cJSON_GetObjectItemCaseSensitive(cctx->req, "message");
   if (cJSON_IsString(input) && !original)
   {
      aimee_block_t block = {.type = AIMEE_BLK_TEXT, .text = input->valuestring};
      aimee_message_t message = {.role = "user", .blocks = &block, .n_blocks = 1};
      cJSON *canonical = aimee_ir_message_json(&message);
      if (!canonical || !cJSON_ReplaceItemInObjectCaseSensitive(cctx->req, "message", canonical))
      {
         cJSON_Delete(canonical);
         compute_ctx_free(cctx);
         pthread_setcancelstate(previous_cancel, NULL);
         return server_send_error(conn, "cannot admit canonical user input", NULL);
      }
   }

   compute_ctx_t *live = cctx;
   compute_ctx_t **previous_lifetime = compute_ctx_lifetime_bind(&live);
   int result;
   pthread_cleanup_push(chat_send_cancelled, &live);
   pthread_setcancelstate(previous_cancel, NULL);
   result = chat_send_with_context(ctx, conn, req, cctx, &live);
   pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
   pthread_cleanup_pop(0);
   compute_ctx_lifetime_bind(previous_lifetime);
   pthread_setcancelstate(previous_cancel, NULL);
   return result;
}
