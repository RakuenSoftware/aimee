/* anthropic_http.c: Anthropic Messages API ingress (POST /v1/messages).
 *
 * Registered into the server_http dispatch via server_http_set_messages_*
 * handlers at startup (anthropic_http_register). Lets Claude Code — which speaks
 * only the Anthropic Messages API and picks its endpoint from ANTHROPIC_BASE_URL
 * — drive the registered agent named by the standard `model` field. `aimee` or
 * an omitted model selects the configured primary.
 *
 * This is a STATELESS wire-format proxy: it does NOT run aimee's agent loop,
 * memory, persona, or toolset (those would corrupt the context Claude Code
 * builds). It resolves the primary agent, translates the request to the
 * provider's OpenAI-compatible wire format (see anthropic_ingress.c), makes a
 * RAW provider call (build_url + resolve_auth + agent_http_post[_stream], the
 * same primitives the agent runtime uses, minus the loop), and translates the
 * reply back into Anthropic shape. The client owns system/messages/tools and
 * executes tools itself. */
#include "aimee.h" /* size macros for agent_types.h */
#include "shadow_mirror.h"
#include "agent_config.h"
#include "aimee_errors.h"
#include "agent_exec.h"
#include "agent_protocol.h"
#include "agent_request_build.h"
#include "server_model_execution.h"
#include "agent_types.h"
#include "anthropic_ingress.h"
#include "cJSON.h"
#include <aimee/delegates/delegate_driver.h>
#include "wire_fence.h"
#include "http_retry.h"
#include "gateway_mutate_wire.h"
#include "server_http_identity.h"
#include <aimee/gateway/gateway_policy.h>
#include "gw_stage_governance.h"
#include "gw_stage_completion.h"
#include "agent_response_projection.h"
#include <aimee/ir/session_event.h>
#include <aimee/tools/agent_tools.h>
#include "router_advise.h" /* Canonical request routing. */
#include <aimee/ir/aimee_ir_metrics.h>
#include "aimee_ir_serve.h" /* Slice 5: IR live request-build */
#include <aimee/translation/aimee_frontend.h>
#include <aimee/translation/aimee_backend.h> /* Slice 3: openai_backend_parse (IR response path) */
#include <aimee/translation/aimee_ir_stream.h> /* Slice 5-wire: IR-delta incremental relay */
#include "ingress_preinject.h"
#include "json_fluent.h"
#include "log.h"
#include "provider_cli_adapter.h"
#include "server_http.h"
#include "gemini_headless.h"
#include "session_compact.h"
#include "sse_parser.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Standalone unit tests may link anthropic_http.o without gemini_headless.o,
 * agent_bridge.o, or session_compact.o. */
extern int gemini_headless_run(const provider_cli_cfg_t *cfg, agent_result_t *out)
    __attribute__((weak));
extern int gemini_headless_run_stream(const provider_cli_cfg_t *cfg,
                                      const gemini_headless_stream_cb_t *stream,
                                      agent_result_t *out) __attribute__((weak));
extern int agent_declared_context_window(const agent_t *agent) __attribute__((weak));
extern int session_compact_pressure(int prompt_tokens, int completion_tokens, int context_window,
                                    const session_compact_config_t *cfg) __attribute__((weak));
extern int session_compact(cJSON *messages, const session_compact_config_t *cfg,
                           session_compact_result_t *out) __attribute__((weak));
extern void server_chatlog_synth_record_turn(const char *session_id, const char *project,
                                             const char *user_text, const char *assistant_text)
    __attribute__((weak));

/* Apply the same standard `model` selector as OpenAI ingress. A concrete value
 * names one registered agent exactly; only `aimee`/empty uses the default. */
static int resolve_requested_agent(agent_t *out, const char *model)
{
   return agent_registry_resolve_ingress_model(model, out);
}

/* Mint a "msg_<epoch>" id for the response/stream. */
static void mint_msg_id(char *buf, size_t n)
{
   snprintf(buf, n, "msg_%ld", (long)time(NULL));
}

/* Passthrough vs. translate is a property of the serving model, not a setting:
 * when the primary speaks the Anthropic Messages API natively (the anthropic
 * driver), the /v1/messages ingress is a transparent passthrough — inbound model
 * honored, pre-injection skipped, client anthropic-version/anthropic-beta
 * forwarded, count_tokens proxied upstream, upstream error status/body +
 * Retry-After relayed unchanged. When the primary speaks OpenAI, the request is
 * translated (and the model swapped to the configured one). Derived below from
 * driver_is_anthropic(); there is no config flag. */

/* Retry-After (seconds) the parity passthrough relays on its own response when it
 * forwarded an upstream 429/529 that carried one. Thread-local, reset on every
 * request by anthropic_http_capture_request_headers (so it never leaks across
 * requests or onto a non-ingress route on a reused worker thread); read by
 * send_response in server_http_response.inc via anthropic_http_response_retry_after. */
static __thread int g_response_retry_after = 0;
static __thread int g_native_beta_query;
static __thread char g_native_user_agent[256], g_native_x_app[64];

/* Only the authenticated native callback can retain the SDK beta surface.
 * The destination stays the host-selected endpoint; never copy an SDK URL. */
static int native_beta_url(char *url, size_t capacity, int anthropic)
{
   if (!g_native_beta_query || !anthropic)
      return 0;
   size_t used = strlen(url);
   const char suffix[] = "?beta=true";
   if (strchr(url, '?') || strchr(url, '#') || used + sizeof suffix > capacity)
      return -1;
   memcpy(url + used, suffix, sizeof suffix);
   return 0;
}

/* Append a header line to `buf`, inserting a '\n' separator (mirrors
 * agent_config.c's append_header_line; the upstream HTTP layer splits on '\n'). */
static void hdr_line(char *buf, size_t n, const char *line)
{
   size_t used;
   if (!buf || n == 0 || !line || !line[0])
      return;
   used = strlen(buf);
   if (used > 0 && buf[used - 1] != '\n' && used + 1 < n)
   {
      buf[used++] = '\n';
      buf[used] = '\0';
   }
   if (used < n - 1)
      snprintf(buf + used, n - used, "%s", line);
}

/* Build the upstream header block for the anthropic parity passthrough: forward
 * the client's anthropic-version (else the GA default) and its full anthropic-beta
 * set verbatim, so beta-gated behaviors (fine-grained tool streaming, 1h cache
 * TTL, interleaved thinking, fast mode, …) reach Anthropic exactly as Claude Code
 * requested them. */
static int build_anthropic_parity_headers(char *buf, size_t n, const agent_t *agent)
{
   char line[640];
   const char *cver = anthropic_ingress_request_version();
   const char *cbeta = anthropic_ingress_request_beta();

   buf[0] = '\0';
   snprintf(line, sizeof(line), "anthropic-version: %s", (cver && cver[0]) ? cver : "2023-06-01");
   hdr_line(buf, n, line);
   if (cbeta && cbeta[0])
   {
      snprintf(line, sizeof(line), "anthropic-beta: %s", cbeta);
      hdr_line(buf, n, line);
   }
   if (agent_claude_oauth_headers(agent, buf, n))
      return -1;
   if (g_native_user_agent[0])
   {
      int written = snprintf(line, sizeof line, "User-Agent: %s", g_native_user_agent);
      if (written < 0 || (size_t)written + strlen(buf) + 2 > n)
         return -1;
      hdr_line(buf, n, line);
   }
   if (g_native_x_app[0])
   {
      int written = snprintf(line, sizeof line, "x-app: %s", g_native_x_app);
      if (written < 0 || (size_t)written + strlen(buf) + 2 > n)
         return -1;
      hdr_line(buf, n, line);
   }
   return 0;
}

/* Serialize `obj` into resp (bounded by cap). Returns 200 on success, 500 if it
 * does not fit. Consumes neither — caller still owns obj. */
static int write_json(cJSON *obj, char *resp, int cap)
{
   char *out = cJSON_PrintUnformatted(obj);
   int rc = 500;
   if (out && (int)strlen(out) < cap)
   {
      memcpy(resp, out, strlen(out) + 1);
      rc = 200;
   }
   else
   {
      snprintf(resp, cap,
               "{\"type\":\"error\",\"error\":{\"type\":\"api_error\","
               "\"message\":\"response did not fit the buffer\"}}");
   }
   free(out);
   return rc;
}

/* Write an Anthropic-shaped error object into resp and return the wire `status`.
 * aimee_code is an aimee-specific error code (>=1000, see aimee_errors.h) when the
 * fault is aimee's own — it rides in the body's error.code and is logged — or 0
 * for a plain HTTP-semantic error (client 4xx, genuine upstream 5xx). The wire
 * status stays a standard 3-digit code regardless; the 4-digit aimee code never
 * touches the status line. */
static int write_error(char *resp, int cap, int status, const char *type, const char *message,
                       int aimee_code)
{
   cJSON *o = cJSON_CreateObject();
   cJSON *e;
   cJSON_AddStringToObject(o, "type", "error");
   e = cJSON_AddObjectToObject(o, "error");
   cJSON_AddStringToObject(e, "type", type);
   cJSON_AddStringToObject(e, "message", message);
   if (aimee_code > 0)
   {
      cJSON_AddNumberToObject(e, "code", aimee_code);
      LOG_WARN("ingress", "aimee_err=%d (%s) status=%d: %s", aimee_code, aimee_err_slug(aimee_code),
               status, message ? message : "");
   }
   char *out = cJSON_PrintUnformatted(o);
   if (out)
   {
      snprintf(resp, cap, "%s", out);
      free(out);
   }
   cJSON_Delete(o);
   return status;
}

static int driver_is_anthropic(const delegate_driver_t *driver)
{
   return driver && driver->name && strcmp(driver->name, "anthropic") == 0;
}

/* Provider wire for the response-side IR shadow: compare_response re-parses the
 * provider reply through this backend, so it must match the wire the legacy path
 * parsed. driver_is_anthropic() is NULL-safe, so a NULL/absent driver yields
 * OpenAI-chat -- exactly the no-driver legacy branch, which parses with
 * agent_ir_parse_json_response with the openai wire (0). */
static aimee_wire_t shadow_provider_wire(const delegate_driver_t *driver)
{
   return driver_is_anthropic(driver) ? AIMEE_WIRE_ANTHROPIC : AIMEE_WIRE_OPENAI_CHAT;
}

static int messages_response_projection(const aimee_response_t *response)
{
   aimee_message_t message = {
       .role = "assistant", .blocks = response->content, .n_blocks = response->n_content};
   aimee_request_t view = {.messages = &message, .n_messages = 1};
   aimee_wire_projection_report_t projection;
   aimee_backend_projection_report(&view, AIMEE_WIRE_ANTHROPIC, &projection);
   if (aimee_ir_session_emit_projection(response->model, projection.omitted_reasoning_blocks,
                                        projection.omitted_opaque_state_blocks, "response"))
      return -1;
   if (projection.omitted_reasoning_blocks)
      LOG_INFO(
          "translation.projection",
          "wire=anthropic omitted_reasoning=%d omitted_opaque_state=%d canonical_response=retained",
          projection.omitted_reasoning_blocks, projection.omitted_opaque_state_blocks);
   return response->error_message ? -1 : 0;
}

/* Native response decoding owns the full typed result until policy and the
 * explicit client render boundary finish. Invalid frames never use a fallback. */
static int messages_decode_response(const char *frame, const delegate_driver_t *driver,
                                    int responses_wire, const aimee_anthropic_replay_t *replay,
                                    aimee_response_t *out)
{
   char error[160] = "";
   aimee_wire_t wire = responses_wire ? AIMEE_WIRE_RESPONSES : shadow_provider_wire(driver);
   if (aimee_backend_parse_wire(frame, frame ? strlen(frame) : 0, wire, out, error, sizeof error))
      return -1;
   if (wire == AIMEE_WIRE_ANTHROPIC && (!replay || aimee_anthropic_bind_response(replay, out)))
   {
      aimee_ir_session_fail_capture();
      return -1;
   }
   if (aimee_ir_session_emit_buffered_response(out, NULL))
      return -1;
   return messages_response_projection(out);
}

static const char *messages_stop_reason(const aimee_response_t *response)
{
   if (response->stop_reason == AIMEE_STOP_CONTENT_FILTER)
      return "refusal";
   return response->stop_reason == AIMEE_STOP_UNKNOWN && response->raw_stop_reason
              ? response->raw_stop_reason
              : aimee_stop_reason_name(response->stop_reason);
}

static cJSON *messages_render_response(const aimee_response_t *response, const char *id,
                                       const char *model, int subtract_cached)
{
   aimee_response_t view = *response;
   view.id = (char *)id;
   view.model = (char *)model;
   if (subtract_cached && view.usage_cache_read > 0 && view.usage_in >= view.usage_cache_read)
      view.usage_in -= view.usage_cache_read;
   return anthropic_frontend_render(&view);
}

static int messages_emit_json(server_http_sse_event_emit emit, void *context, const char *event,
                              cJSON *payload)
{
   char *json = payload ? cJSON_PrintUnformatted(payload) : NULL;
   cJSON_Delete(payload);
   if (!json)
      return -1;
   if (emit)
      emit(context, event, json);
   free(json);
   return 0;
}

/* Buffered native output is replayed from typed blocks, without a fixed tool
 * array, truncated IDs, or flattening signed thinking into answer text. */
static int messages_emit_response_ex(const aimee_response_t *response, const char *id,
                                     const char *model, server_http_sse_event_emit emit,
                                     void *context, int subtract_cached)
{
   if (response->usage_unobserved)
      return -1; /* Anthropic requires numeric usage; absence is not measured zero. */
   if (response->refusal &&
       (response->stop_reason != AIMEE_STOP_CONTENT_FILTER || response->error_message ||
        !aimee_refusal_details_valid(response->refusal)))
      return -1;
   anthropic_stream_state_t state = {0};
   int64_t emit_in = response->usage_in;
   if (subtract_cached && response->usage_cache_read > 0 && emit_in >= response->usage_cache_read)
      emit_in -= response->usage_cache_read;
   aimee_delta_t delta = {.type = AIMEE_DELTA_TURN_START,
                          .usage_in = emit_in,
                          .usage_cache_read = response->usage_cache_read,
                          .usage_cache_write = response->usage_cache_write};
   if (anthropic_delta_emit(&delta, &state, id, model, emit, context) <= 0)
      return -1;
   int block_index = 0;
   for (int i = 0; i < response->n_content; i++)
   {
      const aimee_block_t *block = &response->content[i];
      if (!anthropic_ir_block_replayable(block))
         continue;
      delta = (aimee_delta_t){.type = AIMEE_DELTA_BLOCK_START,
                              .block_id = block_index,
                              .kind = block->type,
                              .tool_id = block->tool_id,
                              .tool_name = block->tool_name,
                              .redacted_content = block->thinking_redacted};
      if (block->type == AIMEE_BLK_IMAGE || block->type == AIMEE_BLK_DOCUMENT)
      {
         cJSON *start = cJSON_CreateObject();
         cJSON *native = anthropic_ir_render_block(block);
         if (!start || !native || !cJSON_AddStringToObject(start, "type", "content_block_start") ||
             !cJSON_AddNumberToObject(start, "index", block_index) ||
             !cJSON_AddItemToObject(start, "content_block", native))
         {
            cJSON_Delete(start);
            cJSON_Delete(native);
            return -1;
         }
         if (messages_emit_json(emit, context, "content_block_start", start))
            return -1;
      }
      else
      {
         if (anthropic_delta_emit(&delta, &state, id, model, emit, context) <= 0)
            return -1;
         delta.type = AIMEE_DELTA_BLOCK_DELTA;
         char *arguments = NULL;
         if (block->type == AIMEE_BLK_TOOL_USE)
         {
            arguments = cJSON_PrintUnformatted(block->tool_input);
            if (!arguments)
               return -1;
            delta.tool_args_delta = arguments;
         }
         else
            delta.text_delta = block->text;
         int failed = !block->thinking_redacted &&
                      anthropic_delta_emit(&delta, &state, id, model, emit, context) <= 0;
         free(arguments);
         if (failed)
            return -1;
         if (block->type == AIMEE_BLK_THINKING && block->thinking_signature)
         {
            delta.text_delta = NULL;
            delta.signature_delta = block->thinking_signature;
            if (anthropic_delta_emit(&delta, &state, id, model, emit, context) <= 0)
               return -1;
         }
      }
      delta.type = AIMEE_DELTA_BLOCK_STOP;
      if (anthropic_delta_emit(&delta, &state, id, model, emit, context) <= 0)
         return -1;
      block_index++;
   }
   cJSON *last = cJSON_CreateObject(), *stop = last ? cJSON_AddObjectToObject(last, "delta") : NULL;
   cJSON *usage = last ? cJSON_AddObjectToObject(last, "usage") : NULL;
   if (!last || !stop || !usage || !cJSON_AddStringToObject(last, "type", "message_delta") ||
       !cJSON_AddStringToObject(stop, "stop_reason", messages_stop_reason(response)) ||
       !cJSON_AddNullToObject(stop, "stop_sequence") ||
       !cJSON_AddNumberToObject(usage, "output_tokens", (double)response->usage_out))
   {
      cJSON_Delete(last);
      return -1;
   }
   if (response->refusal)
   {
      cJSON *details = aimee_refusal_details_json(response->refusal);
      if (!cJSON_IsObject(details) || !cJSON_AddStringToObject(details, "type", "refusal") ||
          !cJSON_AddItemToObject(stop, "stop_details", details))
      {
         cJSON_Delete(details);
         cJSON_Delete(last);
         return -1;
      }
   }
   if (messages_emit_json(emit, context, "message_delta", last))
      return -1;
   last = cJSON_CreateObject();
   if (!last || !cJSON_AddStringToObject(last, "type", "message_stop"))
   {
      cJSON_Delete(last);
      return -1;
   }
   return messages_emit_json(emit, context, "message_stop", last);
}

static int messages_emit_response(const aimee_response_t *response, const char *id,
                                  const char *model, server_http_sse_event_emit emit, void *context)
{
   return messages_emit_response_ex(response, id, model, emit, context, 0);
}

/* Request policy consumes admitted canonical fields. Native JSON is retained
 * only as an immutable replay sidecar for the explicit output boundary. */
static int messages_resolve_model(aimee_request_t *request, const agent_t *agent, int parity)
{
   int selected_alias =
       request->model && (!strcmp(request->model, "aimee") || !strcmp(request->model, agent->name));
   if (!parity || !request->model || !request->model[0] || selected_alias ||
       config_gateway_pin_model())
   {
      char *model = strdup(agent->model);
      if (!model)
         return -1;
      free(request->model);
      request->model = model;
   }
   return 0;
}

static int messages_estimate_tokens(const aimee_request_t *request);

#define MESSAGES_TOKCAL_SLOTS 32
typedef struct
{
   char agent_name[64];
   char model[128];
   double ratio; /* observed prompt_tokens / raw_estimate_tokens */
   int samples;
} messages_tokcal_slot_t;

static pthread_mutex_t g_tokcal_mu = PTHREAD_MUTEX_INITIALIZER;
static messages_tokcal_slot_t g_tokcal[MESSAGES_TOKCAL_SLOTS];
static int g_tokcal_next = 0;

static double messages_tokcal_ratio(const agent_t *agent, int *has_samples)
{
   /* Default 4/3 factor (~3 chars/token) before any real upstream observation. */
   double ratio = 4.0 / 3.0;
   if (has_samples)
      *has_samples = 0;
   if (!agent || !agent->name[0])
      return ratio;
   pthread_mutex_lock(&g_tokcal_mu);
   for (int i = 0; i < MESSAGES_TOKCAL_SLOTS; i++)
   {
      if (g_tokcal[i].samples > 0 && strcmp(g_tokcal[i].agent_name, agent->name) == 0 &&
          strcmp(g_tokcal[i].model, agent->model) == 0)
      {
         ratio = g_tokcal[i].ratio;
         if (has_samples)
            *has_samples = 1;
         break;
      }
   }
   pthread_mutex_unlock(&g_tokcal_mu);
   return ratio;
}

static void messages_tokcal_observe(const agent_t *agent, int raw_est, int actual_tokens,
                                    int is_overflow)
{
   if (!agent || !agent->name[0] || raw_est < 256 || actual_tokens < 256)
      return;
   double obs = (double)actual_tokens / (double)raw_est;
   if (obs < 0.5)
      obs = 0.5;
   if (obs > 4.0)
      obs = 4.0;
   pthread_mutex_lock(&g_tokcal_mu);
   int slot = -1;
   for (int i = 0; i < MESSAGES_TOKCAL_SLOTS; i++)
   {
      if (g_tokcal[i].samples > 0 && strcmp(g_tokcal[i].agent_name, agent->name) == 0 &&
          strcmp(g_tokcal[i].model, agent->model) == 0)
      {
         slot = i;
         break;
      }
   }
   if (slot < 0)
   {
      for (int i = 0; i < MESSAGES_TOKCAL_SLOTS; i++)
      {
         if (g_tokcal[i].samples == 0)
         {
            slot = i;
            break;
         }
      }
   }
   if (slot < 0)
   {
      slot = g_tokcal_next % MESSAGES_TOKCAL_SLOTS;
      g_tokcal_next++;
      g_tokcal[slot].samples = 0;
   }
   if (g_tokcal[slot].samples == 0)
   {
      snprintf(g_tokcal[slot].agent_name, sizeof(g_tokcal[slot].agent_name), "%s", agent->name);
      snprintf(g_tokcal[slot].model, sizeof(g_tokcal[slot].model), "%s", agent->model);
      g_tokcal[slot].ratio = obs;
      g_tokcal[slot].samples = 1;
   }
   else
   {
      double next = g_tokcal[slot].ratio * 0.7 + obs * 0.3;
      if (is_overflow && obs > next)
         next = obs;
      g_tokcal[slot].ratio = next;
      g_tokcal[slot].samples++;
   }
   pthread_mutex_unlock(&g_tokcal_mu);
}

static int messages_parse_overflow_prompt_tokens(const char *body)
{
   if (!body || !body[0])
      return 0;
   cJSON *doc = cJSON_Parse(body);
   if (!doc)
      return 0;
   const cJSON *err = cJSON_GetObjectItemCaseSensitive(doc, "error");
   const cJSON *npt =
       cJSON_IsObject(err) ? cJSON_GetObjectItemCaseSensitive(err, "n_prompt_tokens") : NULL;
   int val = (cJSON_IsNumber(npt) && npt->valuedouble > 0) ? (int)npt->valuedouble : 0;
   cJSON_Delete(doc);
   return val;
}

static int messages_calibrated_estimate(const aimee_request_t *request, const agent_t *agent,
                                        int *out_raw)
{
   int raw = messages_estimate_tokens(request);
   if (out_raw)
      *out_raw = raw;
   if (raw <= 0)
      return raw;
   double ratio = messages_tokcal_ratio(agent, NULL);
   double scaled = (double)raw * ratio + 0.5;
   return scaled > (double)INT_MAX ? INT_MAX : (int)scaled;
}

static int messages_raw_context_window(const agent_t *agent)
{
   if (!agent)
      return 0;
   int ctx_window = agent->middleware.context_window;
   int (*const declared_ctx_fn)(const agent_t *) = agent_declared_context_window;
   if (ctx_window <= 0 && declared_ctx_fn)
      ctx_window = declared_ctx_fn(agent);
   return ctx_window;
}

static int messages_effective_context_window(const aimee_request_t *request, const agent_t *agent)
{
   int ctx_window = messages_raw_context_window(agent);
   if (ctx_window <= 0)
      return 0;
   int reserved_out = (request && request->has_max_tokens && request->max_tokens > 0)
                          ? request->max_tokens
                          : agent->max_tokens;
   if (reserved_out > 0 && reserved_out < ctx_window / 2)
      ctx_window -= reserved_out;
   return ctx_window;
}

static int messages_is_context_length_error(int status, const char *body)
{
   if (!body || !body[0])
      return 0;
   if (status != 400 && status != 413 && status != 500 && status != 502)
      return 0;
   return strstr(body, "context_length_exceeded") != NULL ||
          strstr(body, "maximum context length") != NULL ||
          strstr(body, "exceeds the available context size") != NULL ||
          strstr(body, "no room in the context") != NULL;
}

/* Reserve output-generation headroom from the model's total context window
 * when reporting or checking the maximum prompt input budget on non-Anthropic
 * backends (where input + output share one n_ctx window). Without this reserve,
 * Claude Code trims a compaction prompt to barely below n_ctx (e.g. 261977 /
 * 262144), leaving only a few hundred tokens for reasoning + summary output,
 * hitting finish=length and aborting automatic compaction. */
static int messages_effective_input_max(const agent_t *agent, int max_ctx)
{
   if (max_ctx <= 0)
      return 0;
   int reserve = (agent && agent->max_tokens > 0) ? agent->max_tokens : 8192;
   if (max_ctx >= 65536 && reserve < 16384)
      reserve = 16384;
   int max_reserve = max_ctx / 4;
   if (reserve > max_reserve)
      reserve = max_reserve;
   return max_ctx - reserve;
}

static void messages_format_prompt_too_long(char *out, size_t cap, const aimee_request_t *request,
                                            const agent_t *agent, const char *upstream_body)
{
   int n_tokens = messages_parse_overflow_prompt_tokens(upstream_body);
   int max_ctx = 0;
   if (upstream_body && upstream_body[0])
   {
      cJSON *doc = cJSON_Parse(upstream_body);
      if (doc)
      {
         const cJSON *err = cJSON_GetObjectItemCaseSensitive(doc, "error");
         const cJSON *nctx =
             cJSON_IsObject(err) ? cJSON_GetObjectItemCaseSensitive(err, "n_ctx") : NULL;
         if (cJSON_IsNumber(nctx) && nctx->valuedouble > 0)
            max_ctx = (int)nctx->valuedouble;
         cJSON_Delete(doc);
      }
   }
   if (max_ctx <= 0 && agent)
   {
      max_ctx = agent->middleware.context_window;
      int (*const declared_ctx_fn)(const agent_t *) = agent_declared_context_window;
      if (max_ctx <= 0 && declared_ctx_fn)
         max_ctx = declared_ctx_fn(agent);
   }
   if (n_tokens <= 0 && request)
      n_tokens = messages_calibrated_estimate(request, agent, NULL);
   int input_max = messages_effective_input_max(agent, max_ctx);
   int reported_max = (input_max > 0 && n_tokens > input_max) ? input_max : max_ctx;
   if (n_tokens > 0 && reported_max > 0)
      snprintf(out, cap, "prompt is too long: %d tokens > %d maximum", n_tokens, reported_max);
   else
      snprintf(out, cap, "prompt is too long");
}

static void messages_emit_prompt_too_long_sse(server_http_sse_event_emit emit, void *ctx,
                                              const aimee_request_t *request, const agent_t *agent,
                                              const char *upstream_body)
{
   char msg[160];
   messages_format_prompt_too_long(msg, sizeof(msg), request, agent, upstream_body);
   cJSON *err_obj = cJSON_CreateObject();
   cJSON *inner = err_obj ? cJSON_AddObjectToObject(err_obj, "error") : NULL;
   if (err_obj && inner)
   {
      cJSON_AddStringToObject(err_obj, "type", "error");
      cJSON_AddStringToObject(inner, "type", "invalid_request_error");
      cJSON_AddStringToObject(inner, "message", msg);
      (void)messages_emit_json(emit, ctx, "error", err_obj);
   }
   else
      cJSON_Delete(err_obj);
}

static int messages_thinking_is_enabled(const aimee_request_t *request)
{
   if (!request || !request->thinking || !cJSON_IsObject(request->thinking))
      return 0;
   const char *t =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request->thinking, "type"));
   return t && strcmp(t, "disabled") != 0;
}

static int messages_is_short_utility_request(const aimee_request_t *request)
{
   if (!request || messages_thinking_is_enabled(request) || request->n_tools != 0 ||
       !request->has_max_tokens || request->max_tokens <= 0 || request->max_tokens > 512)
      return 0;
   for (int i = 0; i < request->n_messages; i++)
      for (int j = 0; j < request->messages[i].n_blocks; j++)
         if (request->messages[i].blocks[j].type == AIMEE_BLK_TOOL_USE ||
             request->messages[i].blocks[j].type == AIMEE_BLK_TOOL_RESULT)
            return 0;
   return 1;
}

static int messages_prepare_request(const char *frame, const agent_t *agent, int parity,
                                    aimee_request_t *request, char *error, size_t capacity)
{
   if (aimee_frontend_parse_wire(frame, frame ? strlen(frame) : 0, AIMEE_WIRE_ANTHROPIC, request,
                                 error, capacity) ||
       aimee_ir_request_admit(request))
      return -1;
   shadow_mirror_capture_request(request);
   if (messages_resolve_model(request, agent, parity))
      return -1;
   if (!parity)
   {
      request->max_tokens = agent_request_max_tokens(agent, request->max_tokens);
      request->has_max_tokens = request->max_tokens > 0;
      if (!request->has_temperature)
      {
         request->temperature = 1.0;
         request->has_temperature = 1;
      }
      /* Short non-thinking requests (e.g. Claude Code's auto-mode classifier)
       * otherwise let reasoning-by-default OpenAI backends spend all max_tokens
       * on reasoning_content and return an empty content string. */
      if (request->reasoning_effort == AIMEE_EFFORT_UNSET &&
          !messages_thinking_is_enabled(request) && request->has_max_tokens &&
          request->max_tokens > 0 && request->max_tokens <= 512)
         request->reasoning_effort = AIMEE_EFFORT_NONE;
   }
   gateway_policy_apply_ir(request);
   router_advise_ir(request);
   /* Short non-thinking, no-tool requests (such as Claude Code's auto-mode
    * classifier) must not have persona, memory, or host tool/completion policy
    * injected into their prompt. */
   if (!messages_is_short_utility_request(request))
   {
      if (agent_request_append_host_policy(request,
                                           gw_ir_request_tool_system_prompt(request, NULL)) ||
          agent_request_append_host_policy(request,
                                           gw_ir_request_completion_system_prompt(request, NULL)))
         return -1;
      aimee_ir_apply_gateway_request_stages_for_agent(request, agent_uses_native_memory(agent));
   }
   return aimee_ir_request_admit(request);
}

static int messages_mutate_request(aimee_request_t *request, int parity, cJSON **container,
                                   gw_mutate_ctx_t *mutation)
{
   if (!gw_mutate_upstream_ok(parity))
      return 0;
   cJSON *history = aimee_ir_request_history_json(request);
   *container = cJSON_CreateObject();
   if (!history || !*container || !cJSON_AddItemToObject(*container, "messages", history))
   {
      cJSON_Delete(history);
      return -1;
   }
   gw_buffered_mutate(*container, "messages", request->model, "",
                      server_http_identity_session_hdr(), server_http_identity_bearer(),
                      server_http_identity_principal(), mutation);
   return mutation->mutated ? aimee_ir_request_history_replace(
                                  request, cJSON_GetObjectItemCaseSensitive(*container, "messages"))
                            : 0;
}

/* Approximation consumes canonical messages; it never converts history through
 * another model protocol. Actual provider usage/count responses take priority. */
static int messages_estimate_tokens(const aimee_request_t *request)
{
   if (!request)
      return 0;
   cJSON *messages = cJSON_CreateArray();
   if (!messages)
      return -1;
   if (request->n_system)
   {
      aimee_message_t system = {
          .role = "system", .blocks = request->system, .n_blocks = request->n_system};
      cJSON *message = aimee_ir_message_json(&system);
      if (!message || !cJSON_AddItemToArray(messages, message))
      {
         cJSON_Delete(message);
         cJSON_Delete(messages);
         return -1;
      }
   }
   for (int i = 0; i < request->n_messages; i++)
   {
      cJSON *message = aimee_ir_message_json(&request->messages[i]);
      if (!message || !cJSON_AddItemToArray(messages, message))
      {
         cJSON_Delete(message);
         cJSON_Delete(messages);
         return -1;
      }
   }
   int tokens = session_compact_estimate_tokens(messages);
   cJSON_Delete(messages);
   /* Include serialized tool schemas so requests with large tool catalogs
    * (e.g. Claude Code) trigger compaction before overflowing upstream. */
   size_t tool_chars = 0;
   for (int i = 0; i < request->n_tools; i++)
   {
      if (request->tools[i].name)
         tool_chars += strlen(request->tools[i].name);
      if (request->tools[i].description)
         tool_chars += strlen(request->tools[i].description);
      if (request->tools[i].schema)
      {
         char *s = cJSON_PrintUnformatted(request->tools[i].schema);
         if (s)
         {
            tool_chars += strlen(s);
            free(s);
         }
      }
   }
   if (tool_chars > 0)
      tokens += (int)((tool_chars + 3u) / 4u);
   return tokens;
}

/* Anthropic-specific connection and HTTP error projection stay at this edge;
 * the prepared model step itself has one canonical execution owner. */
static int messages_model_connection(const agent_t *agent, aimee_wire_t wire, char *url,
                                     size_t url_size, char *headers, size_t headers_size)
{
   int parity = wire == AIMEE_WIRE_ANTHROPIC;
   return native_beta_url(url, url_size, parity) ||
          (parity && build_anthropic_parity_headers(headers, headers_size, agent));
}
typedef struct
{
   int status;
   char *body;
} messages_http_error_t;
static void messages_native_error(int status, const char *body, void *context)
{
   messages_http_error_t *error = context;
   error->status = status;
   error->body = body ? strdup(body) : NULL;
}

/* Preserve the client's `safeguards` object verbatim on Anthropic parity
 * requests so Claude Code auto-mode classifier traffic passes through intact. */
static char *anthropic_inject_safeguards_json(char *prov_body, const cJSON *req)
{
   if (!prov_body || !req)
      return prov_body;
   const cJSON *sg = cJSON_GetObjectItemCaseSensitive(req, "safeguards");
   if (!sg)
      return prov_body;
   cJSON *root = cJSON_Parse(prov_body);
   if (!root || !cJSON_IsObject(root))
   {
      cJSON_Delete(root);
      free(prov_body);
      return NULL;
   }
   if (cJSON_GetObjectItemCaseSensitive(root, "safeguards"))
   {
      cJSON_Delete(root);
      return prov_body;
   }
   cJSON *dup = cJSON_Duplicate(sg, 1);
   if (!dup)
   {
      cJSON_Delete(root);
      free(prov_body);
      return NULL;
   }
   cJSON_DeleteItemFromObjectCaseSensitive(root, "safeguards");
   if (!cJSON_AddItemToObject(root, "safeguards", dup))
   {
      cJSON_Delete(dup);
      cJSON_Delete(root);
      free(prov_body);
      return NULL;
   }
   char *patched = cJSON_PrintUnformatted(root);
   cJSON_Delete(root);
   free(prov_body);
   return patched;
}

static char *messages_patch_anthropic_request(char *body, aimee_wire_t wire, void *ctx)
{
   return wire == AIMEE_WIRE_ANTHROPIC ? anthropic_inject_safeguards_json(body, (const cJSON *)ctx)
                                       : body;
}

static void anthropic_safeguard_replace(cJSON **dst, const cJSON *src)
{
   if (!dst || !src)
      return;
   cJSON *dup = cJSON_Duplicate(src, 1);
   if (!dup)
      return;
   cJSON_Delete(*dst);
   *dst = dup;
}

static void anthropic_extract_safeguard_results(const char *json, cJSON **out_sg)
{
   if (!json || !out_sg)
      return;
   cJSON *root = cJSON_Parse(json);
   if (!root || !cJSON_IsObject(root))
   {
      cJSON_Delete(root);
      return;
   }
   const cJSON *sg = cJSON_GetObjectItemCaseSensitive(root, "safeguard_results");
   if (sg)
      anthropic_safeguard_replace(out_sg, sg);
   cJSON_Delete(root);
}

static void messages_capture_anthropic_reply(const char *reply, aimee_wire_t wire, void *ctx)
{
   if (wire == AIMEE_WIRE_ANTHROPIC)
      anthropic_extract_safeguard_results(reply, (cJSON **)ctx);
}

typedef struct
{
   server_http_sse_event_emit emit;
   void *emit_ctx;
   cJSON *msg_start_top;
   cJSON *msg_start_message;
   cJSON *msg_delta_top;
   cJSON *msg_delta_inner;
   cJSON *msg_stop_top;
} anthropic_safeguard_emit_t;

static void anthropic_safeguard_emit_free(anthropic_safeguard_emit_t *sg)
{
   if (!sg)
      return;
   cJSON_Delete(sg->msg_start_top);
   cJSON_Delete(sg->msg_start_message);
   cJSON_Delete(sg->msg_delta_top);
   cJSON_Delete(sg->msg_delta_inner);
   cJSON_Delete(sg->msg_stop_top);
   sg->msg_start_top = NULL;
   sg->msg_start_message = NULL;
   sg->msg_delta_top = NULL;
   sg->msg_delta_inner = NULL;
   sg->msg_stop_top = NULL;
}

static int anthropic_attach_json_copy(cJSON *obj, const char *key, const cJSON *val)
{
   if (!obj || !cJSON_IsObject(obj) || !val)
      return 0;
   cJSON *dup = cJSON_Duplicate(val, 1);
   if (!dup)
      return -1;
   cJSON_DeleteItemFromObjectCaseSensitive(obj, key);
   if (!cJSON_AddItemToObject(obj, key, dup))
   {
      cJSON_Delete(dup);
      return -1;
   }
   return 0;
}

static void anthropic_safeguard_emit_cb(void *ctx, const char *event, const char *data)
{
   anthropic_safeguard_emit_t *sg = ctx;
   if (!sg || !sg->emit)
      return;
   int need = 0;
   if (event && !strcmp(event, "message_start") && (sg->msg_start_top || sg->msg_start_message))
      need = 1;
   else if (event && !strcmp(event, "message_delta") && (sg->msg_delta_top || sg->msg_delta_inner))
      need = 1;
   else if (event && !strcmp(event, "message_stop") && sg->msg_stop_top)
      need = 1;
   if (!need || !data)
   {
      sg->emit(sg->emit_ctx, event, data);
      return;
   }
   cJSON *root = cJSON_Parse(data);
   if (!root || !cJSON_IsObject(root))
   {
      cJSON_Delete(root);
      sg->emit(sg->emit_ctx, event, data);
      return;
   }
   int err = 0;
   if (!strcmp(event, "message_start"))
   {
      err |= anthropic_attach_json_copy(root, "safeguard_results", sg->msg_start_top);
      err |= anthropic_attach_json_copy(cJSON_GetObjectItemCaseSensitive(root, "message"),
                                        "safeguard_results", sg->msg_start_message);
   }
   else if (!strcmp(event, "message_delta"))
   {
      err |= anthropic_attach_json_copy(root, "safeguard_results", sg->msg_delta_top);
      err |= anthropic_attach_json_copy(cJSON_GetObjectItemCaseSensitive(root, "delta"),
                                        "safeguard_results", sg->msg_delta_inner);
   }
   else if (!strcmp(event, "message_stop"))
      err |= anthropic_attach_json_copy(root, "safeguard_results", sg->msg_stop_top);
   char *patched = err ? NULL : cJSON_PrintUnformatted(root);
   cJSON_Delete(root);
   if (!patched)
   {
      sg->emit(sg->emit_ctx, event, data);
      return;
   }
   sg->emit(sg->emit_ctx, event, patched);
   free(patched);
}

/* Rendering never reimports a second native projection. */
typedef struct
{
   const aimee_request_t *request;
   const agent_t *agent;
   char msg[160];
} messages_preflight_ctx_t;

/* Runs AFTER wire_fence_select() inside server_model_execute_prepared() so
 * deployment request-byte ceilings (413 request_budget_exceeded) always take
 * precedence over calibrated prompt-length headroom checks. */
static int messages_buffered_preflight(void *ctx)
{
   messages_preflight_ctx_t *p = (messages_preflight_ctx_t *)ctx;
   if (!p || !p->request || !p->agent)
      return 0;
   int has_cal = 0;
   int cal_est = messages_calibrated_estimate(p->request, p->agent, &has_cal);
   int max_ctx = messages_raw_context_window(p->agent);
   int input_max = messages_effective_input_max(p->agent, max_ctx);
   if (has_cal && input_max > 0 && cal_est > input_max)
   {
      snprintf(p->msg, sizeof(p->msg), "prompt is too long: %d tokens > %d maximum", cal_est,
               input_max);
      return 1;
   }
   return 0;
}

static int messages_buffered(const char *body, char *resp, int cap)
{
   cJSON *req = cJSON_Parse((body && body[0]) ? body : "{}");
   agent_t agbuf;
   agent_t *ag;
   cJSON *out = NULL;
   cJSON *safeguard_results = NULL;
   aimee_request_t policy = {0};
   char policy_error[128];
   messages_http_error_t upstream = {0};
   char msg_id[48];
   const delegate_driver_t *driver;
   aimee_response_t parsed = {0};
   int status, rc;
   const char *model;

   if (!req)
      return write_error(resp, cap, 400, "invalid_request_error", "invalid JSON body", 0);
   model = jo_cstr(req, "model");

   /* Reject the two shapes that otherwise HANG. The Anthropic Messages API requires
    * max_tokens and a non-empty messages array; without them this request reached
    * the provider path and never came back — an empty body, `{}`, `{"model":"x"}`
    * and `{"messages":[]}` all sat forever instead of answering. A caller that omits
    * a required field must get a 400, not an open socket.
    *
    * Validated here, before anything else is allocated, so the cleanup is just the
    * parsed body — the same shape as the no-primary-agent branch below. This bounds
    * the malformed-input case only; it does NOT put a deadline on the provider call
    * itself, which is a separate concern. */
   {
      const cJSON *jmax = cJSON_GetObjectItemCaseSensitive(req, "max_tokens");
      if (!cJSON_IsNumber(jmax) || jmax->valuedouble < 1)
      {
         cJSON_Delete(req);
         return write_error(resp, cap, 400, "invalid_request_error",
                            "max_tokens is required and must be a positive integer", 0);
      }
      const cJSON *jmsgs = cJSON_GetObjectItemCaseSensitive(req, "messages");
      if (!cJSON_IsArray(jmsgs) || cJSON_GetArraySize(jmsgs) == 0)
      {
         cJSON_Delete(req);
         return write_error(resp, cap, 400, "invalid_request_error",
                            "messages must be a non-empty array", 0);
      }
   }

   ag = resolve_requested_agent(&agbuf, model) == 0 ? &agbuf : NULL;
   if (!ag)
   {
      /* `model` points into req. Classify it before deleting the JSON tree;
       * optimized builds otherwise read freed storage and can misreport an
       * explicit unknown model as a missing default agent (503 vs 404). */
      int explicit_model = model && model[0] && strcmp(model, "aimee") != 0;
      cJSON_Delete(req);
      if (explicit_model)
         return write_error(resp, cap, 404, "not_found_error",
                            "the requested model is not available", 0);
      return write_error(resp, cap, 503, "api_error", "no primary agent configured",
                         AIMEE_ERR_NO_PRIMARY);
   }

   delegate_drivers_init();
   driver = delegate_driver_get(ag->provider);
   /* Exact-parity passthrough only applies to the Anthropic-native path. */
   int parity = driver_is_anthropic(driver);
   /* Reject malformed caller capability metadata at ingress, before the shared
    * executor classifies endpoint/credential availability. Streaming uses the
    * same existing header validator and the same client-error category. */
   char parity_headers[2048] = "";
   if (parity && build_anthropic_parity_headers(parity_headers, sizeof parity_headers, ag))
   {
      status = write_error(resp, cap, 400, "invalid_request_error",
                           "invalid OAuth capability headers", 0);
      goto cleanup;
   }
   if (messages_prepare_request(body, ag, parity, &policy, policy_error, sizeof policy_error))
   {
      status = write_error(resp, cap, 400, "invalid_request_error",
                           "cannot admit canonical provider request", 0);
      goto cleanup;
   }
   messages_preflight_ctx_t preflight = {.request = &policy, .agent = ag, .msg = ""};
   int use_preflight = !parity && ag && strcmp(ag->provider, "anthropic") != 0;
   server_model_execution_options_t options = {
       .admitted = shadow_mirror_dispatch_admitted,
       .retry_attempts = 1,
       .capture_error_observations = 1,
       .responses_stream = 1,
       .connection = messages_model_connection,
       .native_error = messages_native_error,
       .error_context = &upstream,
       .response_projection = messages_response_projection,
       .request_body_patch = parity ? messages_patch_anthropic_request : NULL,
       .request_body_patch_context = req,
       .raw_reply = parity ? messages_capture_anthropic_reply : NULL,
       .raw_reply_context = &safeguard_results,
       .before_send = use_preflight ? messages_buffered_preflight : NULL,
       .before_send_context = use_preflight ? &preflight : NULL};
   int raw_est = messages_estimate_tokens(&policy);
   rc = server_model_execute_prepared(ag, &policy, &parsed, policy_error, sizeof policy_error,
                                      &options);
   if (rc && messages_is_context_length_error(upstream.status, upstream.body))
   {
      int overflow_toks = messages_parse_overflow_prompt_tokens(upstream.body);
      if (overflow_toks > 0)
         messages_tokcal_observe(ag, raw_est, overflow_toks, 1);
      char ptl_msg[160];
      messages_format_prompt_too_long(ptl_msg, sizeof(ptl_msg), &policy, ag, upstream.body);
      status = write_error(resp, cap, 400, "invalid_request_error", ptl_msg, 0);
      goto cleanup;
   }
   if (!rc && parsed.usage_in > 0 && !parsed.usage_unobserved)
      messages_tokcal_observe(ag, raw_est, (int)parsed.usage_in, 0);
   if (rc)
   {
      if (rc == SERVER_MODEL_CONNECTION_UNAVAILABLE)
      {
         const char *why = agent_request_auth_error();
         char message[256];
         snprintf(message, sizeof message,
                  "could not resolve endpoint or credentials for primary agent '%s'%s%s", ag->name,
                  why && why[0] ? ": " : "", why && why[0] ? why : "");
         status = write_error(resp, cap, 503, "api_error", message, AIMEE_ERR_ROUTE_UNRESOLVED);
      }
      else if (rc == SERVER_MODEL_RENDER_REFUSED)
         status = write_error(resp, cap, 500, "api_error",
                              "could not assemble canonical provider request", 0);
      else if (rc == SERVER_MODEL_HISTORY_REFUSED)
         status =
             write_error(resp, cap, 500, "api_error", "invalid canonical economizer history", 0);
      else if (rc == HTTP_RETRY_ADMISSION_REFUSED)
      {
         const char *error = wire_fence_last_error();
         status = write_error(resp, cap, wire_fence_error_http_status(error),
                              wire_fence_error_type(error), error, AIMEE_ERR_REQUEST_PIPELINE);
      }
      else if (rc == SERVER_MODEL_PREFLIGHT_REFUSED)
      {
         status = write_error(resp, cap, 400, "invalid_request_error",
                              preflight.msg[0] ? preflight.msg : "prompt is too long", 0);
      }
      else if (parity && upstream.body && (int)strlen(upstream.body) < cap)
      {
         memcpy(resp, upstream.body, strlen(upstream.body) + 1);
         status = upstream.status;
         g_response_retry_after = agent_http_last_retry_after();
      }
      else
         status = write_error(resp, cap, 502, "api_error",
                              upstream.status
                                  ? (upstream.body ? upstream.body : "primary provider call failed")
                                  : "invalid canonical provider response",
                              0);
      goto cleanup;
   }
   if (agent_ingress_accounting_enabled())
      agent_ingress_record_cost(ag->name, ag->model, model, messages_stop_reason(&parsed),
                                (int)parsed.usage_in, (int)parsed.usage_out,
                                (int)parsed.usage_cache_write, (int)parsed.usage_cache_read,
                                "anthropic-ingress", parsed.usage_unobserved ? "unobserved" : NULL);

   mint_msg_id(msg_id, sizeof(msg_id));
   if (server_chatlog_synth_record_turn)
   {
      const char *sid = server_http_identity_session_hdr();
      const cJSON *msgs = req ? cJSON_GetObjectItemCaseSensitive(req, "messages") : NULL;
      const char *last_user = NULL;
      if (sid && sid[0] && cJSON_IsArray(msgs))
      {
         const cJSON *m = NULL;
         cJSON_ArrayForEach(m, msgs)
         {
            const char *role = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "role"));
            if (!role || strcmp(role, "user") != 0)
               continue;
            const cJSON *c = cJSON_GetObjectItemCaseSensitive(m, "content");
            if (cJSON_IsString(c) && c->valuestring && c->valuestring[0])
               last_user = c->valuestring;
            else if (cJSON_IsArray(c))
            {
               const cJSON *b = NULL;
               cJSON_ArrayForEach(b, c)
               {
                  const char *bt =
                      cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "type"));
                  const char *txt =
                      cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(b, "text"));
                  if (bt && strcmp(bt, "text") == 0 && txt && txt[0])
                     last_user = txt;
               }
            }
         }
      }
      if (last_user && last_user[0])
      {
         char *asst = aimee_ir_response_text_alloc(&parsed);
         if (asst && asst[0])
            server_chatlog_synth_record_turn(sid, NULL, last_user, asst);
         free(asst);
      }
   }
   out = messages_render_response(&parsed, msg_id, model, !parity);
   if (out && safeguard_results)
   {
      cJSON_DeleteItemFromObjectCaseSensitive(out, "safeguard_results");
      if (cJSON_AddItemToObject(out, "safeguard_results", safeguard_results))
         safeguard_results = NULL;
   }
   rc = write_json(out, resp, cap);
   status = rc;

cleanup:
   aimee_response_free(&parsed);
   cJSON_Delete(safeguard_results);
   cJSON_Delete(out);
   free(upstream.body);
   aimee_request_free(&policy);
   cJSON_Delete(req);
   return status;
}

/* --- Streaming: POST /v1/messages (stream:true) ------------------------- */

/* Per-call streaming context: an SSE line parser over the provider's raw bytes,
 * feeding each `data:` payload into the Anthropic stream translator. */
typedef struct
{
   sse_parser_t parser;
   openai_stream_state_t ir_ost;
   anthropic_stream_state_t frontend;
   aimee_ir_response_builder_t assembled;
   server_http_sse_event_emit emit;
   void *emit_ctx;
   const char *msg_id;
   const char *model;
   int ir_failed;
} prov_stream_ctx_t;

typedef struct
{
   sse_parser_t parser;
   server_http_sse_event_emit emit;
   void *emit_ctx;
   char event[64];
   char *data;
   size_t data_len, data_cap;
   int emitted, saw_invalid_request, failed, saw_reasoning;
   anthropic_backend_stream_state_t backend;
   anthropic_stream_state_t frontend;
   aimee_ir_response_builder_t assembled;
   aimee_anthropic_replay_t replay;
   const char *model;
   char *message_id;
   anthropic_safeguard_emit_t safeguard_emit;
} native_ir_stream_ctx_t;

static int messages_publish_delta(const char *message_id, const aimee_delta_t *delta)
{
   aimee_session_event_t event = {.kind = AIMEE_SESSION_DELTA, .role = "assistant", .delta = delta};
   event.message_id = message_id && message_id[0] ? message_id : "native";
   return aimee_ir_session_emit(&event);
}

/* Stream canonical deltas live to the Anthropic SSE client as they arrive; hold
 * only the terminal message_delta + message_stop until projection completes so
 * observed usage (input_tokens, output_tokens, cache tokens) is delivered on
 * message_delta per the Anthropic streaming specification. */
static int prov_accept_delta(prov_stream_ctx_t *stream, const aimee_delta_t *delta)
{
   if (aimee_ir_response_builder_apply(&stream->assembled, delta) ||
       messages_publish_delta(stream->msg_id, delta))
   {
      aimee_ir_session_fail_capture();
      stream->ir_failed = 1;
      return -1;
   }
   if (stream->emit && delta->type != AIMEE_DELTA_TURN_STOP)
   {
      aimee_delta_t live = *delta;
      if (live.type == AIMEE_DELTA_TURN_START && live.usage_unobserved)
      {
         live.usage_unobserved = 0;
         live.usage_in = 0;
      }
      if (anthropic_delta_emit(&live, &stream->frontend, stream->msg_id, stream->model,
                               stream->emit, stream->emit_ctx) < 0)
      {
         stream->ir_failed = 1;
         return -1;
      }
   }
   return 0;
}

static int prov_line_cb(const char *line, size_t len, void *ud)
{
   prov_stream_ctx_t *c = (prov_stream_ctx_t *)ud;
   if (len >= 5 && strncmp(line, "data:", 5) == 0)
   {
      const char *p = line + 5;
      while (p < line + len && *p == ' ')
         p++;
      size_t data_length = (size_t)(line + len - p);
      if (!data_length)
         return 0;
      {
         if (data_length == 6 && !memcmp(p, "[DONE]", 6))
         {
            aimee_delta_t terminal;
            int n = openai_stream_finish(&c->ir_ost, &terminal, 1);
            if (n < 0)
            {
               c->ir_failed = 1;
               return -1;
            }
            if (n && prov_accept_delta(c, &terminal))
               return -1;
            return 0;
         }
         cJSON *chunk = aimee_ir_json_parse_frame(p, data_length);
         if (!chunk)
         {
            c->ir_failed = 1;
            aimee_ir_session_fail_capture();
            return -1;
         }
         if (chunk)
         {
            /* A finish chunk closes EVERY open block (reasoning + text + up to
             * AIMEE_STREAM_MAX_TOOLS tool blocks) then TURN_STOP in one call, and
             * a chunk carrying many tool_calls opens as many; size the buffer to
             * hold the worst case so the terminal TURN_STOP is never truncated
             * (which would hang the client's SSE reader). The +8 headroom covers a
             * reasoning block's START/DELTA/STOP on top of the text + tool worst
             * case, since one chunk may carry reasoning and content together. */
            aimee_delta_t deltas[3 * AIMEE_STREAM_MAX_TOOLS + 8];
            int n = openai_chunk_to_deltas(chunk, &c->ir_ost, deltas,
                                           (int)(sizeof deltas / sizeof deltas[0]));
            if (n < 0)
            {
               c->ir_failed = 1;
               cJSON_Delete(chunk);
               return -1;
            }
            for (int i = 0; i < n; i++)
               if (prov_accept_delta(c, &deltas[i]))
               {
                  cJSON_Delete(chunk);
                  return -1;
               }
            cJSON_Delete(chunk);
         }
         else
         {
            c->ir_failed = 1;
            return -1;
         }
      }
   }
   return 0;
}

static int prov_chunk_cb(const char *data, size_t len, void *ud)
{
   prov_stream_ctx_t *c = (prov_stream_ctx_t *)ud;
   return sse_parser_feed(&c->parser, data, len, prov_line_cb, c);
}

static int native_ir_append_data(native_ir_stream_ctx_t *c, const char *data)
{
   size_t add = strlen(data), sep = c->data_len ? 1 : 0;
   /* Bound an individual native frame before decoding it. */
   if (add + sep > 16 * 1024 * 1024 || c->data_len > 16 * 1024 * 1024 - add - sep)
      return -1;
   size_t need = c->data_len + sep + add + 1;
   if (need > c->data_cap)
   {
      size_t cap = c->data_cap ? c->data_cap : 4096;
      while (cap < need)
         cap *= 2;
      char *tmp = realloc(c->data, cap);
      if (!tmp)
         return -1;
      c->data = tmp;
      c->data_cap = cap;
   }
   if (sep)
      c->data[c->data_len++] = '\n';
   memcpy(c->data + c->data_len, data, add + 1);
   c->data_len += add;
   return 0;
}

static int native_ir_flush(native_ir_stream_ctx_t *c)
{
   if (c->failed)
      return -1;
   if (!c->data_len)
   {
      c->event[0] = 0;
      return 0;
   }
   cJSON *payload = aimee_ir_json_parse_frame(c->data, c->data_len);
   const char *type = jo_cstr(payload, "type");
   const char *event = c->event[0] ? c->event : type;
   if (payload && (!type[0] || !strcmp(type, event)))
   {
      if (!strcmp(event, "safeguard_results"))
      {
         if (c->emit)
            c->emit(c->emit_ctx, event, c->data);
         c->emitted++;
         cJSON_Delete(payload);
         c->event[0] = 0;
         c->data_len = 0;
         c->data[0] = 0;
         return c->failed ? -1 : 0;
      }
      if (!strcmp(event, "message_start"))
      {
         anthropic_safeguard_replace(
             &c->safeguard_emit.msg_start_top,
             cJSON_GetObjectItemCaseSensitive(payload, "safeguard_results"));
         anthropic_safeguard_replace(
             &c->safeguard_emit.msg_start_message,
             cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(payload, "message"),
                                              "safeguard_results"));
      }
      else if (!strcmp(event, "message_delta"))
      {
         anthropic_safeguard_replace(
             &c->safeguard_emit.msg_delta_top,
             cJSON_GetObjectItemCaseSensitive(payload, "safeguard_results"));
         anthropic_safeguard_replace(
             &c->safeguard_emit.msg_delta_inner,
             cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(payload, "delta"),
                                              "safeguard_results"));
      }
      else if (!strcmp(event, "message_stop"))
         anthropic_safeguard_replace(
             &c->safeguard_emit.msg_stop_top,
             cJSON_GetObjectItemCaseSensitive(payload, "safeguard_results"));
   }
   aimee_delta_t delta;
   int n = payload && (!type[0] || !strcmp(type, event))
               ? anthropic_stream_to_deltas(event, payload, &c->backend, &delta, 1)
               : -1;
   if (gw_stream_anthropic_error_is_invalid_request(c->data))
      c->saw_invalid_request = 1;
   if (n > 0 && delta.type == AIMEE_DELTA_TURN_START)
   {
      const cJSON *message = cJSON_GetObjectItemCaseSensitive(payload, "message");
      const char *id = jo_cstr(message, "id");
      c->message_id = strdup(id[0] ? id : "native");
      if (!c->message_id)
         n = -1;
   }
   if (n > 0 && aimee_ir_response_builder_apply(&c->assembled, &delta))
      n = -1;
   if (n > 0 && delta.type == AIMEE_DELTA_TURN_STOP)
   {
      if (aimee_anthropic_bind_response(&c->replay, &c->assembled.response))
         n = -1;
      if (n > 0)
      {
         aimee_message_t message = {.role = "assistant",
                                    .blocks = c->assembled.response.content,
                                    .n_blocks = c->assembled.response.n_content};
         aimee_session_event_t snapshot = {
             .kind = AIMEE_SESSION_MESSAGE, .message_id = c->message_id, .message = &message};
         if (aimee_ir_session_emit(&snapshot))
            n = -1;
      }
   }
   if (n > 0 && messages_publish_delta(c->message_id, &delta))
      n = -1;
   if (n > 0)
   {
      if (delta.kind == AIMEE_BLK_THINKING && (delta.text_delta || delta.redacted_content))
         c->saw_reasoning = 1;
      c->safeguard_emit.emit = c->emit;
      c->safeguard_emit.emit_ctx = c->emit_ctx;
      int emitted = anthropic_delta_emit(&delta, &c->frontend, c->message_id, c->model,
                                         anthropic_safeguard_emit_cb, &c->safeguard_emit);
      if (emitted < 0)
         c->failed = 1;
      else
         c->emitted += emitted;
      if (delta.type == AIMEE_DELTA_ERROR)
         c->failed = 1;
   }
   if (n < 0)
      c->failed = 1;
   cJSON_Delete(payload);
   c->event[0] = 0;
   c->data_len = 0;
   c->data[0] = 0;
   return c->failed ? -1 : 0;
}

static int native_ir_line_cb(const char *line, size_t len, void *ud)
{
   native_ir_stream_ctx_t *c = ud;
   if (!len)
      return native_ir_flush(c);
   if (len >= 6 && !strncmp(line, "event:", 6))
   {
      const char *p = line + 6;
      if (*p == ' ')
         p++;
      if (strlen(p) >= sizeof c->event)
         return -1;
      snprintf(c->event, sizeof c->event, "%s", p);
   }
   else if (len >= 5 && !strncmp(line, "data:", 5))
   {
      const char *p = line + 5;
      if (*p == ' ')
         p++;
      return native_ir_append_data(c, p);
   }
   return 0;
}

static int native_ir_chunk_cb(const char *data, size_t len, void *ud)
{
   native_ir_stream_ctx_t *c = ud;
   int rc = sse_parser_feed(&c->parser, data, len, native_ir_line_cb, c);
   if (rc)
      c->failed = 1;
   return rc;
}

static void messages_stream_pipeline_error(server_http_sse_event_emit emit, void *ctx)
{
   const char *error = wire_fence_last_error();
   char frame[256];
   snprintf(frame, sizeof(frame),
            "{\"type\":\"error\",\"error\":{\"type\":\"%s\",\"message\":\"%s\"}}",
            wire_fence_error_type(error), error);
   if (emit)
      emit(ctx, "error", frame);
}

/* P2c buffered-replay streaming: fetch the upstream reply to completion, police the
 * parsed struct, and replay it as a well-formed Anthropic SSE sequence. Used when
 * gateway_prevent_subagents is on, or the primary speaks the OpenAI Responses wire
 * (whose stream shape the incremental translator does not understand). Extracted
 * verbatim from messages_stream(); goto cleanup became return (the caller runs the
 * shared cleanup). */
static void messages_stream_buffered_replay(const char *url, const char *auth,
                                            const void *prov_body, size_t prov_body_len,
                                            const char *extra, agent_t *ag,
                                            const delegate_driver_t *driver, const char *model,
                                            const char *msg_id, int responses_wire,
                                            const aimee_request_t *policy,
                                            server_http_sse_event_emit emit, void *ctx)
{
   char *frame = NULL;
   aimee_response_t response = {0};
   wire_fence_route_t route = responses_wire                ? WIRE_FENCE_OPENAI_RESPONSES
                              : driver_is_anthropic(driver) ? WIRE_FENCE_ANTHROPIC_MESSAGES
                                                            : WIRE_FENCE_OPENAI_CHAT;
   aimee_anthropic_replay_t replay = {0};
   if (route == WIRE_FENCE_ANTHROPIC_MESSAGES &&
       aimee_anthropic_replay_prepare(prov_body, prov_body_len, &replay))
   {
      aimee_delta_t failure = {.type = AIMEE_DELTA_ERROR,
                               .error_message = "cannot bind native replay prefix"};
      anthropic_stream_state_t state = {0};
      if (!messages_publish_delta(msg_id, &failure))
         anthropic_delta_emit(&failure, &state, msg_id, model, emit, ctx);
      return;
   }
   int status =
       wire_fence_post(url, auth, prov_body, prov_body_len, &frame, ag->timeout_ms,
                       extra[0] ? extra : NULL, 1, 0, 0, ag->provider, ag->model, NULL, route);
   anthropic_safeguard_emit_t sg_emit = {.emit = emit, .emit_ctx = ctx};
   if (status == 200 && route == WIRE_FENCE_ANTHROPIC_MESSAGES)
      anthropic_extract_safeguard_results(frame, &sg_emit.msg_delta_top);
   if (status == HTTP_RETRY_ADMISSION_REFUSED)
      messages_stream_pipeline_error(emit, ctx);
   else if (status != 200 && messages_is_context_length_error(status, frame))
   {
      int overflow_toks = messages_parse_overflow_prompt_tokens(frame);
      if (overflow_toks > 0)
         messages_tokcal_observe(ag, messages_estimate_tokens(policy), overflow_toks, 1);
      messages_emit_prompt_too_long_sse(emit, ctx, policy, ag, frame);
   }
   else if (status != 200 ||
            messages_decode_response(frame, driver, responses_wire, &replay, &response) ||
            agent_response_govern(&response, server_model_governance_enabled(),
                                  gateway_prevent_subagents_enabled(), NULL, 0) < 0 ||
            gw_ir_response_run_completion(&response, policy) < 0 ||
            messages_emit_response_ex(&response, msg_id, model, anthropic_safeguard_emit_cb,
                                      &sg_emit, route != WIRE_FENCE_ANTHROPIC_MESSAGES))
   {
      anthropic_stream_state_t state = {0};
      char reason[128];
      snprintf(reason, sizeof reason,
               status == 200 ? "invalid canonical provider response"
                             : "primary provider call failed with status %d",
               status);
      aimee_delta_t error = {.type = AIMEE_DELTA_ERROR, .error_message = reason};
      anthropic_delta_emit(&error, &state, msg_id, model, emit, ctx);
   }
   if (status == 200 && response.usage_in > 0 && !response.usage_unobserved)
      messages_tokcal_observe(ag, messages_estimate_tokens(policy), (int)response.usage_in, 0);
   if (status == 200 && response.role && agent_ingress_accounting_enabled())
      agent_ingress_record_cost(
          ag->name, ag->model, model, messages_stop_reason(&response), (int)response.usage_in,
          (int)response.usage_out, (int)response.usage_cache_write, (int)response.usage_cache_read,
          "anthropic-ingress", response.usage_unobserved ? "unobserved" : NULL);
   anthropic_safeguard_emit_free(&sg_emit);
   aimee_response_free(&response);
   free(frame);
}

/* Native frames are admitted and persisted before the client renderer sees them. */
static int messages_stream_native_ir(const char *url, const char *auth, const void *prov_body,
                                     size_t prov_body_len, const char *extra, agent_t *ag,
                                     const char *model, server_http_sse_event_emit emit, void *ctx,
                                     int *invalid_frame_out)
{
   native_ir_stream_ctx_t stream = {.emit = emit,
                                    .emit_ctx = ctx,
                                    .model = model,
                                    .safeguard_emit = {.emit = emit, .emit_ctx = ctx}};
   if (aimee_anthropic_replay_prepare(prov_body, prov_body_len, &stream.replay))
   {
      aimee_delta_t error = {.type = AIMEE_DELTA_ERROR,
                             .error_message = "cannot bind native replay prefix"};
      if (!messages_publish_delta("native", &error))
         anthropic_delta_emit(&error, &stream.frontend, "native", model, emit, ctx);
      return -1;
   }
   sse_parser_init(&stream.parser);
   anthropic_backend_stream_state_init(&stream.backend);
   int status = wire_fence_post_stream(url, auth, prov_body, prov_body_len, native_ir_chunk_cb,
                                       &stream, ag->timeout_ms, extra[0] ? extra : NULL,
                                       ag->provider, ag->model, WIRE_FENCE_ANTHROPIC_MESSAGES);
   if (status == HTTP_RETRY_ADMISSION_REFUSED)
      messages_stream_pipeline_error(emit, ctx);
   else if (status != 200 || stream.failed || stream.parser.buf_len || stream.data_len ||
            !stream.backend.terminal_emitted)
   {
      if (!stream.backend.failed)
      {
         aimee_delta_t error = {
             .type = AIMEE_DELTA_ERROR,
             .error_message =
                 "Provider stream failed canonical admission or ended before completion"};
         if (!aimee_ir_session_capture_failed())
            messages_publish_delta(stream.message_id, &error);
         anthropic_delta_emit(&error, &stream.frontend, stream.message_id, model, emit, ctx);
      }
      status = -1;
   }
   if (status != HTTP_RETRY_ADMISSION_REFUSED && agent_ingress_accounting_enabled())
      agent_ingress_record_cost(
          ag->name, ag->model, model, NULL, (int)stream.backend.pending_usage_in,
          (int)stream.backend.pending_usage_out, (int)stream.backend.pending_cache_write,
          (int)stream.backend.pending_cache_read, "anthropic-ingress",
          !stream.backend.terminal_emitted || stream.assembled.response.usage_unobserved
              ? "unobserved"
              : (status == 200 ? "realized" : "partial"));
   if (stream.saw_reasoning)
      aimee_ir_metric_inc(status == 200 ? AIMEE_IR_M_REASONING_OBSERVED
                                        : AIMEE_IR_M_REASONING_INCOMPLETE,
                          AIMEE_WIRE_ANTHROPIC);
   if (invalid_frame_out)
      *invalid_frame_out = stream.saw_invalid_request;
   sse_parser_free(&stream.parser);
   anthropic_safeguard_emit_free(&stream.safeguard_emit);
   free(stream.data);
   free(stream.message_id);
   aimee_ir_response_builder_free(&stream.assembled);
   return status;
}

/* Chat usage arrives after its content. Assemble canonical deltas before
 * replaying Anthropic SSE so its first frame carries observed input usage. */
/* Returns the upstream HTTP status, so the caller can tell a payload the
 * provider rejected from a stream that merely ended. */
static int messages_stream_ir_relay_ex(const char *url, const char *auth, const void *prov_body,
                                       size_t prov_body_len, const char *extra, agent_t *ag,
                                       const char *model, const char *msg_id,
                                       server_http_sse_event_emit emit, void *ctx,
                                       int defer_400_error, int raw_est)
{
   prov_stream_ctx_t pc;
   /* Native chunks enter the canonical delta model before client rendering. */
   memset(&pc, 0, sizeof pc);
   sse_parser_init(&pc.parser);
   openai_stream_state_init(&pc.ir_ost);
   pc.emit = emit;
   pc.emit_ctx = ctx;
   pc.msg_id = msg_id;
   pc.model = model;
   int ir_status = wire_fence_post_stream(url, auth, prov_body, prov_body_len, prov_chunk_cb, &pc,
                                          ag->timeout_ms, extra[0] ? extra : NULL, ag->provider,
                                          ag->model, WIRE_FENCE_OPENAI_CHAT);
   sse_parser_free(&pc.parser);
   if (ir_status == HTTP_RETRY_ADMISSION_REFUSED)
   {
      messages_stream_pipeline_error(emit, ctx);
      aimee_ir_response_builder_free(&pc.assembled);
      return ir_status;
   }
   if (defer_400_error && !pc.frontend.started && (ir_status == 400 || ir_status == 413))
   {
      aimee_ir_response_builder_free(&pc.assembled);
      return ir_status;
   }
   if (!pc.ir_failed && ir_status == 200 && !pc.ir_ost.stopped)
   {
      aimee_delta_t terminal;
      int n = openai_stream_finish(&pc.ir_ost, &terminal, 1);
      if (n < 0 || (n > 0 && prov_accept_delta(&pc, &terminal)))
         pc.ir_failed = 1;
   }
   if (pc.ir_failed || ir_status != 200 || !pc.assembled.complete ||
       pc.assembled.response.usage_unobserved ||
       messages_response_projection(&pc.assembled.response))
   {
      aimee_delta_t error = {
          .type = AIMEE_DELTA_ERROR,
          .error_message = "Provider stream failed canonical admission or has no observed usage"};
      anthropic_delta_emit(&error, &pc.frontend, msg_id, model, emit, ctx);
      ir_status = -1;
   }
   else
   {
      const aimee_response_t *resp = &pc.assembled.response;
      long emit_in = resp->usage_in;
      if (resp->usage_cache_read > 0 && emit_in >= resp->usage_cache_read)
         emit_in -= resp->usage_cache_read;
      if (!pc.frontend.started)
      {
         aimee_delta_t start = {.type = AIMEE_DELTA_TURN_START,
                                .usage_in = emit_in,
                                .usage_cache_read = resp->usage_cache_read,
                                .usage_cache_write = resp->usage_cache_write};
         anthropic_delta_emit(&start, &pc.frontend, msg_id, model, emit, ctx);
      }
      aimee_delta_t stop = {.type = AIMEE_DELTA_TURN_STOP,
                            .stop_reason = resp->stop_reason,
                            .raw_stop_reason = resp->raw_stop_reason,
                            .refusal = resp->refusal,
                            .usage_in = emit_in,
                            .usage_out = resp->usage_out,
                            .usage_cache_read = resp->usage_cache_read,
                            .usage_cache_write = resp->usage_cache_write,
                            .usage_reasoning = resp->usage_reasoning,
                            .usage_unobserved = resp->usage_unobserved};
      if (anthropic_delta_emit(&stop, &pc.frontend, msg_id, model, emit, ctx) < 0)
      {
         aimee_delta_t error = {
             .type = AIMEE_DELTA_ERROR,
             .error_message =
                 "Provider stream failed canonical admission or has no observed usage"};
         anthropic_delta_emit(&error, &pc.frontend, msg_id, model, emit, ctx);
         ir_status = -1;
      }
   }
   if (ir_status == 200 && pc.assembled.complete && pc.assembled.response.usage_in > 0 &&
       !pc.assembled.response.usage_unobserved)
      messages_tokcal_observe(ag, raw_est, (int)pc.assembled.response.usage_in, 0);
   if (agent_ingress_accounting_enabled())
   {
      const aimee_response_t *response = &pc.assembled.response;
      agent_ingress_record_cost(ag->name, ag->model, model, NULL, (int)response->usage_in,
                                (int)response->usage_out, (int)response->usage_cache_write,
                                (int)response->usage_cache_read, "anthropic-ingress",
                                !pc.assembled.complete || response->usage_unobserved
                                    ? "unobserved"
                                    : (ir_status == 200 ? "realized" : "partial"));
   }
   aimee_ir_response_builder_free(&pc.assembled);
   return ir_status;
}

static int messages_stream_ir_relay(const char *url, const char *auth, const void *prov_body,
                                    size_t prov_body_len, const char *extra, agent_t *ag,
                                    const char *model, const char *msg_id,
                                    server_http_sse_event_emit emit, void *ctx)
{
   return messages_stream_ir_relay_ex(url, auth, prov_body, prov_body_len, extra, ag, model, msg_id,
                                      emit, ctx, 0, 0);
}

typedef struct
{
   pthread_mutex_t mu;
   anthropic_stream_state_t state;
   const char *msg_id;
   const char *model;
   server_http_sse_event_emit emit;
   void *emit_ctx;
   int block_index;
   int open_kind; /* 0 = none, 1 = thinking, 2 = text */
} gemini_sse_ctx_t;

static void gemini_sse_close_block_locked(gemini_sse_ctx_t *gs)
{
   if (!gs || !gs->open_kind)
      return;
   aimee_delta_t stop = {.type = AIMEE_DELTA_BLOCK_STOP,
                         .block_id = gs->block_index,
                         .kind = gs->open_kind == 1 ? AIMEE_BLK_THINKING : AIMEE_BLK_TEXT};
   (void)anthropic_delta_emit(&stop, &gs->state, gs->msg_id, gs->model, gs->emit, gs->emit_ctx);
   gs->block_index++;
   gs->open_kind = 0;
}

static void gemini_sse_close_block(gemini_sse_ctx_t *gs)
{
   if (!gs)
      return;
   pthread_mutex_lock(&gs->mu);
   gemini_sse_close_block_locked(gs);
   pthread_mutex_unlock(&gs->mu);
}

static void gemini_sse_on_thinking(const char *text, void *vctx)
{
   gemini_sse_ctx_t *gs = (gemini_sse_ctx_t *)vctx;
   if (!gs || !text || !text[0])
      return;
   pthread_mutex_lock(&gs->mu);
   if (gs->open_kind == 2)
      gemini_sse_close_block_locked(gs);
   if (gs->open_kind != 1)
   {
      aimee_delta_t start = {
          .type = AIMEE_DELTA_BLOCK_START, .block_id = gs->block_index, .kind = AIMEE_BLK_THINKING};
      (void)anthropic_delta_emit(&start, &gs->state, gs->msg_id, gs->model, gs->emit, gs->emit_ctx);
      gs->open_kind = 1;
   }
   aimee_delta_t delta = {.type = AIMEE_DELTA_BLOCK_DELTA,
                          .block_id = gs->block_index,
                          .kind = AIMEE_BLK_THINKING,
                          .text_delta = text};
   (void)anthropic_delta_emit(&delta, &gs->state, gs->msg_id, gs->model, gs->emit, gs->emit_ctx);
   pthread_mutex_unlock(&gs->mu);
}

static void gemini_sse_on_text(const char *text, void *vctx)
{
   gemini_sse_ctx_t *gs = (gemini_sse_ctx_t *)vctx;
   if (!gs || !text || !text[0])
      return;
   pthread_mutex_lock(&gs->mu);
   if (gs->open_kind == 1)
      gemini_sse_close_block_locked(gs);
   if (gs->open_kind != 2)
   {
      aimee_delta_t start = {
          .type = AIMEE_DELTA_BLOCK_START, .block_id = gs->block_index, .kind = AIMEE_BLK_TEXT};
      (void)anthropic_delta_emit(&start, &gs->state, gs->msg_id, gs->model, gs->emit, gs->emit_ctx);
      gs->open_kind = 2;
   }
   aimee_delta_t delta = {.type = AIMEE_DELTA_BLOCK_DELTA,
                          .block_id = gs->block_index,
                          .kind = AIMEE_BLK_TEXT,
                          .text_delta = text};
   (void)anthropic_delta_emit(&delta, &gs->state, gs->msg_id, gs->model, gs->emit, gs->emit_ctx);
   pthread_mutex_unlock(&gs->mu);
}

static void gemini_sse_on_keepalive(void *vctx)
{
   gemini_sse_ctx_t *gs = (gemini_sse_ctx_t *)vctx;
   if (!gs || !gs->emit)
      return;
   pthread_mutex_lock(&gs->mu);
   gs->emit(gs->emit_ctx, "ping", "{\"type\":\"ping\"}");
   pthread_mutex_unlock(&gs->mu);
}

static int messages_stream(const char *body, server_http_sse_event_emit emit, void *ctx)
{
   cJSON *req = cJSON_Parse((body && body[0]) ? body : "{}");
   agent_t agbuf;
   const char *model = req ? jo_cstr(req, "model") : "";
   agent_t *ag = (req && resolve_requested_agent(&agbuf, model) == 0) ? &agbuf : NULL;
   aimee_request_t policy = {0};
   char policy_error[128];
   cJSON *mutation = NULL;
   char *prov_body = NULL;
   char url[MAX_ENDPOINT_LEN + 64];
   char auth[MAX_API_KEY_LEN + 32];
   char extra[2048];
   char msg_id[48];
   const delegate_driver_t *driver;
   int responses_wire = 0;
   wire_fence_t *wire_snapshot = NULL;
   gw_mutate_ctx_t gwmc;
   /* 200 unless a streaming helper reports otherwise. The native relay path
      jumps to cleanup without calling one, and it must not read as a rejection. */
   int stream_status = 200;
   /* Set only by the native relay, which is the one path that can see an
      upstream error frame; the translator paths leave it 0. */
   int stream_bad_frame = 0;
   const void *wire_prov_body = NULL;
   size_t wire_prov_body_len = 0;

   gw_mutate_ctx_init(&gwmc);

   mint_msg_id(msg_id, sizeof(msg_id));

   /* An explicit unknown model is an error. If the default is unavailable,
    * preserve the prior well-formed empty stream so a committed SSE response
    * still terminates cleanly rather than hanging. */
   if (!req || !ag)
   {
      if (req && model[0] && strcmp(model, "aimee") != 0)
      {
         char err[512];
         snprintf(err, sizeof(err),
                  "{\"type\":\"error\",\"error\":{\"type\":\"not_found_error\","
                  "\"message\":\"the requested model is not available\"}}");
         emit(ctx, "error", err);
         cJSON_Delete(req);
         return 0;
      }
      anthropic_stream_state_t state = {0};
      aimee_delta_t error = {.type = AIMEE_DELTA_ERROR,
                             .error_message = "Cannot initialize provider request"};
      anthropic_delta_emit(&error, &state, msg_id, model, emit, ctx);
      cJSON_Delete(req);
      return 0;
   }

   delegate_drivers_init();
   driver = delegate_driver_get(ag->provider);
   /* Exact-parity passthrough only applies to the Anthropic-native path. */
   int parity = driver_is_anthropic(driver);
   if (messages_prepare_request(body, ag, parity, &policy, policy_error, sizeof policy_error) ||
       messages_mutate_request(&policy, parity, &mutation, &gwmc))
   {
      anthropic_stream_state_t state = {0};
      aimee_delta_t error = {.type = AIMEE_DELTA_ERROR,
                             .error_message = "Cannot assemble canonical provider request"};
      anthropic_delta_emit(&error, &state, msg_id, model, emit, ctx);
      stream_status = 400;
      goto cleanup;
   }
   shadow_mirror_dispatch_admitted(&policy);
   if (server_model_uses_gemini_headless(ag))
   {
      int (*const stream_fn)(const provider_cli_cfg_t *, const gemini_headless_stream_cb_t *,
                             agent_result_t *) = gemini_headless_run_stream;
      int (*const run_fn)(const provider_cli_cfg_t *, agent_result_t *) = gemini_headless_run;
      if (!run_fn && !stream_fn)
      {
         anthropic_stream_state_t state = {0};
         aimee_delta_t error = {.type = AIMEE_DELTA_ERROR,
                                .error_message = "gemini headless runtime is unavailable"};
         anthropic_delta_emit(&error, &state, msg_id, model, emit, ctx);
         stream_status = 503;
         goto cleanup;
      }
      provider_cli_cfg_t cli_cfg = {0};
      agent_result_t cli_out = {0};
      cli_cfg.agent = ag;
      cli_cfg.canonical_request = &policy;
      if (stream_fn)
      {
         gemini_sse_ctx_t gs = {.msg_id = msg_id, .model = model, .emit = emit, .emit_ctx = ctx};
         pthread_mutex_init(&gs.mu, NULL);
         aimee_delta_t start = {.type = AIMEE_DELTA_TURN_START};
         (void)anthropic_delta_emit(&start, &gs.state, msg_id, model, emit, ctx);
         gemini_headless_stream_cb_t gcb = {.on_text = gemini_sse_on_text,
                                            .on_thinking = gemini_sse_on_thinking,
                                            .on_keepalive = gemini_sse_on_keepalive,
                                            .ctx = &gs};
         int rc = stream_fn(&cli_cfg, &gcb, &cli_out);
         gemini_sse_close_block(&gs);
         pthread_mutex_destroy(&gs.mu);
         if (rc != 0 || !cli_out.success ||
             agent_response_govern(&cli_out.canonical_response, server_model_governance_enabled(),
                                   gateway_prevent_subagents_enabled(), NULL, 0) < 0 ||
             gw_ir_response_run_completion(&cli_out.canonical_response, &policy) < 0)
         {
            aimee_delta_t error = {.type = AIMEE_DELTA_ERROR,
                                   .error_message = cli_out.error[0]
                                                        ? cli_out.error
                                                        : "gemini headless execution failed"};
            anthropic_delta_emit(&error, &gs.state, msg_id, model, emit, ctx);
            stream_status = 502;
         }
         else
         {
            int tool_emit_failed = 0;
            for (int i = 0; i < cli_out.canonical_response.n_content && !tool_emit_failed; i++)
            {
               const aimee_block_t *block = &cli_out.canonical_response.content[i];
               if (block->type != AIMEE_BLK_TOOL_USE)
                  continue;
               char *arguments =
                   block->tool_input ? cJSON_PrintUnformatted(block->tool_input) : strdup("{}");
               aimee_delta_t d = {.type = AIMEE_DELTA_BLOCK_START,
                                  .block_id = gs.block_index++,
                                  .kind = AIMEE_BLK_TOOL_USE,
                                  .tool_id = block->tool_id,
                                  .tool_name = block->tool_name};
               int ok =
                   arguments && anthropic_delta_emit(&d, &gs.state, msg_id, model, emit, ctx) > 0;
               if (ok)
               {
                  d.type = AIMEE_DELTA_BLOCK_DELTA;
                  d.tool_args_delta = arguments;
                  ok = anthropic_delta_emit(&d, &gs.state, msg_id, model, emit, ctx) > 0;
               }
               if (ok)
               {
                  d.type = AIMEE_DELTA_BLOCK_STOP;
                  d.tool_args_delta = NULL;
                  ok = anthropic_delta_emit(&d, &gs.state, msg_id, model, emit, ctx) > 0;
               }
               free(arguments);
               if (!ok)
                  tool_emit_failed = 1;
            }
            if (tool_emit_failed)
            {
               aimee_delta_t error = {.type = AIMEE_DELTA_ERROR,
                                      .error_message = "failed to emit streamed tool block"};
               anthropic_delta_emit(&error, &gs.state, msg_id, model, emit, ctx);
               stream_status = 502;
            }
            else
            {
               cJSON *last = cJSON_CreateObject();
               cJSON *stop = last ? cJSON_AddObjectToObject(last, "delta") : NULL;
               cJSON *usage = last ? cJSON_AddObjectToObject(last, "usage") : NULL;
               if (last && stop && usage)
               {
                  cJSON_AddStringToObject(last, "type", "message_delta");
                  cJSON_AddStringToObject(stop, "stop_reason",
                                          messages_stop_reason(&cli_out.canonical_response));
                  cJSON_AddNullToObject(stop, "stop_sequence");
                  cJSON_AddNumberToObject(usage, "output_tokens",
                                          (double)cli_out.canonical_response.usage_out);
                  (void)messages_emit_json(emit, ctx, "message_delta", last);
               }
               else
                  cJSON_Delete(last);
               cJSON *mstop = cJSON_CreateObject();
               if (mstop)
               {
                  cJSON_AddStringToObject(mstop, "type", "message_stop");
                  (void)messages_emit_json(emit, ctx, "message_stop", mstop);
               }
               stream_status = 200;
               if (cli_out.canonical_response.role && agent_ingress_accounting_enabled())
                  agent_ingress_record_cost(
                      ag->name, ag->model, model, messages_stop_reason(&cli_out.canonical_response),
                      (int)cli_out.canonical_response.usage_in,
                      (int)cli_out.canonical_response.usage_out,
                      (int)cli_out.canonical_response.usage_cache_write,
                      (int)cli_out.canonical_response.usage_cache_read, "anthropic-ingress",
                      cli_out.canonical_response.usage_unobserved ? "unobserved" : NULL);
            }
         }
      }
      else if (run_fn(&cli_cfg, &cli_out) != 0 || !cli_out.success ||
               agent_response_govern(&cli_out.canonical_response, server_model_governance_enabled(),
                                     gateway_prevent_subagents_enabled(), NULL, 0) < 0 ||
               gw_ir_response_run_completion(&cli_out.canonical_response, &policy) < 0 ||
               messages_emit_response(&cli_out.canonical_response, msg_id, model, emit, ctx) != 0)
      {
         anthropic_stream_state_t state = {0};
         aimee_delta_t error = {.type = AIMEE_DELTA_ERROR,
                                .error_message = cli_out.error[0]
                                                     ? cli_out.error
                                                     : "gemini headless execution failed"};
         anthropic_delta_emit(&error, &state, msg_id, model, emit, ctx);
         stream_status = 502;
      }
      else
      {
         stream_status = 200;
         if (cli_out.canonical_response.role && agent_ingress_accounting_enabled())
            agent_ingress_record_cost(
                ag->name, ag->model, model, messages_stop_reason(&cli_out.canonical_response),
                (int)cli_out.canonical_response.usage_in, (int)cli_out.canonical_response.usage_out,
                (int)cli_out.canonical_response.usage_cache_write,
                (int)cli_out.canonical_response.usage_cache_read, "anthropic-ingress",
                cli_out.canonical_response.usage_unobserved ? "unobserved" : NULL);
      }
      aimee_response_free(&cli_out.canonical_response);
      goto cleanup;
   }
   if (delegate_build_url(driver, ag, url, sizeof(url)) != 0 ||
       native_beta_url(url, sizeof url, parity) ||
       agent_resolve_auth_headers(ag, auth, sizeof auth, extra, sizeof extra) != 0)
      goto cleanup;
   if (agent_uses_native_memory(ag))
      aimee_ir_append_native_headers(extra, sizeof extra, NULL, NULL);
   /* The Responses replay path is keyed off the actual upstream shape, not the
    * provider label, so Codex aliases that still resolve to /responses stay in
    * the buffered replay path too. */
   responses_wire = strstr(url, "/responses") != NULL;
   if (parity && build_anthropic_parity_headers(extra, sizeof extra, ag))
   {
      anthropic_stream_state_t state = {0};
      aimee_delta_t error = {.type = AIMEE_DELTA_ERROR,
                             .error_message = "invalid OAuth capability headers"};
      anthropic_delta_emit(&error, &state, msg_id, model, emit, ctx);
      stream_status = 400;
      goto cleanup;
   }

   /* Whether we ask the UPSTREAM to stream depends on how we READ the reply, not on
    * what the client asked. The buffered-replay path (prevent-subagents, or a
    * /responses wire) fetches the reply to completion, so it must request a
    * NON-streaming body for the non-responses wires -- asking for SSE and then
    * cJSON_Parse'ing it is the "unparseable reply" bug. This applies to the ANTHROPIC
    * parity build too, not only the IR/openai build below. */
   /* Any provider may need the response completion stage after an edit. Buffer
    * only armed turns so the bounded completion behavior is independent of the
    * client/provider protocol pairing. Unarmed native Anthropic turns retain incremental
    * canonical relay. */
   int completion_buffered = gw_ir_response_completion_armed(&policy);
   int buffered_replay =
       gateway_prevent_subagents_enabled() || responses_wire || completion_buffered ||
       agent_tools_module_native_requires_buffered_v1(policy.tools, (size_t)policy.n_tools);
   int upstream_stream = responses_wire ? 1 : (buffered_replay ? 0 : 1);

   policy.stream = upstream_stream;
   prov_body = agent_render_gateway_request_ir(ag, &policy,
                                               parity           ? AIMEE_WIRE_ANTHROPIC
                                               : responses_wire ? AIMEE_WIRE_RESPONSES
                                                                : AIMEE_WIRE_OPENAI_CHAT);
   if (prov_body && parity)
      prov_body = anthropic_inject_safeguards_json(prov_body, req);

   if (!prov_body)
   {
      anthropic_stream_state_t state = {0};
      aimee_delta_t error = {.type = AIMEE_DELTA_ERROR,
                             .error_message = "could not assemble canonical provider request"};
      anthropic_delta_emit(&error, &state, msg_id, model, emit, ctx);
      stream_status = 500;
      goto cleanup;
   }
   const char *pristine_body = prov_body ? prov_body : "{}";
   int economizer_active = econ_mode_current() != ECON_MODE_OFF;
   wire_fence_route_t wire_route = parity           ? WIRE_FENCE_ANTHROPIC_MESSAGES
                                   : responses_wire ? WIRE_FENCE_OPENAI_RESPONSES
                                                    : WIRE_FENCE_OPENAI_CHAT;
   wire_fence_bytes_t wire_body;
   if (wire_fence_select(economizer_active, wire_route, pristine_body, strlen(pristine_body),
                         &wire_snapshot, &wire_body) != 0)
   {
      const char *error = wire_fence_last_error();
      char frame[256];
      snprintf(frame, sizeof(frame),
               "{\"type\":\"error\",\"error\":{\"type\":\"%s\",\"message\":\"%s\"}}",
               wire_fence_error_type(error), error);
      emit(ctx, "error", frame);
      stream_status = wire_fence_error_http_status(error);
      goto cleanup;
   }
   wire_prov_body = (const char *)wire_body.data;
   wire_prov_body_len = wire_body.len;

   /* Policy and Responses providers require a complete owned response before
    * rendering native client SSE. Other providers enter the IR delta relay. */
   if (buffered_replay)
   {
      messages_stream_buffered_replay(url, auth, wire_prov_body, wire_prov_body_len, extra, ag,
                                      driver, model, msg_id, responses_wire, &policy, emit, ctx);
      goto cleanup;
   }

   if (driver_is_anthropic(driver))
   {
      stream_status = messages_stream_native_ir(url, auth, wire_prov_body, wire_prov_body_len,
                                                extra, ag, model, emit, ctx, &stream_bad_frame);
      goto cleanup;
   }

   (void)messages_stream_ir_relay;
   int stream_raw_est = messages_estimate_tokens(&policy);
   {
      int has_cal = 0;
      int cal_est = messages_calibrated_estimate(&policy, ag, &has_cal);
      int max_ctx = messages_raw_context_window(ag);
      int input_max = messages_effective_input_max(ag, max_ctx);
      if (has_cal && input_max > 0 && cal_est > input_max)
      {
         messages_emit_prompt_too_long_sse(emit, ctx, &policy, ag, NULL);
         stream_status = -1;
         goto cleanup;
      }
   }
   stream_status = messages_stream_ir_relay_ex(url, auth, wire_prov_body, wire_prov_body_len, extra,
                                               ag, model, msg_id, emit, ctx, 1, stream_raw_est);
   if (stream_status == 400 || stream_status == 413)
   {
      int cal_est = messages_calibrated_estimate(&policy, ag, NULL);
      int max_ctx = messages_effective_context_window(&policy, ag);
      if (max_ctx > 0 && cal_est >= (max_ctx * 3) / 4)
         messages_emit_prompt_too_long_sse(emit, ctx, &policy, ag, NULL);
      else
      {
         aimee_delta_t error = {
             .type = AIMEE_DELTA_ERROR,
             .error_message =
                 "Provider stream failed canonical admission or has no observed usage"};
         anthropic_stream_state_t state = {0};
         anthropic_delta_emit(&error, &state, msg_id, model, emit, ctx);
      }
      stream_status = -1;
   }
cleanup:
   /* THE STREAMING HALF OF THE SAFETY NET. Bytes are already with the client, so
    * nothing can be restored or resent -- the breaker is all that is left, and
    * tripping it is what stops the next turn rebuilding the same bad payload.
    *
    * Only the payload-class statuses count. 401/403/404/429 are auth, not-found
    * and rate-limit; disabling the lever on those would switch reduction off for
    * ordinary throttling. */
   if (gw_status_is_invalid_request(stream_status) || stream_bad_frame)
      gw_stream_disable(&gwmc, "stream_invalid_request");
   wire_fence_destroy(wire_snapshot);
   gw_mutate_ctx_free(&gwmc);
   free(prov_body);
   aimee_request_free(&policy);
   cJSON_Delete(mutation);
   cJSON_Delete(req);
   return 0;
}

/* --- POST /v1/messages/count_tokens ------------------------------------- */

static int count_tokens(const char *body, char *resp, int cap)
{
   cJSON *req = cJSON_Parse((body && body[0]) ? body : "{}");
   if (!req)
      return write_error(resp, cap, 400, "invalid_request_error", "invalid JSON body", 0);
   if (!cJSON_IsObject(req))
   {
      cJSON_Delete(req);
      return write_error(resp, cap, 400, "invalid_request_error",
                         "request body must be a JSON object", 0);
   }
   cJSON *request_messages = cJSON_GetObjectItemCaseSensitive(req, "messages");
   if (!cJSON_IsArray(request_messages))
   {
      cJSON_Delete(req);
      return write_error(resp, cap, 400, "invalid_request_error",
                         "messages is required and must be an array", 0);
   }
   aimee_request_t policy = {0};
   char error[128];
   if (aimee_frontend_parse_wire(body, body ? strlen(body) : 0, AIMEE_WIRE_ANTHROPIC, &policy,
                                 error, sizeof error) ||
       aimee_ir_request_admit(&policy))
   {
      aimee_request_free(&policy);
      cJSON_Delete(req);
      return write_error(resp, cap, 400, "invalid_request_error", "invalid canonical count request",
                         0);
   }
   const char *model = policy.model ? policy.model : "";

   /* Proxy to Anthropic's real /v1/messages/count_tokens so Claude Code's
    * context-budget math matches api.anthropic.com, not a local estimate — only
    * when the primary speaks the Anthropic API; otherwise fall through to the
    * estimate. */
   {
      agent_t agbuf;
      agent_t *ag = resolve_requested_agent(&agbuf, model) == 0 ? &agbuf : NULL;
      const delegate_driver_t *driver;
      delegate_drivers_init();
      driver = ag ? delegate_driver_get(ag->provider) : NULL;
      if (ag && driver_is_anthropic(driver))
      {
         char url[MAX_ENDPOINT_LEN + 64];
         char ct_url[MAX_ENDPOINT_LEN + 96];
         char auth[MAX_API_KEY_LEN + 32];
         char extra[2048];
         char *response = NULL;
         if (delegate_build_url(driver, ag, url, sizeof(url)) == 0 &&
             agent_resolve_auth_headers(ag, auth, sizeof auth, extra, sizeof extra) == 0)
         {
            int hs;
            snprintf(ct_url, sizeof(ct_url), "%s/count_tokens", url); /* url ends in /messages */
            if (native_beta_url(ct_url, sizeof ct_url, 1) ||
                build_anthropic_parity_headers(extra, sizeof extra, ag))
            {
               aimee_request_free(&policy);
               cJSON_Delete(req);
               return write_error(resp, cap, 400, "invalid_request_error",
                                  "invalid OAuth capability headers", 0);
            }
            char *native = messages_resolve_model(&policy, ag, 1) == 0
                               ? aimee_backend_render_wire(&policy, AIMEE_WIRE_ANTHROPIC)
                               : NULL;
            if (!native)
            {
               aimee_request_free(&policy);
               cJSON_Delete(req);
               return write_error(resp, cap, 400, "invalid_request_error",
                                  "cannot render canonical count request", 0);
            }
            hs = agent_http_post(ct_url, auth, native, &response, ag->timeout_ms,
                                 extra[0] ? extra : NULL);
            free(native);
            if (response && (int)strlen(response) < cap)
            {
               /* Relay upstream status + body verbatim (200 with the real count,
                * or the real error). */
               memcpy(resp, response, strlen(response) + 1);
               free(response);
               aimee_request_free(&policy);
               cJSON_Delete(req);
               return hs;
            }
            free(response); /* unreachable/oversized: fall through to the estimate */
         }
      }
   }

   agent_t cal_ag = {0};
   int have_cal_ag = resolve_requested_agent(&cal_ag, model) == 0;
   int has_cal_samples = 0;
   if (have_cal_ag)
      (void)messages_tokcal_ratio(&cal_ag, &has_cal_samples);
   int n = (have_cal_ag && has_cal_samples) ? messages_calibrated_estimate(&policy, &cal_ag, NULL)
                                            : messages_estimate_tokens(&policy);
   aimee_request_free(&policy);
   if (n < 0)
   {
      cJSON_Delete(req);
      return write_error(resp, cap, 500, "api_error", "cannot estimate canonical request", 0);
   }
   cJSON *out = cJSON_CreateObject();
   int status;

   cJSON_AddNumberToObject(out, "input_tokens", n);
   status = write_json(out, resp, cap);

   cJSON_Delete(out);
   cJSON_Delete(req);
   return status;
}

int anthropic_http_response_retry_after(void)
{
   return g_response_retry_after;
}

/* Capture the inbound anthropic-version / anthropic-beta headers for the parity
 * passthrough, and reset the per-request response Retry-After. Lives here (not in
 * the pure anthropic_ingress translation unit, nor inline in the size-capped
 * server_http.c) because it bridges http_header (server_http.h) and the
 * thread-local stores. Set on every request — empty/0 when absent — so nothing
 * leaks across requests on a reused worker thread. */
void anthropic_http_capture_request_headers(const char *raw_request)
{
   char a_ver[64] = "", a_beta[512] = "";
   g_native_user_agent[0] = g_native_x_app[0] = 0;
   g_native_beta_query = 0;
   if (raw_request)
   {
      http_header(raw_request, "Anthropic-Version", a_ver, sizeof(a_ver));
      http_header(raw_request, "Anthropic-Beta", a_beta, sizeof(a_beta));
   }
   anthropic_ingress_set_request_headers(a_ver, a_beta);
   g_response_retry_after = 0;
}

/* Called only by the authenticated, lifetime-bound native model transport.
 * Ordinary HTTP ingress clears this data and cannot nominate SDK identity. */
int anthropic_http_capture_native_request_headers(const char *headers)
{
   anthropic_http_capture_request_headers(NULL);
   char version[64] = "", beta[512] = "";
   const char *names[] = {"User-Agent", "x-app", "Anthropic-Version", "Anthropic-Beta"};
   char *values[] = {g_native_user_agent, g_native_x_app, version, beta};
   size_t capacities[] = {sizeof g_native_user_agent, sizeof g_native_x_app, sizeof version,
                          sizeof beta};
   unsigned seen = 0;
   for (const char *line = headers ? headers : ""; *line;)
   {
      const char *end = strstr(line, "\r\n");
      if (!end)
         goto refused;
      const char *colon = memchr(line, ':', (size_t)(end - line));
      for (unsigned i = 0; colon && i < sizeof names / sizeof names[0]; i++)
         if ((size_t)(colon - line) == strlen(names[i]) &&
             !strncasecmp(line, names[i], strlen(names[i])))
         {
            const char *value = colon + 1;
            while (value < end && (*value == ' ' || *value == '\t'))
               value++;
            size_t length = (size_t)(end - value);
            if ((seen & (1u << i)) || !length || length >= capacities[i])
               goto refused;
            for (const unsigned char *p = (const unsigned char *)value;
                 p < (const unsigned char *)end; p++)
               if (*p < 32 || *p > 126)
                  goto refused;
            memcpy(values[i], value, length);
            values[i][length] = 0;
            seen |= 1u << i;
         }
      line = end + 2;
   }
   anthropic_ingress_set_request_headers(version, beta);
   return 0;
refused:
   anthropic_http_capture_request_headers(NULL);
   return -1;
}

int anthropic_http_capture_native_request_path(const char *path)
{
   g_native_beta_query = 0;
   if (!path || strchr(path, '#'))
      return -1;
   if (!strcmp(path, "/v1/messages?beta=true") ||
       !strcmp(path, "/v1/messages/count_tokens?beta=true"))
   {
      g_native_beta_query = 1;
      return 0;
   }
   return strchr(path, '?') ? -1 : 0;
}

void anthropic_http_register(void)
{
   server_http_set_messages_handler(messages_buffered);
   server_http_set_messages_stream_handler(messages_stream);
   server_http_set_count_tokens_handler(count_tokens);
}
