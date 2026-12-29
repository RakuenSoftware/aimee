/* server_compute_handlers.c: public compute-layer handlers and request ingress
 * split from server_compute.c. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "server_compute_internal.h"
#include "server_compute_priv.h"
#include "server_delegate_input.h"
#include "aimee.h"
#include "json_fluent.h"
#include "db1_client/db1.h"
#include "db1_client/delegate_reservation.h"
#include "server_delegate_monitor.h"
#include "agent_config.h"
#include <aimee/gateway/gateway_policy.h>
#include "compute_pool.h"
#include "agent.h"
#include <aimee/delegates/delegate_launch.h>
#include <aimee/delegates/delegate_role.h>
#include "server_coord_dispatcher.h"
#include "request_context.h"
#include "log.h"
#include "modules/workspace/workspace_turn.h"
#include "cJSON.h"

#include <openssl/crypto.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int server_chat_original_submission_prepare(compute_ctx_t *cctx)
{
   if (!cctx->original_submission)
      return 0;
   host_text_status original_status = host_original_submission_consume(
       cctx->original_submission, cctx->req, &cctx->original_result);
   if (original_status == HOST_TEXT_ALREADY_DELIVERED)
   {
      cJSON *receipt = host_original_submission_delivered_json_v1(cctx->original_submission);
      if (!receipt)
         return -1;
      cJSON_Delete(receipt);
      host_original_submission_finish(cctx->original_submission, 0);
      return 1; /* No fresh canonical append, history, job, or model execution. */
   }
   if (original_status != HOST_TEXT_OK)
      return -1;
   cJSON *message = cJSON_GetObjectItemCaseSensitive(cctx->req, "message");
   cJSON *replacement = NULL;
   char *original_text = NULL;
   if (cJSON_IsString(message))
   {
      aimee_block_t block = {.type = AIMEE_BLK_TEXT, .text = cctx->original_result.text};
      aimee_message_t user = {.role = "user", .blocks = &block, .n_blocks = 1};
      replacement = aimee_ir_message_json(&user);
      original_text = message->valuestring;
   }
   else if (cJSON_IsObject(message))
   {
      aimee_message_t user = {0};
      int valid = !aimee_ir_message_parse(message, &user) && user.role &&
                  !strcmp(user.role, "user") && user.n_blocks == 1 &&
                  user.blocks[0].type == AIMEE_BLK_TEXT && user.blocks[0].text &&
                  !user.blocks[0].tool_source && !user.blocks[0].input_attachment;
      aimee_message_free(&user);
      if (valid)
      {
         replacement = cJSON_Duplicate(message, 1);
         cJSON *target =
             cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(replacement, "blocks"), 0);
         cJSON *text = cJSON_CreateString(cctx->original_result.text);
         if (!text || !cJSON_ReplaceItemInObjectCaseSensitive(target, "text", text))
         {
            cJSON_Delete(text);
            cJSON_Delete(replacement);
            replacement = NULL;
         }
         cJSON *source = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(message, "blocks"), 0);
         original_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(source, "text"));
      }
   }
   if (!replacement || !original_text)
   {
      cJSON_Delete(replacement);
      return -1;
   }
   OPENSSL_cleanse(original_text, strlen(original_text));
   if (!cJSON_ReplaceItemInObjectCaseSensitive(cctx->req, "message", replacement))
   {
      cJSON_Delete(replacement);
      return -1;
   }
   const char *session =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cctx->req, "aimee_session_id"));
   const cJSON *version = cJSON_GetObjectItemCaseSensitive(cctx->req, "ir_version");
   cctx->ir_delivery = cJSON_IsNumber(version) && version->valueint == 1;
   if (server_chat_ir_begin_original(cctx, session, cctx->original_result.text,
                                     cctx->original_result.attachment))
      return -1;
   cctx->original_admitted = 1;
   host_original_submission_finish(cctx->original_submission, 1);
   if (host_original_submission_documentary_required())
   {
      host_original_documentary *documentary = NULL;
      if (host_original_submission_documentary_retain(cctx->original_submission, &documentary) !=
          HOST_TEXT_OK)
         return -1;
      int result = server_session_capture_set_documentary(cctx->ir_capture, documentary);
      host_original_documentary_release(&documentary);
      if (result)
         return -1;
   }
   return 0;
}

int handle_delegate_launch(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   cJSON *plan = cJSON_GetObjectItemCaseSensitive(req, "plan");
   cJSON *jparallel = cJSON_GetObjectItemCaseSensitive(req, "parallel");
   cJSON *jcwd = cJSON_GetObjectItemCaseSensitive(req, "cwd");
   int max_concurrent =
       cJSON_IsNumber(jparallel) ? (int)jparallel->valuedouble : DB1_COORD_DEFAULT_PAR;
   const char *cwd = (cJSON_IsString(jcwd) && jcwd->valuestring[0]) ? jcwd->valuestring : "";
   delegate_launch_result_t result;
   char err[256] = "";
   if (delegate_launch_coord_job(plan, max_concurrent, cwd, &result, err, sizeof(err)) != 0)
      return server_send_error(conn, err[0] ? err : "delegate launch failed", NULL);
   server_coord_dispatcher_notify();
   cJSON *resp = jo_ok();
   cJSON_AddNumberToObject(resp, "plan_id", result.plan_id);
   cJSON_AddNumberToObject(resp, "job_id", result.job_id);
   cJSON_AddNumberToObject(resp, "tasks", result.tasks);
   cJSON_AddNumberToObject(resp, "max_concurrent", result.max_concurrent);
   cJSON_AddStringToObject(resp, "job_status", "pending");
   cJSON_AddStringToObject(resp, "status_command", "aimee job status <job_id>");
   return server_send_ok(conn, resp);
}

/* --- Public handlers (called from server dispatch) --- */

compute_ctx_t *create_compute_ctx(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   compute_ctx_t *cctx = calloc(1, sizeof(compute_ctx_t));
   if (!cctx)
      return NULL;

   cctx->server = ctx;
   cctx->async_slot = -1;
   /* dup() the fd so the compute worker holds its own reference.  If the
    * event loop closes conn->fd (client disconnect), the OS can recycle that
    * integer for the next accept().  Without dup, the worker would write
    * streaming output to an unrelated new connection — corrupting its auth
    * handshake and causing "server dropped connection" errors for other
    * clients.  With dup, close(conn->fd) merely frees the fd-table slot;
    * the underlying socket description stays alive until we close our copy. */
   /* A NULL conn is a server-initiated turn (no client socket): it streams to the
    * session's presence-event ring only. Used by chat.interrupt's auto-continue,
    * which dispatches the queued steer with no requesting connection. */
   if (!conn)
   {
      cctx->conn_fd = -1;
      cctx->conn_alive = 0;
   }
   else
   {
#ifdef AIMEE_POSIX
      int duped = dup(conn->fd);
      cctx->conn_fd = (duped >= 0) ? duped : conn->fd;
#else
      cctx->conn_fd = conn->fd;
#endif
      cctx->conn_alive = 1;
   }
   compute_ctx_capture_request_context(cctx, conn);

   /* Clone the request since the original will be freed after dispatch */
   cctx->req = cJSON_Duplicate(req, 1);

   /* Create per-context write mutex */
   pthread_mutex_t *write_mutex = malloc(sizeof *write_mutex);
   if (!cctx->req || !write_mutex)
   {
      free(write_mutex);
      compute_ctx_free(cctx);
      return NULL;
   }
   if (pthread_mutex_init(write_mutex, NULL))
   {
      free(write_mutex);
      compute_ctx_free(cctx);
      return NULL;
   }
   cctx->write_mutex = write_mutex;

   if (workspace_turn_mirror_capture(run_cmd_get_cwd(), &cctx->source_mirror))
   {
      compute_ctx_free(cctx);
      return NULL;
   }

   return cctx;
}

int handle_tool_execute(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   compute_ctx_t *cctx = create_compute_ctx(ctx, conn, req);
   if (!cctx)
      return server_send_error(conn, "out of memory", NULL);

   if (tool_execute_dispatch(ctx, cctx) != 0)
   {
      compute_ctx_free(cctx);
      return server_send_error(conn, "tool queue full", NULL);
   }

   return 0; /* Response will be sent by worker thread */
}

/* enforce-delegate-only: provider the CORE gateway policy calls to learn whether
 * usable delegates exist (so it strips provider-native sub-agent tools from
 * proxied requests — Codex et al. can't spawn their own sub-agents). Reads
 * agents.json, so cache for a short TTL — it runs on the gateway hot path.
 * Registered by server_install_gateway_delegate_policy() at boot. */
static int gw_delegate_available_provider(void)
{
   static time_t cached_at = 0;
   static int cached = 0;
   time_t now = time(NULL);
   if (cached_at == 0 || now - cached_at > 30)
   {
      cached = agent_any_delegate_available();
      cached_at = now;
   }
   return cached;
}

void server_install_gateway_delegate_policy(void)
{
   gateway_policy_set_delegates_available_provider(gw_delegate_available_provider);
   server_install_gw_completion_judge();
   server_install_liveness_classifier();
   server_install_roundtable_pipeline_eval();
}

/* Conn-free async delegate launch: create a durable, pollable delegate job and
 * dispatch it detached, returning the job_id (>0) or -1 with `err`. Pass the
 * originating `conn` (its caps + vault principal are captured for the foreign-cwd
 * trust check) or NULL for a server-initiated launch (CAPS_ALL, per-turn vault
 * TL). Shared by handle_delegate (which then replies on conn) and the sub-agent
 * interceptor in the hook path. */
int server_delegate_launch_async(server_ctx_t *ctx, server_conn_t *conn, cJSON *req, char *err,
                                 size_t errn)
{
   compute_ctx_t *cctx = create_compute_ctx(ctx, conn, req);
   if (!cctx)
   {
      if (err)
         snprintf(err, errn, "out of memory");
      return -1;
   }

   if (delegate_input_admit(cctx, 1))
   {
      compute_ctx_free(cctx);
      if (err)
         snprintf(err, errn, "delegate task requires a canonical request with user task text");
      return -1;
   }
   cJSON *jrole = cJSON_GetObjectItemCaseSensitive(req, "role");
   const char *requested_role = cJSON_IsString(jrole) ? jrole->valuestring : "execute";
   const char *role = delegate_role_canonicalize(requested_role);
   const char *prompt = cctx->delegate_task;

   /* Canonicalization fails CLOSED: with no delegates module registered it
      answers "" for every role, by design. That empty string used to travel on
      to the store, which refused it, and the caller was told the delegate JOB
      could not be created -- sending an operator to look at the store, the
      database and the bus, when the actual cause is a module that is not
      running and says so at startup. Name it here, where it is known. */
   if (requested_role[0] && !role[0])
   {
      aimee_log(LOG_ERROR, "delegate",
                "role '%s' could not be canonicalized: the delegates module is not registered, "
                "so every role fails closed and no delegation can start",
                requested_role);
      compute_ctx_free(cctx);
      if (err)
         snprintf(err, errn,
                  "delegate role '%s' is unavailable: the delegates module is not registered",
                  requested_role);
      return -1;
   }

   /* Cheap, request-only pre-flight validation (the persona check lives in the
    * MCP layer and the worker). */
   size_t prompt_length = server_delegate_input_task_size(&cctx->delegate_request);
   if (!prompt_length)
   {
      compute_ctx_free(cctx);
      if (err)
         snprintf(err, errn, "missing prompt");
      return -1;
   }
   if (prompt_length < 20)
   {
      if (err)
         snprintf(err, errn, "prompt too short (%zu chars)", prompt_length);
      compute_ctx_free(cctx);
      return -1;
   }

   char lease_owner[32];
   snprintf(lease_owner, sizeof(lease_owner), "%d", (int)getpid());
   /* A positive `via` pin is already an assignment, even if execution must wait
    * for provider capacity. Persist it at creation so the Go control plane's
    * unassigned-job lease cannot cancel a correctly seated roundtable member
    * merely because its worker has not started yet. Generic routing remains
    * empty until the worker actually selects an eligible agent. */
   cJSON *jvia = cJSON_GetObjectItemCaseSensitive(req, "via");
   const char *initial_agent =
       cJSON_IsString(jvia) && jvia->valuestring[0] ? jvia->valuestring : "";
   if (server_delegate_startup_reconcile() != 0)
   {
      compute_ctx_free(cctx);
      if (err)
         snprintf(err, errn,
                  "delegate startup reconciliation unavailable; retry after store attachment");
      return -1;
   }
   int job_id = db1_agent_job_create(role, prompt, initial_agent, lease_owner);
   if (job_id <= 0)
   {
      /* Say something. This refusal used to be silent everywhere -- the caller
         got "failed to create delegate job" and the server log had not one line
         about it, so there was no way to tell a store that refused the write
         from a store the daemon could not reach at all. The store call is the
         only thing that can fail here, and its return is the only evidence
         there is, so record it with the arguments that produced it. */
      aimee_log(LOG_ERROR, "delegate",
                "could not create the delegate job (store returned %d): role='%s' agent='%s' "
                "prompt=%zu bytes -- the delegation store write did not succeed",
                job_id, role ? role : "", initial_agent ? initial_agent : "",
                prompt ? strlen(prompt) : (size_t)0);
      compute_ctx_free(cctx);
      if (err)
         snprintf(err, errn, "could not create delegate job (store returned %d)", job_id);
      return -1;
   }

   cctx->background_job_id = job_id;
#ifdef AIMEE_POSIX
   if (cctx->conn_fd >= 0)
      close(cctx->conn_fd);
#endif
   cctx->conn_fd = -1;

   if (server_compute_delegate_dispatch(ctx, cctx) != 0)
   {
      db1_agent_job_update(job_id, "failed", 0, "compute queue full");
      compute_ctx_free(cctx);
      if (err)
         snprintf(err, errn, "compute queue full");
      return -1;
   }
   return job_id;
}

int handle_delegate(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   /* Async-only (WP-B): every delegate is a durable, pollable job. There is no
    * synchronous delegate path — the connection is closed at dispatch and the
    * caller polls delegate.status. The legacy `background` request field is
    * accepted-and-ignored for one release (older clients may still send it). */
   /* A caller that supplies an execution key is asking to replay its own step,
    * not to launch a second delegate for it. Resolve the reservation, launch,
    * and record it here, on the side that owns agent_jobs: when the ledger lived
    * across the network from the launch, a crash between the two left a
    * paid-for job that nothing could replay. */
   const char *execution_key = request_context_idempotency_key();
   char participant[DB1_AJ_PARTICIPANT_LEN] = "";
   int job_id = 0;
   int reservation_found =
       execution_key[0] &&
       db1_delegate_reservation_get(execution_key, &job_id, participant, sizeof(participant)) == 0;
   cJSON *replay_only = cJSON_GetObjectItemCaseSensitive(req, "replay_only");
   cJSON *work_item = cJSON_GetObjectItemCaseSensitive(req, "work_item_id");
   if (!reservation_found && cJSON_IsTrue(replay_only) && cJSON_IsString(work_item))
      reservation_found =
          db1_delegate_reservation_adopt_sole_legacy(execution_key, work_item->valuestring, &job_id,
                                                     participant, sizeof(participant)) == 0;
   if (reservation_found)
   {
      cJSON *replayed = jo_ok();
      cJSON_AddNumberToObject(replayed, "job_id", job_id);
      if (participant[0])
         cJSON_AddStringToObject(replayed, "participant", participant);
      cJSON_AddStringToObject(replayed, "job_status", "pending");
      cJSON_AddBoolToObject(replayed, "replayed", 1);
      return server_send_ok(conn, replayed);
   }

   /* A replay-only caller has already reconciled this step's spend. With no
    * reservation to replay there is nothing to serve, and launching would be
    * unreconciled duplicate spend, so report the absence instead. */
   if (cJSON_IsTrue(replay_only))
   {
      cJSON *absent = jo_ok();
      cJSON_AddNumberToObject(absent, "job_id", 0);
      cJSON_AddStringToObject(absent, "error", "no delegate reservation to replay");
      return server_send_ok(conn, absent);
   }

   char err[80] = "";
   job_id = server_delegate_launch_async(ctx, conn, req, err, sizeof(err));
   if (job_id <= 0)
      return server_send_error(conn, err[0] ? err : "failed to launch delegate", NULL);

   cJSON *resp = jo_ok();
   cJSON_AddNumberToObject(resp, "job_id", job_id);
   db1_agent_job_t job;
   if (db1_agent_job_get(job_id, &job) == 0)
   {
      if (job.participant_token[0])
      {
         snprintf(participant, sizeof(participant), "%s", job.participant_token);
         cJSON_AddStringToObject(resp, "participant", job.participant_token);
      }
      db1_agent_job_free(&job);
   }
   /* Reserve only after the launch produced a usable job id. A reservation
    * written first would make every retry replay a launch that never happened. */
   if (execution_key[0])
   {
      db1_delegate_reservation_save(execution_key,
                                    cJSON_IsString(work_item) ? work_item->valuestring : "", job_id,
                                    participant);
   }
   cJSON *jwait = cJSON_GetObjectItemCaseSensitive(req, "wait");
   if (cJSON_IsTrue(jwait))
   {
      cJSON *jwait_ms = cJSON_GetObjectItemCaseSensitive(req, "wait_timeout_ms");
      int wait_ms = (cJSON_IsNumber(jwait_ms) && jwait_ms->valueint > 0) ? jwait_ms->valueint : 0;
      db1_agent_job_t finished;
      if (compute_wait_for_background_job(job_id, wait_ms, &finished) == 0)
      {
         cJSON_AddStringToObject(resp, "job_status", finished.status);
         cJSON_AddBoolToObject(resp, "waited", 1);
         if (finished.agent_name[0])
            cJSON_AddStringToObject(resp, "agent", finished.agent_name);
         if (finished.result && finished.result[0])
            cJSON_AddStringToObject(resp, "response", finished.result);
         if (finished.cost_known)
            cJSON_AddNumberToObject(resp, "cost_usd", finished.cost_usd);
         cJSON_AddNumberToObject(resp, "turns", finished.cursor_turn);
         db1_agent_job_free(&finished);
         return server_send_ok(conn, resp);
      }
      cJSON_AddBoolToObject(resp, "waited", 1);
      cJSON_AddBoolToObject(resp, "timed_out", 1);
      cJSON_AddStringToObject(resp, "job_status", "running");
      return server_send_ok(conn, resp);
   }
   cJSON_AddStringToObject(resp, "job_status", "pending");
   return server_send_ok(conn, resp);
}

/* Resolve the one runtime panel contract shared by aggregate and roundtable.
 * A saved preset contributes its exact seats. Only the no-preset fallback is
 * synthesized, and that helper has a structural two-seat maximum. */
static int prepare_roundtable_panel(cJSON *req, ensemble_panel_t *panel, agent_config_t *acfg,
                                    char *err, size_t err_n)
{
   cJSON *jrt = cJSON_GetObjectItemCaseSensitive(req, "roundtable");
   if (jrt && !cJSON_IsString(jrt))
   {
      snprintf(err, err_n, "roundtable must name a saved preset");
      return -1;
   }
   const char *requested = cJSON_IsString(jrt) ? jrt->valuestring : NULL;
   return ensemble_prepare_runtime_panel(requested, panel, acfg, err, err_n);
}

/* Mixture-of-Agents ensemble aggregate. Reached over the first-class
 * POST /v1/delegate/aggregate route (method "delegate.aggregate"), dispatched
 * async via rh_dispatch_op_async onto a detached op-run worker (never the
 * buffered listener — the LLM fan-out may block here); result finalized into
 * /v1/runs/{id}. */
int handle_delegate_aggregate(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   aimee_request_t input = {0};
   char *prompt = NULL;
   if (server_delegate_input_parse(req, 1, &input, &prompt))
      return server_send_error(conn, "missing canonical ensemble task", NULL);
   server_delegate_input_attenuate(&input);
   size_t prompt_length = server_delegate_input_task_size(&input);
   free(prompt);
   if (prompt_length < 20)
   {
      char errmsg[80];
      snprintf(errmsg, sizeof(errmsg), "ensemble prompt too short (%zu chars, min 20)",
               prompt_length);
      aimee_request_free(&input);
      return server_send_error(conn, errmsg, NULL);
   }

   ensemble_panel_t panel;
   ensemble_panel_from_config(&panel);
   agent_config_t acfg;
   memset(&acfg, 0, sizeof(acfg));
   if (agent_load_config(&acfg) != 0)
   {
      aimee_request_free(&input);
      return server_send_error(conn, "could not load agents.json", NULL);
   }
   char pin_err[256] = "no enabled review agent is currently available";
   if (prepare_roundtable_panel(req, &panel, &acfg, pin_err, sizeof pin_err) != 0)
   {
      aimee_request_free(&input);
      return server_send_error(conn, pin_err, NULL);
   }
   server_compute_bind_session_creds(req);

   delegate_ensemble_result_t result;
   int rc = delegate_ensemble_run(&acfg, &panel, &input, &result);
   aimee_request_free(&input);
   if (rc != 0)
      return server_send_error(conn, "ensemble run failed (no enabled agents in agents.json?)",
                               NULL);

   cJSON *canonical =
       result.canonical_response ? aimee_ir_response_json(result.canonical_response) : NULL;
   if (!result.success || !canonical ||
       aimee_ir_response_complete_text_valid(result.canonical_response) != 0)
   {
      cJSON_Delete(canonical);
      delegate_ensemble_result_free(&result);
      return server_send_error(conn, "ensemble returned no complete canonical outcome", NULL);
   }
   char *display = aimee_ir_response_text_alloc(result.canonical_response);
   if (!display)
   {
      cJSON_Delete(canonical);
      delegate_ensemble_result_free(&result);
      return server_send_error(conn, "could not render ensemble outcome", NULL);
   }
   cJSON *resp = jo_ok();
   cJSON_AddItemToObject(resp, "ir", canonical);
   cJSON_AddStringToObject(resp, "response", display);
   free(display);
   cJSON_AddBoolToObject(resp, "degraded", result.degraded ? 1 : 0);
   cJSON_AddBoolToObject(resp, "cost_capped", result.cost_capped ? 1 : 0);
   cJSON_AddNumberToObject(resp, "participants_total", result.participants_total);
   cJSON_AddNumberToObject(resp, "participants_failed", result.participants_failed);
   cJSON_AddNumberToObject(resp, "cost_usd", result.cost_usd);
   delegate_ensemble_result_free(&result);
   return server_send_ok(conn, resp);
}
