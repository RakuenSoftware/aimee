#include "host_original_text.h"
#include "host_input_attachment.h"
#include <aimee/translation/aimee_backend.h>
#include "aimee.h"
#include "wire_fence.h"
#include "request_context.h"
#include "ingress_preinject.h"
#include "server.h"
#include "agent_admission.h"
#include "agent_config.h" /* agent_request_cancelled — server-owned turn lifecycle */
#include "aimee_errors.h"
#include "aimee_sha256.h"
#include "array_grow.h"
#include "json_int64.h"
#include "db1_client/db1.h"
#include "db1_client/delegations.h" /* db1_delegation_spawn_is_stopped — admission cancel poll */
#include <aimee/delegates/delegate_role.h>
#include <aimee/delegates/delegate_launch_args.h>
#include "role_templates.h"
#include "provider_catalog.h"
#include "modules/kb/c/agent_hints.h"
#include "modules/kb/c/rules.h"
#include "modules/kb/c/tasks.h"
#include "kb_client.h"
#include "agent.h"
#include "agent_protocol.h"
#include "server_session_log.h"
#include <aimee/ir/session_event.h>
#include "agent_request_shaping.h"
#include "agent_result_cache.h"
#include "agent_request_build.h" /* canonical builders + provider predicates */
#include <aimee/tools/agent_tools.h>
#include "agent_tunnel.h"
#include "config.h"
#include "config_client.h"
#include <aimee/delegates/delegate_driver.h>
#include "http_retry.h"
#include "log.h"
#include "model_sampling.h"
#include "payload_rewrite.h"
#include "aimee/module-runtime/pre_llm_hook.h"
#include "prompts.h"
#include "util.h"
#include "cJSON.h"
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>

int agent_request_tool_loop_remaining_ms(const agent_config_t *cfg)
{
   if (!cfg || cfg->tool_loop_timeout_ms_cap <= 0 || cfg->tool_loop_deadline_ms <= 0)
      return 0;
   struct timespec now;
   if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
      return cfg->tool_loop_timeout_ms_cap;
   int64_t now_ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
   int64_t remaining = cfg->tool_loop_deadline_ms - now_ms;
   if (remaining <= 0)
      return -1;
   if (remaining > INT_MAX)
      return INT_MAX;
   return (int)remaining;
}

static int agent_apply_request_tool_loop_cap(const agent_config_t *cfg, agent_t *agent,
                                             agent_result_t *out)
{
   int remaining = agent_request_tool_loop_remaining_ms(cfg);
   if (remaining < 0)
   {
      if (out)
         snprintf(out->error, sizeof(out->error),
                  "tool loop total timeout exceeded across delegate retry/fallback attempts");
      return -1;
   }
   if (remaining > 0 &&
       (agent->tool_loop_timeout_ms_cap <= 0 || agent->tool_loop_timeout_ms_cap > remaining))
      agent->tool_loop_timeout_ms_cap = remaining;
   return 0;
}
const char *delegation_active_id(void);
void agent_reject_degenerate_plain_response(agent_result_t *out, const char *agent_name);
static int active_delegation_stopped(char *buf, size_t bufsz)
{
   const char *delegation_id = delegation_active_id();
   if (!delegation_id || !delegation_id[0])
      return 0;
   char reason[32];
   if (db1_delegation_spawn_stop_reason(delegation_id, reason, sizeof(reason)) != 1)
      return 0;
   if (buf && bufsz > 0)
      snprintf(buf, bufsz, "delegate %s (%s)", reason, delegation_id);
   return 1;
}

static int agent_uses_provider_cli(const agent_t *agent)
{
   return agent && (strcmp(agent->backend, AGENT_BACKEND_PROVIDER_CLI) == 0 ||
                    strcmp(agent->backend, AGENT_BACKEND_CLI_STDIO) == 0 ||
                    strcmp(agent->backend, AGENT_BACKEND_TMUX_CLI) == 0);
}

static int agent_uses_mistral_delegate_path(const agent_t *agent)
{
   if (!agent)
      return 0;
   if (strcmp(agent->provider, "mistral") == 0)
      return 1;
   return strcmp(agent->backend, AGENT_BACKEND_PROVIDER_CLI) == 0 &&
          (strcmp(agent->cli_kind, "mistral") == 0 ||
           strcmp(agent->cli_kind, "mistral-plan") == 0 || strcmp(agent->cli_kind, "vibe") == 0 ||
           strcmp(agent->cli_kind, "vibe-plan") == 0);
}

static void agent_apply_runtime_config(agent_t *agent)
{
   if (!agent)
      return;
   agent->autonomous = config_autonomous();
}

extern const char *delegation_active_id(void);

/* Apply config -> the admission controller from the module's version contract.
 * The acquire runs per turn, so the cheap version call avoids filesystem
 * coupling while still picking up every committed module mutation. */
static void admission_ensure_configured(void)
{
   static int configured;
   static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
   int changed = config_client_changed();
   pthread_mutex_lock(&mu);
   if (!configured || changed > 0)
   {
      if (changed > 0 && config_client_refresh() != 0)
      {
         pthread_mutex_unlock(&mu);
         return;
      }
      int global_max = config_maximum_total_concurrent_agent_sessions() > 0
                           ? config_maximum_total_concurrent_agent_sessions()
                           : AGENT_ADMISSION_DEFAULT_GLOBAL_MAX;
      int default_model = config_concurrency_default() > 0 ? config_concurrency_default() : 5;
      agent_admission_model_limit_t overrides[CONFIG_CONCURRENCY_MAX_ENTRIES];
      int n = 0;
      int entries = config_concurrency_per_model_count();
      for (int i = 0; i < entries && n < CONFIG_CONCURRENCY_MAX_ENTRIES; i++)
      {
         config_concurrency_entry_t e;
         if (config_concurrency_per_model_at(i, &e) != 0)
            continue;
         snprintf(overrides[n].model, sizeof(overrides[n].model), "%.*s",
                  (int)sizeof(overrides[n].model) - 1, e.key);
         overrides[n].limit = e.limit;
         n++;
      }
      agent_admission_configure(global_max, default_model, overrides, n);
      configured = 1;
   }
   pthread_mutex_unlock(&mu);
}

/* Fan-out / fallback callers must try a DIFFERENT agent when one is at its limit rather
 * than block; they set this thread-local so the admission acquire fails fast. Default (0)
 * blocks and queues — the right behaviour for a pinned turn (e.g. `delegate --via <agent>`,
 * or a single-agent chat/panel turn). Thread-local so the ~15 callers stay untouched. */
static __thread int tl_admission_fail_fast = 0;
void agent_dispatch_set_fail_fast(int on)
{
   tl_admission_fail_fast = on ? 1 : 0;
}

/* Abandon a queued turn if its delegation was stopped (cancel_ctx is the delegation id). */
static int admission_cancel_poll(const char *deleg_id)
{
   return (deleg_id && deleg_id[0]) ? db1_delegation_spawn_is_stopped(deleg_id) : 0;
}

/* The admission execution-context handle. A delegation is its own context (stable across
 * the delegate's turns, distinct per fan-out sibling); otherwise the session+agent binding
 * (a persistent CLI pane / repeated same-agent turns in a session reuse the one slot). */
static const char *admission_ctx(const agent_t *ag, char *buf, size_t n)
{
   const char *deleg = delegation_active_id();
   if (deleg && deleg[0])
      return deleg;
   const char *sid = session_id();
   snprintf(buf, n, "%s:%s", (sid && sid[0]) ? sid : "local", ag->name);
   return buf;
}

/* Scoped to a non-tool pure-text transform. User/native sessions retain their
 * own canonical execution/cache owners and never read a role-result cache. */
static _Thread_local const char *result_cache_role;

/* THE single per-agent turn executor — see agent_exec.h. Every model turn (panel
 * lens, ensemble reference, delegate, fallback peer, chat/responses passthrough,
 * aux) routes through here so admission control (global + per-agent + per-model caps)
 * and provider-health recording are enforced in ONE place instead of being
 * re-implemented (and forgotten) per dispatch path.
 *
 * Health-domain note: this deliberately WIDENS provider-health accounting to the
 * OpenAI-compatible ingress and the aux router, which previously bypassed it — a
 * failing model on those paths now degrades its catalog health like any other
 * turn (intended: one health signal per provider, whatever drove the call).
 *
 * Slot safety: there is no non-local exit between acquire and release — the
 * executors (agent_execute / agent_execute_with_tools_for_role) return normally
 * (C has no exceptions), so the release always runs and a slot is never leaked. */
static int agent_execute_plain_request(const agent_t *agent, const aimee_request_t *request,
                                       agent_result_t *out, int host_text_profile);

static int host_request_supported(const aimee_request_t *request, int use_tools)
{
   return agent_host_request_supported(request, use_tools);
}

static int agent_dispatch_one_internal(const agent_t *ag, const agent_network_t *net,
                                       const char *role, const aimee_request_t *request,
                                       int use_tools, agent_result_t *out,
                                       aimee_response_t *response, int host_text_profile,
                                       const cJSON *input_attachment)
{
   if (!ag || !out)
      return -1;
   /* Every return leaves a fresh owned canonical result. */
   memset(out, 0, sizeof(*out));
   if (!request || aimee_ir_request_admit(request) ||
       (host_text_profile && !host_request_supported(request, use_tools)))
   {
      snprintf(out->error, sizeof out->error, "unsupported canonical execution request");
      return AGENT_RC_CONTEXT_REFUSED;
   }
   /* The tools executor dereferences `net`; a plain completion ignores it. Enforce
    * the precondition (net != NULL when use_tools) so a future caller that flips
    * use_tools without supplying a network fails cleanly instead of crashing. */
   if (use_tools && !net)
   {
      snprintf(out->error, sizeof(out->error), "agent_dispatch_one: use_tools requires network");
      return -1;
   }
   admission_ensure_configured();

   /* Admission choke point: acquire a slot subject to the global, per-agent and
    * per-model caps (fail-closed — an unconfigured/invalid agent is rejected, never
    * waved through). A pinned turn blocks and queues; a fan-out/fallback caller
    * (tl_admission_fail_fast) gets a DISTINCT at-limit signal instead so it can pick a
    * different agent. Return BEFORE any health recording — saturation is a load signal,
    * not a provider fault. */
   char admit_ctxbuf[192];
   const char *admit_deleg = delegation_active_id();
   /* Generic ACP may not disclose its provider model. Use one conservative
    * external-agent concurrency bucket only; keep actual model metadata unknown. */
   const char *admission_model = ag->model;
   if (!admission_model[0] && !strcmp(ag->backend, AGENT_BACKEND_PROVIDER_CLI) &&
       !strcmp(ag->cli_kind, "acp"))
      admission_model = "acp:unknown-model";
   agent_admit_req_t admit_req = {
       .ctx_handle = admission_ctx(ag, admit_ctxbuf, sizeof(admit_ctxbuf)),
       .agent = ag->name,
       .model = admission_model,
       .per_agent_max = ag->max_parallel,
       .priority = (admit_deleg && admit_deleg[0]) ? AGENT_ADMIT_PRIORITY_BACKGROUND
                                                   : AGENT_ADMIT_PRIORITY_INTERACTIVE,
       .flags = tl_admission_fail_fast ? AGENT_ADMIT_NONBLOCKING : 0u,
       .cancel_fn = admission_cancel_poll,
       .cancel_ctx = (admit_deleg && admit_deleg[0]) ? admit_deleg : NULL,
   };
   agent_slot_t *admit_slot = agent_admission_acquire(&admit_req, NULL);
   if (!admit_slot)
   {
      snprintf(out->agent_name, MAX_AGENT_NAME, "%s", ag->name);
      /* Aimee-internal back-pressure, not a provider fault: tag it with the aimee
       * error SLUG (not the numeric code) so it's identifiable wherever out->error
       * surfaces. The slug carries no digits, so it can't collide with
       * agent_error_is_retryable's "502"/"503"/... substring scan the way a numeric
       * code could; the "at concurrency limit" substring stays intact too. */
      snprintf(out->error, sizeof(out->error),
               "agent '%s' at concurrency limit (max_parallel=%d) [aimee_err=%s]", ag->name,
               ag->max_parallel, aimee_err_slug(AIMEE_ERR_CONCURRENCY_LIMIT));
      return AGENT_RC_AT_LIMIT;
   }
   /* The durable id is thread-local (agent_tasks.c), so overlapping workers
    * cannot cross-attribute jobs. Persist only after admission: this agent is
    * now actually being attempted, rather than merely considered or saturated. */
   int durable_job_id = agent_get_durable_job_id();
   if (durable_job_id > 0)
      db1_agent_job_set_agent(durable_job_id, ag->name);
   host_text_owned normalized_prompt = {0};
   aimee_request_t normalized_request = {0};
   const char *canonical_prompt = NULL;
   host_text_status normalization = HOST_TEXT_PASSTHROUGH;
   int plain_user =
       request->n_messages == 1 && request->messages[0].role &&
       !strcmp(request->messages[0].role, "user") && request->messages[0].n_blocks == 1 &&
       request->messages[0].blocks[0].type == AIMEE_BLK_TEXT && request->messages[0].blocks[0].text;
   if (plain_user)
      canonical_prompt = request->messages[0].blocks[0].text;
   if (!input_attachment && !role && plain_user)
      normalization = host_text_apply(HOST_TEXT_PLAIN_PROMPT, canonical_prompt,
                                      strlen(canonical_prompt), &normalized_prompt);
   else if (!input_attachment && host_text_required())
      normalization = HOST_TEXT_UNSUPPORTED;
   if (normalization < 0 || normalized_prompt.sidecars_len ||
       (normalization == HOST_TEXT_OK && aimee_ir_request_clone(request, &normalized_request)))
   {
      host_text_destroy(&normalized_prompt);
      agent_admission_release(admit_slot);
      snprintf(out->error, sizeof out->error, "original text admission unavailable");
      return AGENT_RC_CAPTURE_FAILED;
   }
   if (normalization == HOST_TEXT_OK)
   {
      char *owned = strdup(normalized_prompt.text);
      if (!owned)
      {
         aimee_request_free(&normalized_request);
         host_text_destroy(&normalized_prompt);
         agent_admission_release(admit_slot);
         return AGENT_RC_CAPTURE_FAILED;
      }
      free(normalized_request.messages[0].blocks[0].text);
      normalized_request.messages[0].blocks[0].text = owned;
      request = &normalized_request;
      canonical_prompt = owned;
   }
   server_session_log_t *log_scope = NULL;
   /* Only an admitted chat owner can grant replies to a private child capture.
    * Headless internal attempts retain the default-denied owner snapshot. */
   int capture = -1, rc;
   const request_context_t *owner = request_context_get();
   if (agent_request_cancelled() || admission_cancel_poll(admit_deleg) ||
       (owner && owner->context_refused))
   {
      rc = AGENT_RC_CONTEXT_REFUSED;
      snprintf(out->error, sizeof out->error, "delegate request cancelled or refused");
   }
   else
   {
      capture =
          input_attachment
              ? (!role && plain_user ? server_session_log_begin_original(
                                           canonical_prompt, input_attachment, ag->name,
                                           ag->provider, ag->model, &log_scope)
                                     : -1)
              : server_session_log_begin_selected(
                    role, host_text_profile ? &request->messages[0] : NULL, ag->name, ag->provider,
                    ag->model, owner && owner->control_reply_capability, &log_scope);
      if (capture < 0)
      {
         rc = AGENT_RC_CAPTURE_FAILED;
         snprintf(out->error, sizeof out->error, "cannot admit canonical session capture");
      }
      else if (use_tools || agent_uses_provider_cli(ag))
         rc = host_text_profile
                  ? agent_execute_with_tools_for_role(ag, net, role, request, out)
                  : agent_execute_request_with_tools(ag, net, role, request, response, out);
      else
      {
         aimee_session_event_t event = {
             .kind = AIMEE_SESSION_MESSAGE, .message_id = "user", .message = &request->messages[0]};
         if (!host_text_profile && aimee_ir_session_emit(&event))
            rc = AGENT_RC_CAPTURE_FAILED;
         else
         {
            const char *previous_cache_role = result_cache_role;
            result_cache_role = host_text_profile && role && role[0] &&
                                        !agent_get_request_session()[0] &&
                                        delegate_role_result_cache_enabled(role)
                                    ? role
                                    : NULL;
            rc = agent_execute_plain_request(ag, request, out, host_text_profile);
            result_cache_role = previous_cache_role;
         }
      }
   }
   if (log_scope && capture == 0)
   {
      char principal[VAULT_PRINCIPAL_MAX];
      if (server_session_log_identity(out->canonical_session_id, sizeof out->canonical_session_id,
                                      principal, sizeof principal))
         rc = AGENT_RC_CAPTURE_FAILED;
   }
   if (server_session_log_finish(log_scope, rc == 0 && out->success, out->error))
      rc = AGENT_RC_CAPTURE_FAILED;
   agent_admission_release(admit_slot);
   if (rc == AGENT_RC_CAPTURE_FAILED || aimee_ir_session_capture_failed())
   {
      rc = AGENT_RC_CAPTURE_FAILED;
      out->success = 0;
      snprintf(out->stop_reason, sizeof out->stop_reason, "capture_failed");
      if (!out->error[0])
         snprintf(out->error, sizeof out->error, "canonical capture failed");
   }
   if (rc == 0 && !out->cache_hit)
      provider_catalog_record_success(ag->name);
   else if (rc != 0 && !agent_rc_is_local_refusal(rc))
   {
      const char *ec = agent_error_is_registration_failure(out->error) ? "registration_error"
                       : agent_error_is_retryable(out->error)          ? "retryable"
                                                                       : "error";
      provider_catalog_record_failure(ag->name, ec);
      /* Surface WHY a delegate attempt failed. Without this the only trace of a failed
       * turn is the downstream "fallback: trying same-tier agent" line, which hides the
       * reason — so a delegate that loops/falls-back to no diff is undiagnosable from the
       * log. The tool-progress counters distinguish "model produced no/no-usable tool
       * call" (tool_calls low or successful_tool_calls==0) from a provider/transport
       * error, and stop_reason shows how the provider ended the turn. */
      aimee_log(LOG_WARN, "agent",
                "delegate '%s' attempt failed (rc=%d, class=%s, turns=%d, tool_calls=%d, "
                "successful=%d, stop=%s): %s",
                ag->name, rc, ec, out->turns, out->tool_calls, out->successful_tool_calls,
                out->stop_reason[0] ? out->stop_reason : "-",
                out->error[0] ? out->error : "(no error text)");
   }
   aimee_request_free(&normalized_request);
   host_text_destroy(&normalized_prompt);
   return rc;
}

/* Trusted C original-input adapter only; no command/JSON registration. */
__attribute__((used, externally_visible, retain)) int
agent_dispatch_original_input(const agent_t *agent, const agent_network_t *network,
                              const char *system, const char *safe_prompt, const cJSON *attachment,
                              int max_tokens, double temperature, int use_tools,
                              agent_result_t *out)
{
   aimee_block_t block = {.type = AIMEE_BLK_TEXT, .text = (char *)safe_prompt};
   aimee_message_t message = {.role = "user", .blocks = &block, .n_blocks = 1};
   aimee_block_t policy = {.type = AIMEE_BLK_TEXT, .text = (char *)system};
   aimee_request_t request = {.model = (char *)agent->model,
                              .messages = &message,
                              .n_messages = 1,
                              .system = system && system[0] ? &policy : NULL,
                              .n_system = system && system[0] ? 1 : 0,
                              .max_tokens = max_tokens,
                              .has_max_tokens = 1,
                              .temperature = temperature,
                              .has_temperature = 1};
   return agent_dispatch_one_internal(agent, network, NULL, &request, use_tools, out, NULL, 1,
                                      attachment);
}

int agent_dispatch_one(const agent_t *agent, const agent_network_t *network, const char *role,
                       const aimee_request_t *request, int use_tools, agent_result_t *out)
{
   return agent_dispatch_one_internal(agent, network, role, request, use_tools, out, NULL, 1, NULL);
}

/* Per-thread tool-mode override for agent_run; see agent_run_force_no_tools. */
static __thread int tl_force_no_tools = 0;
static __thread int tl_native_turn_limit = 0;
static __thread int tl_require_initial_tool_call = 0;
void agent_run_force_no_tools(int on)
{
   tl_force_no_tools = on ? 1 : 0;
}

void agent_run_require_initial_tool_call(int on)
{
   tl_require_initial_tool_call = on ? 1 : 0;
}

/* Text projections are routing/hint metadata. Dispatch retains the request. */
static const char *host_request_query(const aimee_request_t *request, char *query, size_t size)
{
   if (request->n_messages == 1 && request->messages[0].n_blocks == 1 &&
       request->messages[0].blocks[0].type == AIMEE_BLK_TEXT &&
       aimee_ir_block_model_visible(&request->messages[0].blocks[0]))
      return request->messages[0].blocks[0].text;
   aimee_ir_last_user_text(request, query, size);
   return query[0] ? query : "Continue the admitted conversation.";
}

/* Add consumed host context without rebuilding the input message. */
static int host_request_with_hint(const aimee_request_t *source, const char *hint,
                                  aimee_request_t *out)
{
   if (aimee_ir_request_clone(source, out))
      return -1;
   if (out->n_messages < 1)
      goto fail;
   aimee_message_t *message = &out->messages[out->n_messages - 1];
   if (strcmp(message->role, "user"))
   {
      aimee_message_t *messages =
          realloc(out->messages, (size_t)(out->n_messages + 1) * sizeof *messages);
      if (!messages)
         goto fail;
      out->messages = messages;
      message = &messages[out->n_messages++];
      *message = (aimee_message_t){.role = strdup("user")};
      if (!message->role)
         goto fail;
   }
   char *text = strdup(hint);
   aimee_block_t *blocks =
       realloc(message->blocks, (size_t)(message->n_blocks + 1) * sizeof *blocks);
   if (!text || !blocks)
   {
      free(text);
      if (blocks)
         message->blocks = blocks;
      goto fail;
   }
   message->blocks = blocks;
   message->content_scalar = 0;
   aimee_block_t *block = &blocks[message->n_blocks++];
   *block = (aimee_block_t){.type = AIMEE_BLK_TEXT, .text = text};
   aimee_ir_block_set_context(block, AIMEE_CTX_ORIGIN_MEMORY, AIMEE_CTX_AUTH_EVIDENCE,
                              AIMEE_CTX_TRUST_UNVERIFIED, AIMEE_CTX_SENS_INTERNAL, 1, NULL, NULL,
                              0);
   out->mutated = 1;
   return 0;
fail:
   aimee_request_free(out);
   return -1;
}

int agent_run(agent_config_t *cfg, const char *role, const aimee_request_t *request,
              agent_result_t *out)
{
   memset(out, 0, sizeof(*out));
   if (!host_request_supported(request, 1))
   {
      snprintf(out->error, sizeof out->error, "unsupported canonical routing request");
      return AGENT_RC_CONTEXT_REFUSED;
   }
   const char *system_prompt = request->n_system ? request->system[0].text : NULL;
   char query[4096];
   const char *user_prompt = host_request_query(request, query, sizeof query);
   int max_tokens = request->has_max_tokens ? request->max_tokens : 0;

   cfg->route_input_tokens = (int)((strlen(system_prompt ? system_prompt : "") +
                                    strlen(user_prompt ? user_prompt : "") + 3) /
                                   4);
   cfg->route_output_tokens = max_tokens > 0 ? max_tokens : 4096;

   /* Route to the best agent for the role (cost-tier), then retry other viable
    * agents at random until one succeeds. This replaces the configured
    * fallback_chain: eligibility + retry-until-viable is the whole mechanism. A
    * DOWN agent is never tried (agent_is_available_for_routing filters it). */
   const char *tried[MAX_AGENTS];
   int ntried = 0;
   for (int attempt = 0; attempt <= MAX_AGENTS; attempt++)
   {
      agent_t *ag;
      if (attempt == 0)
         ag = agent_route(cfg, role); /* preferred (cost-tier) pick first */
      else
      {
         int idx = delegate_pick_for_role(cfg, role, tried, ntried);
         ag = idx >= 0 ? &cfg->agents[idx] : NULL;
      }
      if (!ag)
      {
         if (attempt == 0 && !agent_route_last_was_module_fault())
            continue; /* empty primary route -> consider remaining eligible agents */
         break;       /* no viable agent remains */
      }

      /* tl_force_no_tools: the delegate no-tools path (CLI --no-tools ->
       * force_tools=0) sets this so a tools-capable agent on an exec role does
       * not silently re-enable tools here and ignore the caller's decision. */
      int use_tools = tl_force_no_tools ? 0
                                        : (agent_uses_provider_cli(ag) ||
                                           (ag->tools_enabled && agent_is_exec_role(ag, role)));
      agent_apply_runtime_config(ag);
      if (agent_apply_request_tool_loop_cap(cfg, ag, out) != 0)
         break;
      ag->ablation = cfg->ablation;
      ag->write_capable = use_tools && delegate_role_is_write(role) ? 1 : 0;

      char *hint = agent_uses_mistral_delegate_path(ag)
                       ? NULL
                       : kb_client_agent_hint_consume(role, user_prompt);
      aimee_request_t enhanced = {0};
      int prepared = !hint || !use_tools || !host_request_with_hint(request, hint, &enhanced);
      free(hint);
      agent_result_clear_response(out);
      int rc = prepared
                   ? agent_dispatch_one(ag, &cfg->network, role,
                                        enhanced.n_messages ? &enhanced : request, use_tools, out)
                   : AGENT_RC_CONTEXT_REFUSED;
      aimee_request_free(&enhanced);

      if (rc == 0)
      {
         if (!out->cache_hit)
         {
            agent_log_call(out, role);
         }
         return 0;
      }
      if (agent_rc_is_local_refusal(rc))
         return rc;
      if (cfg->route_pinned)
      {
         agent_result_clear_response(out);
         break;
      }
      /* At-limit or a real failure: either way skip this agent and try the next
       * (health already recorded by agent_dispatch_one for a real failure). */
      if (ntried < MAX_AGENTS)
         tried[ntried++] = ag->name;
   }

   agent_result_clear_response(out);
   if (!out->error[0])
      agent_route_failure_message(role, out->error, sizeof(out->error));
   return -1;
}

/* One-shot, TOOL-FREE text generation for UI drafting (e.g. "draft this proposal
 * with a delegate"). Deliberately NOT the agentic delegate path: it selects a
 * single non-CLI (HTTP-provider) agent — preferring `agent_name` if given, else
 * the default, else the first enabled non-CLI agent — clones it, forces
 * write_capable off, and calls the plain canonical completion owner directly.
 * No provider-CLI, no exec role, no worktree, no tools: the model can only return
 * canonical response. Returns 0 on success, -1 otherwise.
 * Provider-CLI agents are refused as drafters precisely because they are agentic. */
int agent_generate(agent_config_t *cfg, const char *agent_name, const aimee_request_t *request,
                   agent_result_t *out)
{
   memset(out, 0, sizeof(*out));
   if (!cfg || !host_request_supported(request, 0))
   {
      snprintf(out->error, sizeof(out->error), "unsupported drafting request");
      return -1;
   }
   /* Pick a non-CLI (non-agentic) drafter. */
   agent_t *pick = NULL;
   if (agent_name && agent_name[0])
   {
      agent_t *a = agent_find(cfg, agent_name);
      if (a && a->enabled && !agent_uses_provider_cli(a))
         pick = a;
   }
   if (!pick && cfg->default_agent[0])
   {
      agent_t *a = agent_find(cfg, cfg->default_agent);
      if (a && a->enabled && !agent_uses_provider_cli(a))
         pick = a;
   }
   for (int i = 0; !pick && i < cfg->agent_count; i++)
      if (cfg->agents[i].enabled && !agent_uses_provider_cli(&cfg->agents[i]))
         pick = &cfg->agents[i];
   if (!pick)
   {
      snprintf(out->error, sizeof(out->error), "no non-CLI delegate available for drafting");
      return -1;
   }

   agent_t local = *pick; /* clone before mutating (workers never touch shared cfg);
                           * agent_t holds only fixed-size buffers, so a shallow copy
                           * owns no shared pointers. */
   agent_apply_runtime_config(&local);
   local.write_capable = 0; /* belt-and-suspenders; not the primary safeguard */
   /* THE tool-safety guarantee: dispatch with use_tools=0, so the single executor
    * runs the plain canonical completion path — NO tool loop at all (tool
    * execution lives only in agent_execute_with_tools_for_role, reached ONLY when
    * use_tools=1). So regardless of the agent's tools_enabled flag, a draft can
    * only return text: it cannot run a tool, read/write files, or touch a repo.
    * The non-CLI filter above is secondary. (agent_dispatch_one also enforces the
    * drafter's max_parallel + records its health, like every other turn.) */
   int rc =
       agent_dispatch_one_internal(&local, &cfg->network, NULL, request, 0, out, NULL, 1, NULL);
   /* Stamp the drafter name for the caller even on the early-guard paths that
    * return before the executor sets it (idempotent when it was already set). */
   snprintf(out->agent_name, MAX_AGENT_NAME, "%s", local.name);
   return rc;
}

/* Evaluation has a canonical, tool-free owner. It deliberately does not enter
 * routing, hints, credential-pool retries, tool loops or feedback recording. */
int agent_generate_request(agent_config_t *cfg, const aimee_request_t *request, agent_result_t *out)
{
   memset(out, 0, sizeof *out);
   if (!cfg || !request || aimee_ir_request_admit(request) || request->n_tools || request->stream ||
       request->model || request->tool_choice != AIMEE_TOOL_CHOICE_NONE || request->n_messages < 1)
      return AGENT_RC_CONTEXT_REFUSED;
   agent_t *pick = cfg->default_agent[0] ? agent_find(cfg, cfg->default_agent) : NULL;
   if (pick && (!pick->enabled || agent_uses_provider_cli(pick)))
      pick = NULL;
   for (int i = 0; !pick && i < cfg->agent_count; i++)
      if (cfg->agents[i].enabled && !agent_uses_provider_cli(&cfg->agents[i]))
         pick = &cfg->agents[i];
   if (!pick)
   {
      snprintf(out->error, sizeof out->error, "no non-CLI delegate available for generation");
      return -1;
   }
   agent_t local = *pick;
   agent_apply_runtime_config(&local);
   local.write_capable = 0;
   if (request->has_max_tokens &&
       agent_request_max_tokens(&local, request->max_tokens) != request->max_tokens)
   {
      snprintf(out->error, sizeof out->error, "selected model cannot honor generation token cap");
      return AGENT_RC_CONTEXT_REFUSED;
   }
   if (!agent_request_controls_supported(&local, request))
   {
      snprintf(out->error, sizeof out->error, "selected model cannot honor generation controls");
      return AGENT_RC_CONTEXT_REFUSED;
   }
   return agent_dispatch_one_internal(&local, &cfg->network, NULL, request, 0, out, NULL, 0, NULL);
}

/* Run one fan-out task on a specifically named configured agent (resolved like
 * aux_router.c), not by role. The selected agent_t is CLONED before any runtime
 * mutation so concurrent parallel workers never write the shared cfg-owned
 * struct (closes the data race that the same-agent fan-out otherwise has). A
 * missing or disabled named agent is a failed participant — it does NOT silently
 * fall back to another agent, because that would collapse a diverse panel back
 * into duplicate participants. Defined here (next to the static execution
 * helpers it needs) but called from agent_parallel.c, so it is not static. */
int agent_run_named(agent_config_t *cfg, const char *name, const char *role,
                    const aimee_request_t *request, agent_result_t *out)
{
   memset(out, 0, sizeof(*out));

   agent_t *src = agent_find(cfg, name);
   if (!src || !src->enabled)
   {
      snprintf(out->agent_name, MAX_AGENT_NAME, "%s", name ? name : "");
      snprintf(out->error, sizeof(out->error), "named participant '%s' not found or disabled",
               name ? name : "(null)");
      return -1;
   }

   /* Clone before mutating: each worker owns its agent_t copy, so runtime-config
    * / ablation / write_capable writes never race on the shared struct. Rate-limit
    * and provider-health accounting stay on the process-wide provider_catalog_*
    * tables (keyed by agent name), so siblings still see each other's signals. */
   agent_t local = *src;
   agent_apply_runtime_config(&local);
   if (agent_apply_request_tool_loop_cap(cfg, &local, out) != 0)
      return -1;
   local.ablation = cfg->ablation;
   local.write_capable = 0; /* ensemble references answer a prompt; no write tools */

   /* Plain completion (no tools) through the single guarded executor: it enforces
    * local.max_parallel and records provider health. An AGENT_RC_AT_LIMIT return
    * (agent saturated) propagates as a non-zero rc; the parallel panel/ensemble
    * caller treats a non-response as "this lens unfilled" and retries a different
    * agent, so a saturated model is spread rather than piled on. */
   return agent_dispatch_one(&local, &cfg->network, role, request, 0, out);
}

int agent_run_named_with_tools(agent_config_t *cfg, const char *name, const char *role,
                               const aimee_request_t *request, agent_result_t *out)
{
   memset(out, 0, sizeof(*out));

   agent_t *src = agent_find(cfg, name);
   if (!src || !src->enabled)
   {
      snprintf(out->agent_name, MAX_AGENT_NAME, "%s", name ? name : "");
      snprintf(out->error, sizeof(out->error), "named participant '%s' not found or disabled",
               name ? name : "(null)");
      return -1;
   }

   agent_t local = *src; /* clone before mutating — see agent_run_named */
   agent_apply_runtime_config(&local);
   if (agent_apply_request_tool_loop_cap(cfg, &local, out) != 0)
      return -1;
   local.require_initial_tool_call = tl_require_initial_tool_call;
   local.ablation = cfg->ablation;
   /* write_capable stays 0: this exists for REVIEWERS, and a reviewer that can edit
    * the code it is judging is not a reviewer — the tree that passed the gate would
    * no longer be the tree that was judged. The role's toolset (review -> the
    * index-only `review_indexed`) is what actually decides which tools appear. */
   local.write_capable = 0;

   return agent_dispatch_one(&local, &cfg->network, role, request, 1, out);
}

static int agent_run_with_tools_internal(agent_config_t *cfg, const char *role,
                                         const aimee_request_t *request, int enforce_writes,
                                         agent_result_t *out, const agent_t *selected,
                                         aimee_response_t *response, int host_text_profile)
{
   memset(out, 0, sizeof(*out));
   if (!request || aimee_ir_request_admit(request) ||
       (host_text_profile && !host_request_supported(request, 1)))
   {
      snprintf(out->error, sizeof out->error, "unsupported canonical tool routing request");
      return AGENT_RC_CONTEXT_REFUSED;
   }
   const char *system_prompt = request->n_system ? request->system[0].text : NULL;
   char query[4096];
   const char *user_prompt = host_request_query(request, query, sizeof query);
   int max_tokens = request->has_max_tokens ? request->max_tokens : 0;

   /* Cooperative cancellation (server-owned turn lifecycle): abort before a
    * (potentially long) provider call if the turn was already cancelled
    * (session close / shutdown / graceful_cancel). Finer-grained mid-call
    * interruption of the in-process path is a follow-up; the CLI/subprocess
    * path is interrupted directly via its poll loop. */
   if (agent_request_cancelled())
   {
      snprintf(out->error, sizeof(out->error), "turn cancelled");
      return -1;
   }

   cfg->route_input_tokens = (int)((strlen(system_prompt ? system_prompt : "") +
                                    strlen(user_prompt ? user_prompt : "") + 3) /
                                   4);
   cfg->route_output_tokens = max_tokens > 0 ? max_tokens : 4096;
   agent_t pinned;
   if (selected)
   {
      pinned = *selected;
      pinned.fallback_model[0] = 0;
   }
   int route_pinned = selected || cfg->route_pinned;
   agent_t *ag = selected ? &pinned : agent_route(cfg, role);
   if (!ag)
   {
      agent_route_failure_message(role, out->error, sizeof(out->error));
      return -1;
   }
   agent_apply_runtime_config(ag);
   if (agent_apply_request_tool_loop_cap(cfg, ag, out) != 0)
      return -1;
   ag->ablation = cfg->ablation;
   /* What this run may do, resolved once here and read from here on: the write
    * gate below, the tool allowlist, the dispatch guard and the system prompt
    * all take THIS answer rather than asking about the role again.
    *
    * A run with no role is not a delegate and is not confined. Resolving an
    * empty role would return an empty set and silently strip an operator's own
    * session of tools it has always had. */
   delegate_permissions_t *perms = NULL;
   const char **denied = NULL;
   if (role && role[0])
   {
      /* Heap-allocated per delegated run instead of 70 KB _Thread_local .tbss
       * on every server thread; cleared and freed before returning. */
      perms = malloc(sizeof(*perms));
      denied = malloc(DELEGATE_PERM_TOOL_MAX * sizeof(*denied));
      if (!perms || !denied)
      {
         free(perms);
         free(denied);
         snprintf(out->error, sizeof(out->error),
                  "refusing to run: out of memory resolving permissions for role '%s'.", role);
         return -1;
      }

      char *definition = role_template_frontmatter(NULL, role);
      int perms_rc = delegate_permissions_for_role(role, definition, perms);
      free(definition);
      if (perms_rc != 0)
      {
         free(perms);
         free(denied);
         /* Holding nothing is not the same as being confined. The carriers below
            would withhold shell and knowledge writes, but the denied-tool list
            arrives EMPTY on failure, so the tool filter would go on offering
            write_file and the git-write tools: confined in two places and open in
            the third. A run whose permissions cannot be established does not run,
            which is what the delegate path does with the same failure. */
         snprintf(out->error, sizeof(out->error),
                  "refusing to run: the permissions for role '%s' could not be resolved, so it "
                  "holds none. Check the role template's `permissions:` block.",
                  role);
         return -1;
      }
      agent_tools_knowledge_write_set(
          delegate_permissions_has(perms, AIMEE_DELEGATES_PERM_KNOWLEDGE_WRITE));
      agent_tools_shell_set(delegate_permissions_has(perms, AIMEE_DELEGATES_PERM_SHELL));
      for (int i = 0; i < perms->denied_tool_count; i++)
         denied[i] = perms->denied_tools[i];
      agent_tools_denied_set(denied, perms->denied_tool_count);
      ag->write_capable =
          enforce_writes && delegate_permissions_has(perms, AIMEE_DELEGATES_PERM_REPO_WRITE) ? 1
                                                                                             : 0;
   }
   else
   {
      /* Stated, not left over. These carriers outlive a run, so a turn that
         inherits them from the delegate before it would be confined by a
         permission nobody withheld from IT. Every run sets its own posture. */
      agent_tools_knowledge_write_set(1);
      agent_tools_shell_set(1);
      agent_tools_denied_set(NULL, 0);
      ag->write_capable = enforce_writes ? 1 : 0;
   }

   char *hint = (!host_text_profile || !agent_tools_knowledge_write_allowed() ||
                 agent_uses_mistral_delegate_path(ag))
                    ? NULL
                    : kb_client_agent_hint_consume(role, user_prompt);
   aimee_request_t enhanced = {0};
   int prepared = !hint || !host_request_with_hint(request, hint, &enhanced);
   free(hint);
   if (!prepared)
   {
      agent_tools_denied_set(NULL, 0);
      free(perms);
      free(denied);
      return AGENT_RC_CONTEXT_REFUSED;
   }
   const aimee_request_t *original = request;
   int rc = agent_dispatch_one_internal(ag, &cfg->network, role,
                                        enhanced.n_messages ? &enhanced : request, 1, out, response,
                                        host_text_profile, NULL);
   aimee_request_free(&enhanced);

   if (!route_pinned && agent_rc_should_try_another(rc, out->error) && cfg->fallback_count > 0)
   {
      aimee_log(LOG_INFO, "agent",
                "delegate agent '%s' retryable/at-limit, trying fallback chain (%d entries)",
                ag->name, cfg->fallback_count);

      for (int fi = 0; fi < cfg->fallback_count && rc != 0 && !agent_rc_is_local_refusal(rc); fi++)
      {
         if (agent_request_cancelled())
            break; /* stop trying fallbacks once the turn is cancelled */
         agent_t *fb = agent_find(cfg, cfg->fallback_chain[fi]);
         if (!fb || !fb->enabled || fb == ag)
            continue;
         if (provider_catalog_get_health(fb->name) == CATALOG_HEALTH_DOWN)
         {
            aimee_log(LOG_DEBUG, "agent", "skipping DOWN agent '%s' in fallback", fb->name);
            continue;
         }
         if (agent_apply_request_tool_loop_cap(cfg, fb, out) != 0)
            break;
         fb->write_capable = enforce_writes && delegate_role_is_write(role) ? 1 : 0;

         aimee_log(LOG_INFO, "agent", "fallback: trying agent '%s'", fb->name);
         agent_result_clear_response(out);
         rc = agent_dispatch_one(fb, &cfg->network, role, original, 1 /* use_tools */, out);
         if (rc == 0)
            ag = fb; /* update ag for post-run logging (health recorded by dispatch_one) */
      }
   }

   if (!route_pinned)
      rc = agent_try_same_tier_fallback(cfg, &ag, role, original, enforce_writes, out, rc);

   /* health is recorded per-turn inside agent_dispatch_one (main + fallbacks +
    * same-tier), so no final record_success here. */
   agent_log_call(out, role);
   agent_tools_denied_set(NULL, 0);
   free(perms);
   free(denied);

   return rc;
}

/* Like agent_run but always uses tool execution, even if the agent config
 * does not have tools_enabled set. Used by the delegate command. */
int agent_run_with_tools(agent_config_t *cfg, const char *role, const aimee_request_t *request,
                         agent_result_t *out)
{
   return agent_run_with_tools_internal(cfg, role, request, 1, out, NULL, NULL, 1);
}

int agent_run_with_tools_write_enforce(agent_config_t *cfg, const char *role,
                                       const aimee_request_t *request, int enforce_writes,
                                       agent_result_t *out)
{
   return agent_run_with_tools_internal(cfg, role, request, enforce_writes, out, NULL, NULL, 1);
}

/* The parallel fan-out machinery (parallel_worker, agent_run_parallel) lives in
 * agent_parallel.c — extracted to keep this file under the 2000-line cap. It
 * calls the now-non-static agent_run_named / agent_run above. */

/* ================================================================
 * From: agent_context.c
 * ================================================================ */
#include <aimee/workspace/workspace.h>
#include "tasks.h"
#include "token_tracker.h"
#include "conversation_context.h"
#include <time.h>

/* --- Request/response (simple, non-tool path) --- */

static void track_simple_anthropic_payload_rewrite(const delegate_driver_t *driver,
                                                   const agent_t *agent,
                                                   const aimee_request_t *request)
{
   size_t length = 0;
   for (int i = 0; i < request->n_system; i++)
      if (request->system[i].text)
         length += strlen(request->system[i].text);
   for (int i = 0; i < request->n_messages; i++)
      for (int j = 0; j < request->messages[i].n_blocks; j++)
         if (request->messages[i].blocks[j].text)
            length += strlen(request->messages[i].blocks[j].text);
   driver_caps_t caps;
   delegate_get_caps(driver, agent, &caps);
   payload_rewrite_track_request(request->n_system ? request->system[0].text : NULL, NULL,
                                 (int)(length / 4) + 1, caps.context_limit);
}

/* All native output crosses the same entry adapters as the tool runtime. The
 * legacy result API receives a final text projection only after IR publication. */
static void parse_response(const char *body, const agent_t *agent,
                           const aimee_anthropic_replay_t *request, agent_result_t *out)
{
   aimee_response_t response = {0};
   int rc;
   if (is_chatgpt_provider(agent))
      rc = agent_ir_decode_responses(body, -1, NULL, &response);
   else
   {
      cJSON *root = aimee_ir_json_parse_frame(body, body ? strlen(body) : 0);
      if (!root)
      {
         out->usage_unobserved = 1;
         snprintf(out->error, sizeof out->error, "invalid JSON response");
         return;
      }
      rc = agent_ir_decode_json_response_bound(root, is_anthropic_provider(agent), -1, NULL,
                                               request, &response);
      cJSON_Delete(root);
   }
   if (rc != 0)
   {
      out->usage_unobserved = 1;
      snprintf(out->error, sizeof out->error, "%s",
               rc == AGENT_IR_INPUT_ADMISSION_FAILED ? "module tool input admission refused"
               : rc == AGENT_IR_CAPTURE_FAILED       ? "canonical response persistence failed"
                                               : "provider response could not be admitted as IR");
      if (rc == AGENT_IR_CAPTURE_FAILED || aimee_ir_session_capture_failed())
         snprintf(out->stop_reason, sizeof out->stop_reason, "capture_failed");
      return;
   }
   out->prompt_tokens = response.usage_in;
   out->completion_tokens = response.usage_out;
   out->cache_read_tokens = response.usage_cache_read;
   out->cache_write_tokens = response.usage_cache_write;
   out->usage_unobserved |= response.usage_unobserved;
   if (out->usage_unobserved)
   {
      response.usage_unobserved = 1;
      response.usage_in = response.usage_out = response.usage_cache_read =
          response.usage_cache_write = response.usage_reasoning = 0;
   }
   if (response.error_message)
   {
      snprintf(out->error, sizeof out->error, "%s", response.error_message);
      snprintf(out->stop_reason, sizeof out->stop_reason, "%s",
               aimee_stop_reason_name(response.stop_reason));
      out->canonical_response = response;
      return;
   }
   if (response.model && response.model[0])
      snprintf(out->model, sizeof out->model, "%s", response.model);
   snprintf(out->stop_reason, sizeof out->stop_reason, "%s",
            response.raw_stop_reason ? response.raw_stop_reason
                                     : aimee_stop_reason_name(response.stop_reason));
   agent_result_clear_response(out);
   out->success = !aimee_ir_response_complete_valid(&response);
   if (!out->success)
      snprintf(out->error, sizeof out->error, "model did not return a complete canonical answer");
   if (out->cache_read_tokens > 0)
      aimee_log(LOG_DEBUG, "agent_context", "prompt cache hit: %d tokens read from cache",
                out->cache_read_tokens);
   else if (out->cache_write_tokens > 0)
      aimee_log(LOG_DEBUG, "agent_context", "prompt cache miss: %d tokens written to cache",
                out->cache_write_tokens);
   out->canonical_response = response;
}

/* --- Simple (non-tool) execution --- */

static int agent_execute_plain_request(const agent_t *agent, const aimee_request_t *request,
                                       agent_result_t *out, int host_text_profile)
{
   memset(out, 0, sizeof(*out));
   /* A refused route arrives here as NULL, and the three reads below would fault
    * on it. Routing can now refuse (a routing-module outage is not silently
    * replaced by a local pick), so callers that used to be handed an agent by
    * luck reach this with nothing. Say so instead of dying. */
   if (!agent)
   {
      snprintf(out->error, sizeof(out->error), "%s",
               "no agent was selected for this run; refusing to execute without one");
      return -1;
   }
   snprintf(out->agent_name, MAX_AGENT_NAME, "%s", agent->name);
   snprintf(out->model, MAX_MODEL_LEN, "%s", agent->model);
   snprintf(out->served_model, MAX_MODEL_LEN, "%s", agent->model);

   if (!request || aimee_ir_request_admit(request))
   {
      snprintf(out->error, sizeof out->error, "invalid canonical request");
      return AGENT_RC_CONTEXT_REFUSED;
   }
   char stop_reason[128];
   if (active_delegation_stopped(stop_reason, sizeof(stop_reason)))
   {
      snprintf(out->error, sizeof(out->error), "%s before request", stop_reason);
      return -1;
   }

   /* Build URL via the provider driver so host-root and trailing-slash
    * OpenAI-compatible endpoints normalize the same way everywhere. */
   char url[MAX_ENDPOINT_LEN + 64];
   delegate_drivers_init();
   const delegate_driver_t *driver = delegate_driver_get(agent->provider);
   if (delegate_build_url(driver, agent, url, sizeof(url)) != 0)
   {
      snprintf(out->error, sizeof(out->error), "failed to build request URL");
      return -1;
   }

   /* Resolve auth */
   char auth_header[MAX_API_KEY_LEN + 32], extra_headers[512];
   if (agent_resolve_auth_headers(agent, auth_header, sizeof auth_header, extra_headers,
                                  sizeof extra_headers) != 0)
   {
      /* Prefer an explicit, actionable reason (e.g. codex REAUTH_REQUIRED) over the
       * generic message so the operator knows the remedy (D6). */
      const char *why = agent_request_auth_error();
      snprintf(out->error, sizeof(out->error), "%s", why ? why : "auth resolution failed");
      return -1;
   }
   /* Hook text is evidence in an owned IR block; the original task stays intact. */
   aimee_request_t prepared = {0};
   if (host_text_profile && agent_prepare_plain_request_hooks(request, &prepared) < 0)
   {
      snprintf(out->error, sizeof out->error, "cannot prepare canonical hook context");
      return AGENT_RC_CONTEXT_REFUSED;
   }
   const aimee_request_t *execution = prepared.n_messages ? &prepared : request;
   if (host_text_profile && is_anthropic_provider(agent))
      track_simple_anthropic_payload_rewrite(driver, agent, execution);
   cJSON *req = !host_text_profile ? agent_build_plain_request_ir(agent, execution)
                                   : agent_build_host_request_ir(agent, execution);
   char *body = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!body)
   {
      aimee_request_free(&prepared);
      snprintf(out->error, sizeof(out->error), "failed to build request");
      return -1;
   }

   aimee_anthropic_replay_t sent_replay = {0};
   if (is_anthropic_provider(agent) &&
       aimee_anthropic_replay_prepare(body, strlen(body), &sent_replay))
   {
      free(body);
      aimee_request_free(&prepared);
      snprintf(out->error, sizeof out->error, "cannot bind native replay prefix");
      aimee_ir_session_fail_capture();
      return AGENT_RC_CAPTURE_FAILED;
   }

   char cache_key[65] = "";
   if (agent_result_cache_open(result_cache_role, agent, body, auth_header, extra_headers,
                               cache_key) &&
       agent_result_cache_read(result_cache_role, cache_key, out))
   {
      free(body);
      aimee_request_free(&prepared);
      return 0;
   }

   /* Measure latency */
   struct timespec start, end;
   clock_gettime(CLOCK_MONOTONIC, &start);

   /* HTTP POST with retry */
   char *response_body = NULL;
   int ra = config_retry_max_attempts() > 0 ? config_retry_max_attempts() : HTTP_RETRY_MAX_ATTEMPTS;
   int rb = config_retry_base_ms() > 0 ? config_retry_base_ms() : HTTP_RETRY_BASE_MS;
   int rm = config_retry_max_ms() > 0 ? config_retry_max_ms() : HTTP_RETRY_MAX_MS;
   wire_fence_route_t wire_route = is_anthropic_provider(agent) ? WIRE_FENCE_ANTHROPIC_MESSAGES
                                   : strstr(url, "/responses")  ? WIRE_FENCE_OPENAI_RESPONSES
                                                                : WIRE_FENCE_OPENAI_CHAT;
   wire_fence_observation_t observation = {0};
   agent_job_progress_heartbeat("model");
   int http_status =
       wire_fence_revalidate_sources() != 0
           ? HTTP_RETRY_ADMISSION_REFUSED
           : wire_fence_post_observed(url, auth_header, body, strlen(body), &response_body,
                                      agent->timeout_ms, extra_headers, ra, rb, rm, agent->provider,
                                      agent->model, session_id(), wire_route, &observation);
   agent_job_progress_heartbeat("");
   out->usage_unobserved |=
       observation.transport_attempts > 1 ||
       (observation.transport_attempts && (http_status != 200 || !response_body));
   free(body);
   if (active_delegation_stopped(stop_reason, sizeof(stop_reason)))
   {
      out->usage_unobserved |= observation.transport_attempts != 0;
      snprintf(out->error, sizeof(out->error), "%s after request", stop_reason);
      free(response_body);
      aimee_request_free(&prepared);
      return -1;
   }

   /* Model fallback: if primary model fails with 400, retry with fallback_model */
   if (http_status == 400 && agent->fallback_model[0])
   {
      free(response_body);
      response_body = NULL;

      /* Rebuild request with fallback model */
      agent_t fb_agent;
      memcpy(&fb_agent, agent, sizeof(fb_agent));
      snprintf(fb_agent.model, MAX_MODEL_LEN, "%s", agent->fallback_model);
      fb_agent.fallback_model[0] = '\0';
      /* The fallback model is now the served model — record it for accounting. */
      snprintf(out->model, MAX_MODEL_LEN, "%s", fb_agent.model);
      snprintf(out->served_model, MAX_MODEL_LEN, "%s", fb_agent.model);

      if (host_text_profile && is_anthropic_provider(&fb_agent))
         track_simple_anthropic_payload_rewrite(driver, &fb_agent, execution);
      cJSON *fb_req = !host_text_profile ? agent_build_plain_request_ir(&fb_agent, execution)
                                         : agent_build_host_request_ir(&fb_agent, execution);
      char *fb_body = cJSON_PrintUnformatted(fb_req);
      cJSON_Delete(fb_req);
      if (fb_body)
      {
         if (is_anthropic_provider(&fb_agent) &&
             aimee_anthropic_replay_prepare(fb_body, strlen(fb_body), &sent_replay))
         {
            free(fb_body);
            aimee_request_free(&prepared);
            snprintf(out->error, sizeof out->error, "cannot bind fallback native replay prefix");
            aimee_ir_session_fail_capture();
            return AGENT_RC_CAPTURE_FAILED;
         }
         observation = (wire_fence_observation_t){0};
         agent_job_progress_heartbeat("model");
         http_status = wire_fence_revalidate_sources() != 0
                           ? HTTP_RETRY_ADMISSION_REFUSED
                           : wire_fence_post_observed(
                                 url, auth_header, fb_body, strlen(fb_body), &response_body,
                                 agent->timeout_ms, extra_headers, ra, rb, rm, fb_agent.provider,
                                 fb_agent.model, session_id(), wire_route, &observation);
         agent_job_progress_heartbeat("");
         out->usage_unobserved |=
             observation.transport_attempts > 1 ||
             (observation.transport_attempts && (http_status != 200 || !response_body));
         free(fb_body);
      }
   }
   aimee_request_free(&prepared);
   if (active_delegation_stopped(stop_reason, sizeof(stop_reason)))
   {
      out->usage_unobserved |= observation.transport_attempts != 0;
      snprintf(out->error, sizeof(out->error), "%s after request", stop_reason);
      free(response_body);
      return -1;
   }

   clock_gettime(CLOCK_MONOTONIC, &end);
   out->latency_ms =
       (int)((end.tv_sec - start.tv_sec) * 1000 + (end.tv_nsec - start.tv_nsec) / 1000000);
   aimee_log(LOG_INFO, "agent_runtime", "model call end: http=%d ms=%d provider=%s model=%s",
             http_status, out->latency_ms, agent->provider, agent->model);
   if (http_status == HTTP_RETRY_ADMISSION_REFUSED)
   {
      snprintf(out->stop_reason, sizeof(out->stop_reason), "context_refused");
      snprintf(out->error, sizeof(out->error), "%s", wire_fence_last_error());
      free(response_body);
      return AGENT_RC_CONTEXT_REFUSED;
   }
   if (http_status < 0 || !response_body)
   {
      snprintf(out->error, sizeof(out->error),
               "HTTP request failed (status %d: connection failed or local HTTP client "
               "unavailable)",
               http_status);
      free(response_body);
      return -1;
   }

   if (http_status != 200)
   {
      char snippet[256] = {0};
      if (response_body)
         snprintf(snippet, sizeof(snippet), "%.200s", response_body);
      /* Try to extract a STRUCTURED provider error ({"error":{"message":...}}).
       * If the body is not JSON, parse_response() sets the generic "invalid JSON
       * response" — which previously CLOBBERED the informative HTTP status here,
       * making every upstream 4xx/5xx (rate limits, gateway errors, HTML error
       * pages) undiagnosable in the field. Keep the HTTP status + body snippet
       * unless a real structured message was extracted. */
      out->error[0] = '\0';
      parse_response(response_body, agent, is_anthropic_provider(agent) ? &sent_replay : NULL, out);
      if (!out->error[0] || strcmp(out->error, "invalid JSON response") == 0)
         snprintf(out->error, sizeof(out->error), "HTTP %d (non-JSON body): %s", http_status,
                  snippet);
      free(response_body);
      return !strcmp(out->stop_reason, "capture_failed") ? AGENT_RC_CAPTURE_FAILED : -1;
   }

   parse_response(response_body, agent, is_anthropic_provider(agent) ? &sent_replay : NULL, out);
   /* A 200 whose body is not JSON (e.g. an SSE stream leaking through, or a
    * truncated reply) is also masked by the bare "invalid JSON response"; make it
    * say so and show a snippet, so the cause is visible. */
   if (out->error[0] && strcmp(out->error, "invalid JSON response") == 0)
      snprintf(out->error, sizeof(out->error), "provider returned 200 with a non-JSON body: %.180s",
               response_body ? response_body : "");
   free(response_body);

   if (!strcmp(out->stop_reason, "capture_failed"))
      return AGENT_RC_CAPTURE_FAILED;

   agent_reject_degenerate_plain_response(out, agent->name);
   agent_result_cache_write(result_cache_role, cache_key, out);

   if (!out->success && !out->error[0])
      snprintf(out->error, sizeof(out->error), "no content in response");

   /* Note: callers (agent_run, agent_run_with_tools) handle logging
    * with the correct role. Do not log here to avoid double-logging. */

   return out->success ? 0 : -1;
}

/* --- Task type --- */

const char *task_type_name(task_type_t type)
{
   switch (type)
   {
   case TASK_TYPE_BUG_FIX:
      return "bug_fix";
   case TASK_TYPE_REFACTOR:
      return "refactor";
   case TASK_TYPE_FEATURE:
      return "feature";
   case TASK_TYPE_REVIEW:
      return "review";
   case TASK_TYPE_TEST:
      return "test";
   default:
      return "general";
   }
}

/* Context category indices */
enum
{
   CTX_CAT_ERRORS = 0, /* Recent errors/episodes */
   CTX_CAT_ARCH,       /* Architecture/structure (memory context) */
   CTX_CAT_CODE,       /* Related code symbols */
   CTX_CAT_PROCEDURES, /* Procedures/how-to (rules) */
   CTX_CAT_RECENT,     /* Recent changes/failures */
   CTX_CAT_COUNT
};

/* Weight table: [task_type][category] */
static const int ctx_weights[TASK_TYPE_COUNT][CTX_CAT_COUNT] = {
    /* GENERAL */ {CTX_WEIGHT_MED, CTX_WEIGHT_MED, CTX_WEIGHT_MED, CTX_WEIGHT_MED, CTX_WEIGHT_MED},
    /* BUG_FIX */
    {CTX_WEIGHT_HIGH, CTX_WEIGHT_LOW, CTX_WEIGHT_HIGH, CTX_WEIGHT_MED, CTX_WEIGHT_HIGH},
    /* REFACTOR */
    {CTX_WEIGHT_LOW, CTX_WEIGHT_HIGH, CTX_WEIGHT_HIGH, CTX_WEIGHT_LOW, CTX_WEIGHT_MED},
    /* FEATURE */ {CTX_WEIGHT_LOW, CTX_WEIGHT_HIGH, CTX_WEIGHT_MED, CTX_WEIGHT_MED, CTX_WEIGHT_LOW},
    /* REVIEW */
    {CTX_WEIGHT_MED, CTX_WEIGHT_HIGH, CTX_WEIGHT_HIGH, CTX_WEIGHT_LOW, CTX_WEIGHT_HIGH},
    /* TEST */ {CTX_WEIGHT_MED, CTX_WEIGHT_LOW, CTX_WEIGHT_HIGH, CTX_WEIGHT_HIGH, CTX_WEIGHT_MED},
};

/* Compute budget allocation for a category given the task type.
 * Returns max chars for that category from the total content budget. */
static size_t ctx_category_budget(task_type_t type, int category, size_t total_budget)
{
   int weight = ctx_weights[type][category];
   int total_weight = 0;
   for (int i = 0; i < CTX_CAT_COUNT; i++)
      total_weight += ctx_weights[type][i];
   if (total_weight == 0)
      return total_budget / CTX_CAT_COUNT;
   return (total_budget * (size_t)weight) / (size_t)total_weight;
}

static const char *agent_context_cwd(char *buf, size_t buf_len)
{
   const char *thread_cwd = run_cmd_get_cwd();
   if (thread_cwd && thread_cwd[0])
      return thread_cwd;
   if (buf && buf_len > 0 && getcwd(buf, buf_len))
      return buf;
   return NULL;
}

/* --- Relevance-scored context (#3) --- */

/* The opening instruction an agent runs under.
 *
 * A review's deliverable is its verdict, not an edit, so it must not be told to
 * always answer with a tool call. That instruction is written for agents that
 * act on a workspace; given to a reviewer it forbids exactly the final message
 * the caller is waiting for, and the reviewer spends its whole turn budget
 * calling tools and is killed with "max turns exhausted without final
 * response". Tools stay available -- a reviewer may need evidence -- but
 * gathering it is optional and answering is mandatory. */
task_type_t agent_task_type_for_role(const char *role)
{
   int shape = delegate_role_task_shape(role);
   if (shape < 0 || shape >= TASK_TYPE_COUNT)
      return TASK_TYPE_GENERAL;
   return (task_type_t)shape;
}

const char *agent_exec_instructions(task_type_t task_type)
{
   if (task_type == TASK_TYPE_REVIEW)
      return "You are a review agent. Judge the supplied artifact and report your verdict.\n"
             "IMPORTANT: your final message IS the deliverable. Return it as plain text in "
             "exactly the format the task requests, and do not end your turn with a tool "
             "call.\n"
             "The tools are available for evidence only, and only when the artifact alone "
             "cannot settle a question; a complete artifact usually can. Treat current "
             "source as the file-content authority when it differs from indexed snippets.\n"
             "Your turn budget is small and shared with nothing else. Look something up only "
             "when the answer would change your verdict, and stop looking as soon as it "
             "would not. If a lookup does not settle a point -- the file is absent, the "
             "workspace is not the one the artifact came from, the search returns nothing -- "
             "that is not a reason to keep searching: record the uncertainty in your verdict "
             "and answer. A review that never returns is worth less than one that answers "
             "with a stated gap.\n";
   return "You are an execution agent. Complete the task using the provided tools.\n"
          "IMPORTANT: Always invoke tools (bash, read_file, write_file, list_files) to act. "
          "Never write shell commands or code as plain text — call the tool instead.\n"
          "Use Aimee index/search tools for discovery. Treat current source as the "
          "file-content authority when it differs from indexed snippets.\n";
}

/* Assembly owns canonical blocks from the first append. The byte counter is
 * shared across blocks so source/category budgets retain their original scope. */
typedef enum
{
   EXEC_PLATFORM_POLICY,
   EXEC_OPERATOR_POLICY,
   EXEC_MEMORY_EVIDENCE,
   EXEC_OPERATOR_EVIDENCE,
   EXEC_TOOL_EVIDENCE
} exec_context_kind_t;
typedef struct
{
   aimee_message_t message;
   exec_context_kind_t kind;
   size_t active_len;
   size_t active_cap;
   int failed;
} exec_context_t;

static aimee_block_t *exec_context_block(exec_context_t *context)
{
   aimee_context_origin_t origin = context->kind == EXEC_PLATFORM_POLICY ? AIMEE_CTX_ORIGIN_PLATFORM
                                   : context->kind == EXEC_MEMORY_EVIDENCE ? AIMEE_CTX_ORIGIN_MEMORY
                                   : context->kind == EXEC_TOOL_EVIDENCE
                                       ? AIMEE_CTX_ORIGIN_TOOL
                                       : AIMEE_CTX_ORIGIN_OPERATOR;
   aimee_context_authority_t authority =
       context->kind == EXEC_PLATFORM_POLICY || context->kind == EXEC_OPERATOR_POLICY
           ? AIMEE_CTX_AUTH_POLICY
           : AIMEE_CTX_AUTH_EVIDENCE;
   aimee_message_t *message = &context->message;
   aimee_block_t *block = message->n_blocks ? &message->blocks[message->n_blocks - 1] : NULL;
   if (block && block->context.origin == origin && block->context.authority == authority)
      return block;
   block = aimee_array_grow1((void **)&message->blocks, &message->n_blocks, sizeof *block);
   if (!block)
      return NULL;
   *block = (aimee_block_t){.type = AIMEE_BLK_TEXT};
   context->active_len = 0;
   context->active_cap = 0;
   aimee_ir_block_set_context(block, origin, authority,
                              context->kind == EXEC_PLATFORM_POLICY ? AIMEE_CTX_TRUST_VERIFIED
                                                                    : AIMEE_CTX_TRUST_UNVERIFIED,
                              AIMEE_CTX_SENS_INTERNAL, 1, NULL, NULL, 0);
   return block;
}

static void ctx_append_bytes(exec_context_t *context, size_t cap, size_t *pos, const char *text,
                             size_t len)
{
   if (context->failed || !len || *pos >= cap - 1)
      return;
   aimee_block_t *block = exec_context_block(context);
   if (!block)
   {
      context->failed = 1;
      return;
   }
   size_t prior = context->active_len;
   size_t available = cap - 1 - *pos;
   size_t added = len < available ? len : available;
   size_t needed = prior + added + 1;
   if (needed > context->active_cap)
   {
      size_t next_cap = context->active_cap ? context->active_cap : 256;
      while (next_cap < needed)
         next_cap = next_cap > SIZE_MAX / 2 ? needed : next_cap * 2;
      char *owned = realloc(block->text, next_cap);
      if (!owned)
      {
         context->failed = 1;
         return;
      }
      block->text = owned;
      context->active_cap = next_cap;
   }
   memcpy(block->text + prior, text, added);
   block->text[prior + added] = '\0';
   size_t new_len = prior + added;
   if (added < len)
   {
      text_trim_partial_utf8(block->text);
      new_len = prior + strlen(block->text + prior);
   }
   context->active_len = new_len;
   *pos += new_len - prior;
}

static void ctx_appendf(exec_context_t *context, size_t cap, size_t *pos, const char *fmt, ...)
{
   if (context->failed || *pos >= cap - 1)
      return;
   va_list args;
   va_start(args, fmt);
   size_t available = cap - *pos;
   char *text = malloc(available);
   int length = text ? vsnprintf(text, available, fmt, args) : -1;
   va_end(args);
   if (length < 0)
      context->failed = 1;
   else
   {
      if ((size_t)length >= available)
         text_trim_partial_utf8(text);
      ctx_append_bytes(context, cap, pos, text, strlen(text));
   }
   free(text);
}

static int append_native_memory_projection(const cJSON *envelope, size_t available,
                                           exec_context_t *context, size_t cap, size_t *pos,
                                           int mark_reminders, int *native_started, char *error,
                                           size_t error_len)
{
   /* The memory owner decides whether recall is usable. Preserve explicit
    * refusals instead of treating an absent recall member as empty memory.
    * No host interpretation of memory policy or individual error kinds. */
   const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(envelope, "status"));
   if (!status || strcmp(status, "ok") != 0)
   {
      const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(envelope, "kind"));
      const char *message =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(envelope, "message"));
      /* A request the owner already refused reports that first refusal (for
       * example stale_context), not the failure it causes in a later call. */
      const request_context_t *owner = request_context_get();
      if (owner && owner->context_refused && owner->context_refusal_kind[0])
      {
         kind = owner->context_refusal_kind;
         message = NULL;
      }
      if (error && error_len)
         snprintf(error, error_len, "memory context refused: %s%s%s",
                  kind ? kind : (status ? status : "unavailable"), message ? ": " : "",
                  message ? message : "");
      return -1;
   }
   const cJSON *projection = cJSON_GetObjectItemCaseSensitive(envelope, "native_context");
   const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(projection, "text"));
   const char *digest =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(projection, "digest"));
   const cJSON *version = cJSON_GetObjectItemCaseSensitive(projection, "schema_version");
   const cJSON *bytes = cJSON_GetObjectItemCaseSensitive(projection, "rendered_bytes");
   const cJSON *limit = cJSON_GetObjectItemCaseSensitive(projection, "max_context_bytes");
   const cJSON *reminders = cJSON_GetObjectItemCaseSensitive(projection, "retained_reminder_ids");
   char actual[72] = "sha256:";
   int valid = text && digest && cJSON_IsNumber(version) && version->valuedouble == 1 &&
               cJSON_IsNumber(bytes) && bytes->valuedouble == (double)strlen(text) &&
               cJSON_IsNumber(limit) && limit->valuedouble == (double)available &&
               strlen(text) <= available && cJSON_IsArray(reminders) &&
               aimee_sha256_hex(text, strlen(text), actual + 7) == 0 && !strcmp(actual, digest);
   const cJSON *id;
   cJSON_ArrayForEach(id, reminders)
   {
      int64_t parsed;
      if (!cJSON_IsString(id) || !jo_read_i64_exact(id, &parsed) || parsed <= 0)
         valid = 0;
   }
   if (!valid)
   {
      if (error && error_len)
         snprintf(error, error_len, "memory context refused: invalid_projection");
      return -1;
   }
   cJSON *accepted_projection = cJSON_Duplicate(projection, 1);
   if (!accepted_projection)
      return -1;
   cJSON_AddBoolToObject(accepted_projection, "append_sources", *native_started != 0);
   int accepted = ingress_preinject_accept_native_projection(accepted_projection);
   cJSON_Delete(accepted_projection);
   if (accepted != 0)
   {
      /* As above: an owner refusal earlier in this request (for example a
       * stale retained source) is the reason, not this later import. */
      const request_context_t *owner = request_context_get();
      if (error && error_len)
      {
         if (owner && owner->context_refused && owner->context_refusal_kind[0])
            snprintf(error, error_len, "memory context refused: %s", owner->context_refusal_kind);
         else
            snprintf(error, error_len, "memory context refused: source release unavailable");
      }
      return -1;
   }
   *native_started = 1;
   ctx_append_bytes(context, cap, pos, text, strlen(text));
   if (text[0] && request_context_get())
      (void)request_context_require_memory_receipt();
   if (mark_reminders)
   {
      cJSON_ArrayForEach(id, reminders)
      {
         const char *decimal = cJSON_GetStringValue(id);
         cJSON *trigger_args = cJSON_CreateObject();
         cJSON_AddStringToObject(trigger_args, "id", decimal);
         free(kb_v1_action_request("memory.prospective_mark_triggered", trigger_args));
      }
   }

   return 0;
}

int agent_build_exec_context_ir_checked(const agent_t *agent, const agent_network_t *network,
                                        const char *role, const char *custom_prompt,
                                        int skip_kb_context, aimee_message_t *out, char *error,
                                        size_t error_len)
{
   if (error && error_len)
      error[0] = '\0';
   task_type_t task_type = agent_task_type_for_role(role);
   if (task_type != TASK_TYPE_GENERAL)
      aimee_log(LOG_DEBUG, "agent_context", "context assembly: task_type=%s",
                task_type_name(task_type));

   /* Default execution instructions */
   static const char *default_exec_instructions =
       "# Instructions\n"
       "- Use the bash tool to run commands, including SSH to remote hosts.\n"
       "- Use find_symbol, code_search, or aimee index commands for code discovery before broad "
       "shell search.\n"
       "- Aimee index/search are authoritative for discovery; current source is authoritative for "
       "file contents when they differ.\n"
       "- File ops: read_file; edit_file (old_string/new_string); write_file (overwrite).\n"
       "- Use list_files to explore directories.\n"
       "- When you have completed the task, respond with a final summary.\n"
       "- If you encounter an error, try to diagnose and fix it.\n"
       "- Do not ask for confirmation. Execute the task directly.\n";
   size_t content_budget = agent_exec_context_budget_chars(agent);
   size_t cap = content_budget + 4096; /* extra room for headers */
   exec_context_t context = {.message = {.role = strdup("system")}};
   if (!out || !context.message.role)
   {
      if (error && error_len)
         snprintf(error, error_len, "context assembly allocation failed");
      aimee_message_free(&context.message);
      return -1;
   }
   size_t pos = 0;

   /* Compute per-category budgets from the content budget.
    * Fixed overhead (instructions, network, guardrails, etc.) sits outside these limits. */
   size_t budget_errors = ctx_category_budget(task_type, CTX_CAT_ERRORS, content_budget);
   size_t budget_arch = ctx_category_budget(task_type, CTX_CAT_ARCH, content_budget);
   size_t budget_code = ctx_category_budget(task_type, CTX_CAT_CODE, content_budget);
   size_t budget_procedures = ctx_category_budget(task_type, CTX_CAT_PROCEDURES, content_budget);
   size_t budget_recent = ctx_category_budget(task_type, CTX_CAT_RECENT, content_budget);
   const char *skip_kb_env = getenv("AIMEE_CONTEXT_NO_KB");
   const char *kb_mode = config_kb_mode();
   int skip_kb_client = (kb_mode && strcmp(kb_mode, "none") == 0) || skip_kb_context ||
                        (skip_kb_env && skip_kb_env[0] && strcmp(skip_kb_env, "0") != 0) ||
                        ((!kb_mode || !kb_mode[0]) && !kb_client_connection_configured());

   ctx_appendf(&context, cap, &pos, "%s", agent_exec_instructions(task_type));
   ctx_appendf(&context, cap, &pos, "%s", prompt_principles_text(config_current_mode()));

   /* Turn registers (fold §6): ask for the tags the record path already knows how to
    * read. Gated on the same flag that turns on the fold's skeleton annotation, because
    * both are the same feature — the grammar is either in use end to end or it is not.
    * Default-off, so no agent's behaviour changes until someone enables it to measure. */
   {
      const char *registers = prompt_turn_registers_text(config_fold_register_enabled());
      if (registers)
         ctx_appendf(&context, cap, &pos, "%s", registers);
   }

   char cwd_buf[MAX_PATH_LEN];
   const char *cwd = agent_context_cwd(cwd_buf, sizeof(cwd_buf));
   char memory_project[MAX_PATH_LEN] = "";
   char memory_workspace[MAX_PATH_LEN] = "";
   if (cwd && cwd[0])
   {
      char root[MAX_PATH_LEN] = "";
      if (workspace_active_root(cwd, root, sizeof(root)) != 0)
         snprintf(root, sizeof(root), "%s", cwd);
      context.kind = EXEC_OPERATOR_EVIDENCE;
      ctx_appendf(&context, cap, &pos, "Workspace root: %s\n", root);
      context.kind = EXEC_PLATFORM_POLICY;
      ctx_appendf(&context, cap, &pos,
                  "Use paths relative to this workspace, or absolute paths under this exact "
                  "workspace root. Do not inspect sibling checkouts or parent repository paths "
                  "unless the user explicitly asks for them.\n");
      (void)workspace_repo_identity(cwd, memory_project, sizeof(memory_project), memory_workspace,
                                    sizeof(memory_workspace));
   }
   /* Keep every ordered memory read in this context build on one request-local
    * repository identity.  An unresolved cwd deliberately yields global/shared
    * memory only rather than another project's rows. */
   kb_client_memory_scope_context_set(memory_workspace, memory_project, 0);
   ctx_appendf(&context, cap, &pos, "\n");

   context.kind = EXEC_OPERATOR_POLICY;

   /* Authored profile/role policy, not an inherited first-system projection. */
   if (custom_prompt && custom_prompt[0])
   {
      ctx_appendf(&context, cap, &pos, "%s\n\n", custom_prompt);
   }

   context.kind = EXEC_MEMORY_EVIDENCE;

   /* Replace the prior native proof set once per complete context build;
    * subsequent native blocks in this build add their retained proofs. */
   int native_started = 0;

   /* Rules (budget: procedures) — KB_STORE lives in aimee-kb. */

   char *rules = NULL;
   if (!skip_kb_client)
   {
      char *rules_envelope = kb_client_rules_generate_json();
      cJSON *rules_resp = rules_envelope ? cJSON_Parse(rules_envelope) : NULL;
      free(rules_envelope);
      cJSON *rules_content =
          rules_resp ? cJSON_GetObjectItemCaseSensitive(rules_resp, "content") : NULL;
      const char *rules_str = cJSON_IsString(rules_content) ? rules_content->valuestring : "";
      rules = strdup(rules_str);
      cJSON_Delete(rules_resp);
   }
   if (rules && rules[0] && strcmp(rules, "No rules configured.") != 0)
   {
      size_t rules_start = pos;
      ctx_appendf(&context, cap, &pos, "# Rules\n");
      /* Truncate rules content to budget */
      size_t rules_len = strlen(rules);
      size_t rules_avail =
          budget_procedures > (pos - rules_start) ? budget_procedures - (pos - rules_start) : 0;
      if (rules_len > rules_avail)
         rules_len = rules_avail;
      if (rules_len > 0)
         ctx_append_bytes(&context, cap, &pos, rules, rules_len);
      ctx_appendf(&context, cap, &pos, "\n\n");
   }
   free(rules);

   /* Relevance-scored memory context (#3):
    * If we have a task prompt, search for relevant memories only.
    * Otherwise fall back to the generic context assembly. */
   if (!skip_kb_client && custom_prompt && custom_prompt[0])
   {
      cJSON *request = cJSON_CreateObject();
      kb_client_memory_scope_context_apply(request);
      cJSON_AddStringToObject(request, "keyword", custom_prompt);
      cJSON_AddStringToObject(request, "view", "session");
      cJSON_AddStringToObject(request, "section", "relevant");
      cJSON_AddNumberToObject(request, "max", 5);
      size_t available = pos < cap ? cap - pos - 1 : 0;
      if (available > budget_arch)
         available = budget_arch;
      cJSON_AddNumberToObject(request, "budget_bytes", (double)available);
      char *raw = kb_v1_action_request("memory.search_facts_patterns_by_keyword", request);
      cJSON *reply = raw ? cJSON_ParseWithOpts(raw, NULL, 1) : NULL;
      free(raw);
      const cJSON *status = cJSON_GetObjectItemCaseSensitive(reply, "status");
      const cJSON *text = cJSON_GetObjectItemCaseSensitive(reply, "text");
      if (cJSON_IsString(status) && !strcmp(status->valuestring, "ok") && cJSON_IsString(text) &&
          strlen(text->valuestring) <= available)
         ctx_appendf(&context, cap, &pos, "%s", text->valuestring);
      else
         ctx_appendf(&context, cap, &pos, "[Memory context unavailable]\n");
      cJSON_Delete(reply);
   }
   else if (!skip_kb_client)
   {
      /* The Go owner retains whole rows within the remaining allocation. */
      size_t available = pos < cap ? cap - pos - 1 : 0;
      if (available > budget_arch)
         available = budget_arch;
      cJSON *request = cJSON_CreateObject();
      kb_client_memory_scope_context_apply(request);
      cJSON_AddNumberToObject(request, "budget_bytes", (double)available);
      char *raw = kb_v1_action_request("memory.assemble_context", request);
      cJSON *reply = raw ? cJSON_Parse(raw) : NULL;
      free(raw);
      if (append_native_memory_projection(reply, available, &context, cap, &pos, 0, &native_started,
                                          error, error_len) != 0)
      {
         cJSON_Delete(reply);
         kb_client_memory_scope_context_clear();
         aimee_message_free(&context.message);
         return -1;
      }
      cJSON_Delete(reply);
   }

   /* Scheduled maintenance + skill ticks. Non-blocking; never delay the reply. */
   {
      {
         if (!skip_kb_client && config_memory_maintenance_enabled())
         {
            char *resp = kb_v1_action_request("memory.maintenance_run", cJSON_CreateObject());
            free(resp);
         }
      }
   }
   int recall_injected = 0;
   {
      if (config_memory_recall_enabled())
      {
         /* Session-start mode = no task text yet; else the turn prompt is the hint. */
         int session_start = !(custom_prompt && custom_prompt[0]);
         int limit_tokens = session_start ? config_memory_recall_limit_tokens_session()
                                          : config_memory_recall_limit_tokens_turn();
         /* Graph-code fusion is always on for recall. */
         size_t available = pos < cap ? cap - pos - 1 : 0;
         char *recall_envelope =
             skip_kb_client ? server_user_memory_recall_native_json(custom_prompt, limit_tokens,
                                                                    session_start, available)
                            : kb_client_memory_recall_native_json(custom_prompt, limit_tokens,
                                                                  session_start, available);
         cJSON *envelope = recall_envelope ? cJSON_Parse(recall_envelope) : NULL;
         free(recall_envelope);
         if (append_native_memory_projection(envelope, available, &context, cap, &pos,
                                             !skip_kb_client, &native_started, error,
                                             error_len) != 0)
         {
            cJSON_Delete(envelope);
            kb_client_memory_scope_context_clear();
            aimee_message_free(&context.message);
            return -1;
         }
         /* Empty is still the owner's final selection; do not bypass its budget. */
         recall_injected = 1;
         cJSON_Delete(envelope);
      }
   }

   /* Legacy prospective-only injection: kept as a fallback for
    * operators who have enabled prospective but haven't flipped on
    * the broader recall block yet. Skipped when the recall bundle
    * already surfaced reminders to avoid duplicating them. */
   if (!recall_injected)
   {
      if (!skip_kb_client && config_memory_prospective_enabled())
      {
         int cap_matches = config_memory_prospective_max_matches() > 0
                               ? config_memory_prospective_max_matches()
                               : 3;
         cJSON *match_args = cJSON_CreateObject();
         cJSON_AddStringToObject(match_args, "turn_text", custom_prompt ? custom_prompt : "");
         cJSON_AddNumberToObject(match_args, "max", cap_matches);
         size_t available = pos < cap ? cap - pos - 1 : 0;
         cJSON_AddNumberToObject(match_args, "native_context_bytes", (double)available);
         char *matches_json = kb_v1_action_request("memory.prospective_match", match_args);
         cJSON *response = matches_json ? cJSON_Parse(matches_json) : NULL;
         free(matches_json);
         if (append_native_memory_projection(response, available, &context, cap, &pos, 1,
                                             &native_started, error, error_len) != 0)
         {
            cJSON_Delete(response);
            kb_client_memory_scope_context_clear();
            aimee_message_free(&context.message);
            return -1;
         }
         cJSON_Delete(response);
      }
   }

   /* Repo catalog (compact: only list names, not full paths) */
   project_info_t projects[32];
   int pcount = skip_kb_client ? 0 : kb_client_index_list(projects, 32);
   if (pcount > 0)
   {
      ctx_appendf(&context, cap, &pos, "# Repos: ");
      for (int i = 0; i < pcount && pos < cap - 64; i++)
      {
         ctx_appendf(&context, cap, &pos, "%s%s", i > 0 ? ", " : "", projects[i].name);
      }
      ctx_appendf(&context, cap, &pos, "\n\n");
   }

   /* Relevant code symbols: query the index for terms matching the task prompt */
   if (!skip_kb_client && custom_prompt && custom_prompt[0])
   {
      /* Extract words >3 chars from the prompt as search terms */
      char prompt_copy[512];
      snprintf(prompt_copy, sizeof(prompt_copy), "%s", custom_prompt);

      term_hit_t hits[16];
      int total_hits = 0;
      char *saveptr = NULL;
      char *word = strtok_r(prompt_copy, " \t\n,.;:!?()[]{}\"'", &saveptr);

      while (word && total_hits < 16)
      {
         if (strlen(word) > 3)
         {
            int found = kb_client_index_find(word, hits + total_hits, 16 - total_hits);
            total_hits += found;
         }
         word = strtok_r(NULL, " \t\n,.;:!?()[]{}\"'", &saveptr);
      }

      if (total_hits > 0)
      {
         size_t code_start = pos;
         ctx_appendf(&context, cap, &pos, "# Relevant Code\n");
         for (int i = 0; i < total_hits && pos < cap - 256 && (pos - code_start) < budget_code; i++)
         {
            ctx_appendf(&context, cap, &pos, "- %s:%d (%s) [%s]\n", hits[i].file_path, hits[i].line,
                        hits[i].kind, hits[i].project);
         }
         ctx_appendf(&context, cap, &pos, "\n");
      }
   }

   /* Project style guide: inject for current project if available */
   if (pcount > 0)
   {
      /* Determine current project from CWD */
      char cwd_buf[MAX_PATH_LEN];
      const char *cwd = agent_context_cwd(cwd_buf, sizeof(cwd_buf));
      if (cwd && cwd[0])
      {
         for (int i = 0; i < pcount; i++)
         {
            if (strncmp(cwd, projects[i].root, strlen(projects[i].root)) == 0)
            {
               char *sg = style_read(projects[i].name);
               if (sg)
               {
                  /* Skip frontmatter */
                  const char *content = sg;
                  if (strncmp(content, "---", 3) == 0)
                  {
                     const char *end = strstr(content + 3, "---");
                     if (end)
                     {
                        content = end + 3;
                        while (*content == '\n' || *content == '\r')
                           content++;
                     }
                  }
                  size_t sg_len = strlen(content);
                  if (sg_len > 0 && pos + sg_len + 4 < cap)
                  {
                     ctx_append_bytes(&context, cap, &pos, content, sg_len);
                     if (content[sg_len - 1] != '\n')
                        ctx_appendf(&context, cap, &pos, "\n");
                     ctx_appendf(&context, cap, &pos, "\n");
                  }
                  free(sg);
               }
               break;
            }
         }
      }
   }

   context.kind = EXEC_OPERATOR_EVIDENCE;

   /* Network access */
   if (network && network->ssh_entry[0])
   {
      ctx_appendf(&context, cap, &pos, "# Network Access\n");
      ctx_appendf(&context, cap, &pos, "Default entry: %s\n", network->ssh_entry);
      if (network->ssh_key[0])
         ctx_appendf(&context, cap, &pos, "SSH key: %s\n", network->ssh_key);
      ctx_appendf(&context, cap, &pos, "\n");

      if (network->host_count > 0)
      {
         ctx_appendf(&context, cap, &pos, "Hosts:\n");
         for (int i = 0; i < network->host_count && pos < cap - 256; i++)
         {
            const agent_net_host_t *h = &network->hosts[i];

            /* Resolve per-host SSH entry (tunnel or fallback) */
            char host_entry[512] = {0};
            int via_tunnel = 0;
            if (network->tunnel_mgr)
               via_tunnel = agent_tunnel_resolve_entry(network->tunnel_mgr, network, h, host_entry,
                                                       sizeof(host_entry));

            if (via_tunnel && host_entry[0])
            {
               /* Tunnel-routed host: show SSH command with key */
               char ssh_cmd[768];
               if (network->ssh_key[0])
               {
                  int prefix = snprintf(ssh_cmd, sizeof(ssh_cmd), "%s -i ", host_entry);
                  size_t used = prefix < 0 ? 0 : (size_t)prefix;
                  if (used >= sizeof(ssh_cmd))
                     used = sizeof(ssh_cmd) - 1;
                  size_t key_n = strnlen(network->ssh_key, sizeof(ssh_cmd) - used - 1);
                  memcpy(ssh_cmd + used, network->ssh_key, key_n);
                  ssh_cmd[used + key_n] = '\0';
               }
               else
                  snprintf(ssh_cmd, sizeof(ssh_cmd), "%s", host_entry);
               ctx_appendf(&context, cap, &pos, "  %-16s %s %s@  %s\n", h->name, ssh_cmd,
                           h->user[0] ? h->user : "root", h->desc);
            }
            else if (h->port > 0)
               ctx_appendf(&context, cap, &pos, "  %-16s %s:%d  %-8s %s\n", h->name, h->ip, h->port,
                           h->user, h->desc);
            else
               ctx_appendf(&context, cap, &pos, "  %-16s %-20s %-8s %s\n", h->name, h->ip, h->user,
                           h->desc);
         }
         ctx_appendf(&context, cap, &pos, "\n");
      }

      if (network->network_count > 0)
      {
         ctx_appendf(&context, cap, &pos, "Networks:\n");
         for (int i = 0; i < network->network_count && pos < cap - 128; i++)
         {
            const agent_net_def_t *nd = &network->networks[i];
            ctx_appendf(&context, cap, &pos, "  %-16s %-20s %s\n", nd->name, nd->cidr, nd->desc);
         }
         ctx_appendf(&context, cap, &pos, "\n");
      }
   }

   context.kind = EXEC_MEMORY_EVIDENCE;

   /* Working memory context */
   {
      char *wm_ctx = db1_wm_assemble_context(session_id());
      if (wm_ctx && wm_ctx[0])
      {
         ctx_appendf(&context, cap, &pos, "# Working Memory\n%s\n\n", wm_ctx);
      }
      free(wm_ctx);
   }

   /* Virtual context: compacted tool-chain stubs from the current session */
   {
      char *vc = conv_ctx_assemble(session_id(), custom_prompt, 0);
      if (vc && pos < cap - 256)
      {
         size_t vc_len = strlen(vc);
         size_t avail = cap - 1 - pos;
         if (avail > 1)
            ctx_append_bytes(&context, cap, &pos, vc, vc_len < avail - 1 ? vc_len : avail - 1);
         ctx_appendf(&context, cap, &pos, "\n");
      }
      free(vc);
   }

   /* Previous attempts (from delegation attempt log) */
   {
      wm_entry_t attempts[WM_MAX_RESULTS];
      int acount = db1_wm_list(session_id(), "attempt", attempts, WM_MAX_RESULTS);
      if (acount > 0)
      {
         ctx_appendf(&context, cap, &pos, "# Previous Attempts\n");
         for (int i = 0; i < acount && pos < cap - 256; i++)
         {
            cJSON *v = cJSON_Parse(attempts[i].value);
            if (!v)
               continue;

            cJSON *jtc = cJSON_GetObjectItemCaseSensitive(v, "task_context");
            cJSON *jap = cJSON_GetObjectItemCaseSensitive(v, "approach");
            cJSON *joc = cJSON_GetObjectItemCaseSensitive(v, "outcome");
            cJSON *jls = cJSON_GetObjectItemCaseSensitive(v, "lesson");

            const char *tc = cJSON_IsString(jtc) ? jtc->valuestring : "";
            const char *ap = cJSON_IsString(jap) ? jap->valuestring : "";
            const char *oc = cJSON_IsString(joc) ? joc->valuestring : "";
            const char *ls = cJSON_IsString(jls) ? jls->valuestring : "";

            /* Include if prompt matches the attempt context */
            if (custom_prompt && custom_prompt[0] && tc[0])
            {
               if (!strstr(custom_prompt, tc) && !strstr(tc, custom_prompt))
               {
                  cJSON_Delete(v);
                  continue;
               }
            }

            ctx_appendf(&context, cap, &pos, "- Tried: %s\n  Result: %s\n", ap, oc);
            if (ls[0])
               ctx_appendf(&context, cap, &pos, "  Lesson: %s\n", ls);

            cJSON_Delete(v);
         }
         ctx_appendf(&context, cap, &pos, "\n");
      }
   }

   /* Active tasks */
   if (!skip_kb_client)
   {
      aimee_task_t active_tasks[8];
      int tcount = kb_client_task_list(TASK_IN_PROGRESS, NULL, 8, active_tasks, 8);
      if (tcount > 0)
      {
         ctx_appendf(&context, cap, &pos, "# Active Tasks\n");
         for (int i = 0; i < tcount && pos < cap - 256; i++)
         {
            ctx_appendf(&context, cap, &pos, "- [%s] %s\n", active_tasks[i].state,
                        active_tasks[i].title);
         }
         ctx_appendf(&context, cap, &pos, "\n");
      }
   }

   /* Recent failures (budget: recent + errors) — DB1 agent_log. */
   {
      size_t fail_budget = budget_recent + budget_errors;
      db1_agent_log_failure_t fails[3];
      int n = db1_agent_log_failures_since_seconds(3, 300, fails);
      int has_failures = 0;
      size_t fail_start = pos;
      for (int i = 0; i < n && pos < cap - 256 && (pos - fail_start) < fail_budget; i++)
      {
         if (!has_failures)
         {
            ctx_appendf(&context, cap, &pos, "# Recent Failures\n");
            has_failures = 1;
         }
         ctx_appendf(&context, cap, &pos, "- [%s] %.120s\n", fails[i].role[0] ? fails[i].role : "?",
                     fails[i].error[0] ? fails[i].error : "unknown");
      }
      if (has_failures)
         ctx_appendf(&context, cap, &pos, "\n");
   }

   /* Recent execution history: skip. Execution traces from other delegates
    * pollute the context with irrelevant tool calls from unrelated projects.
    * Each delegate starts fresh — it has the task prompt and relevant context
    * from memory/index, which is sufficient. */

   context.kind = EXEC_PLATFORM_POLICY;

   /* Guardrail warnings */
   {
      const char *mode = config_guardrail_mode();
      if (strcmp(mode, MODE_DENY) == 0)
      {
         ctx_appendf(&context, cap, &pos,
                     "# Guardrails\n"
                     "Mode: strict. Writes to sensitive files and high blast-radius "
                     "operations will be blocked.\n\n");
      }
      else if (strcmp(mode, MODE_APPROVE) == 0)
      {
         ctx_appendf(&context, cap, &pos,
                     "# Guardrails\n"
                     "Mode: approve. Writes to sensitive files will trigger warnings.\n\n");
      }
   }

   context.kind = EXEC_OPERATOR_POLICY;

   /* Project contract */
   char *contract = agent_load_project_contract(NULL);
   if (contract)
   {
      ctx_appendf(&context, cap, &pos, "%s\n", contract);
      free(contract);
   }

   context.kind = EXEC_TOOL_EVIDENCE;

   /* Environment capabilities */
   {
      db1_env_capability_t caps[20];
      int n = db1_env_capability_list(caps, 20);
      if (n > 0)
      {
         ctx_appendf(&context, cap, &pos, "# Environment\n");
         for (int i = 0; i < n && pos < cap - 128; i++)
            ctx_appendf(&context, cap, &pos, "  %-20s %s\n", caps[i].key, caps[i].value);
         ctx_appendf(&context, cap, &pos, "\n");
      }
   }

   context.kind = agent->exec_system_prompt[0] ? EXEC_OPERATOR_POLICY : EXEC_PLATFORM_POLICY;

   /* Instructions */
   ctx_appendf(&context, cap, &pos, "%s",
               agent->exec_system_prompt[0] ? agent->exec_system_prompt
                                            : default_exec_instructions);

   kb_client_memory_scope_context_clear();
   cJSON *validated = context.failed ? NULL : aimee_ir_message_json(&context.message);
   if (!validated)
   {
      if (error && error_len)
         snprintf(error, error_len, "canonical execution context admission failed");
      aimee_message_free(&context.message);
      return -1;
   }
   cJSON_Delete(validated);
   aimee_message_free(out);
   *out = context.message;
   return 0;
}

/* --- Logging ---
 * agent_log_call / agent_record_token_audit / agent_set_ingress_source moved to
 * agent_logging.c (this file is at the line-count limit). */

int agent_get_stats(const char *name, agent_stats_t *out, int max)
{
   db1_agent_log_agent_stats_t rows[64];
   if (max > 64)
      max = 64;
   int n = db1_agent_log_agent_stats((name && name[0]) ? name : NULL, rows, max);
   if (n <= 0)
      return (n < 0) ? 0 : 0;
   for (int i = 0; i < n; i++)
   {
      agent_stats_t *s = &out[i];
      memset(s, 0, sizeof(*s));
      snprintf(s->name, MAX_AGENT_NAME, "%.*s", MAX_AGENT_NAME - 1, rows[i].agent_name);
      s->total_calls = rows[i].total_calls;
      s->total_prompt_tokens = rows[i].total_prompt_tokens;
      s->total_completion_tokens = rows[i].total_completion_tokens;
      s->avg_latency_ms = rows[i].avg_latency_ms;
      s->success_rate = rows[i].success_rate;
      s->total_cache_write_tokens = (int)rows[i].total_cache_write_tokens;
      s->total_cache_read_tokens = (int)rows[i].total_cache_read_tokens;
      s->total_estimated_cost_usd = rows[i].total_estimated_cost_usd;
   }
   return n;
}

/* Explicit selected agent and owned canonical input: role policy, admission,
 * capture and catalog-bound dispatch remain the same owners as other runs. */
int agent_run_request_with_tools(agent_config_t *config, const agent_t *selected,
                                 const aimee_request_t *request, aimee_response_t *response,
                                 agent_result_t *out)
{
   if (!config || !selected || !selected->enabled || !request || !response || !out)
      return -1;
   return agent_run_with_tools_internal(config, "execute", request, 1, out, selected, response, 0);
}

/* Only the attested native bridge chooses this scope. Native execution still
 * uses the normal selected-agent admission, capture, policy and tool owners. */
int agent_native_request_turn_limit(void)
{
   return tl_native_turn_limit;
}
int agent_native_request_tools_disabled(void)
{
   return tl_force_no_tools;
}
int agent_run_native_request_for_role(agent_config_t *config, const agent_t *selected,
                                      const char *role, int tools, const aimee_request_t *request,
                                      aimee_response_t *response, agent_result_t *out)
{
   if (!config || !selected || !selected->enabled || !role || !role[0] ||
       (tools != 0 && tools != 1) || !request || !response || !out ||
       strcmp(selected->backend, "provider-cli") ||
       (strcmp(selected->cli_kind, "claude") && strcmp(selected->cli_kind, "codex") &&
        strcmp(selected->cli_kind, "gemini") && strcmp(selected->cli_kind, "acp") &&
        !(strcmp(selected->cli_kind, "vibe") == 0 &&
          strcmp(selected->auth_type, "vibe-oauth") == 0)) ||
       aimee_ir_request_admit(request))
      return -1;
   int previous = tl_force_no_tools, previous_limit = tl_native_turn_limit;
   tl_force_no_tools = !tools;
   tl_native_turn_limit = selected->max_turns > 0 ? selected->max_turns : 0;
   int rc = agent_run_with_tools_internal(config, role, request, 1, out, selected, response, 0);
   tl_force_no_tools = previous;
   tl_native_turn_limit = previous_limit;
   return rc;
}
