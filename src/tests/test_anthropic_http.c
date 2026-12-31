#include "support/ir_response_fixture.h"
/* test_anthropic_http.c: pure tests for file-local Anthropic HTTP ingress
 * helpers. This intentionally includes anthropic_http.c so production helpers
 * can remain private while buffer/parsing behavior stays unit-tested. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../headers/aimee.h"
#include "../headers/agent_config.h"
#include "../headers/agent_exec.h"
#include "../headers/agent_protocol.h"
#include "../headers/provider_cli_adapter.h"
#include "../headers/gemini_headless.h"
#include <aimee/delegates/delegate_driver.h>
#include "../headers/log.h"
#include "../headers/server_http.h"
#include "../headers/request_context.h"
#include "../headers/session_compact.h"
#include "gateway_mutate_wire.h"
#include "../vendor/headers/cJSON.h"

#include "support/native_response_fixture.h"

/* anthropic_http.c's write_error now logs aimee-internal error codes; this
 * minimal link stubs the logger like the other production deps below. */

/* write_error's route-unresolved branch reads the per-turn auth-error channel;
 * stub returns "no explicit reason" for this minimal link. */
const char *agent_request_auth_error(void)
{
   return NULL;
}

#define PASS(name) printf("  PASS: %s\n", (name))

static const delegate_driver_t *g_driver;
static char g_last_url[2048];
static char *g_last_body;
static char *g_last_extra; /* upstream extra-header block from the last post */
static int g_stream_status = 200;
static const char *g_stream_payload;
static int g_provider_active, g_provider_emits;
static const char *g_response_body = NULL;
static int g_response_status = 200;
static int g_proof_gated = 0;
static int g_mutation_mode, g_post_count, g_reject_first, g_policy_calls, g_router_calls;
static char *g_first_body;
static int g_receipt_refuse, g_receipt_calls;
static int g_header_refuse;
int agent_claude_oauth_headers(const agent_t *agent, char *headers, size_t capacity)
{
   if (g_header_refuse)
   {
      snprintf(headers, capacity, "Authorization: synthetic_header_refusal_canary");
      return -1;
   }
   return agent && !strcmp(agent->auth_type, "claude-oauth") ? -1 : 0;
}
static int g_audit_calls;
static char g_audit_kind[24];
int ingress_preinject_revalidate_sources(void)
{
   return 0;
}
int ingress_preinject_prepare_attempt(const void *body, size_t length, const char *route,
                                      const char *provider, const char *model, char attempt[33])
{
   if (!g_receipt_refuse)
   {
      attempt[0] = '\0';
      return 0;
   }
   g_receipt_calls++;
   attempt[0] = '\0';
   assert(request_context_refuse_assembly("unavailable") == 0);
   return -1;
}

static char g_requested_agent[128];
static char g_agent_auth_type[32];
static char g_agent_backend[32];
static char g_agent_cli_kind[32];
static int g_gemini_headless_calls;
static int g_gemini_headless_fail;
static int g_agent_context_window;

int gemini_headless_run(const provider_cli_cfg_t *cfg, agent_result_t *out)
{
   g_gemini_headless_calls++;
   memset(out, 0, sizeof(*out));
   if (g_gemini_headless_fail)
   {
      snprintf(out->error, sizeof(out->error),
               "gemini-oauth credential not found in Vault (run `aimee agent setup gemini-oauth`)");
      return -1;
   }
   assert(cfg && cfg->agent && cfg->canonical_request);
   out->canonical_response.role = strdup("assistant");
   out->canonical_response.model = strdup(cfg->agent->model);
   out->canonical_response.stop_reason = AIMEE_STOP_END_TURN;
   out->canonical_response.usage_in = 100;
   out->canonical_response.usage_cache_read = 88;
   out->canonical_response.usage_out = 3;
   aimee_block_t *blk = calloc(1, sizeof(*blk));
   assert(blk);
   blk->type = AIMEE_BLK_TEXT;
   blk->text = strdup("OK");
   out->canonical_response.content = blk;
   out->canonical_response.n_content = 1;
   out->turns = 1;
   out->success = 1;
   return 0;
}

int gemini_headless_run_stream(const provider_cli_cfg_t *cfg,
                               const gemini_headless_stream_cb_t *stream, agent_result_t *out)
{
   int rc = gemini_headless_run(cfg, out);
   if (rc != 0 || !stream)
      return rc;
   if (stream->on_thinking)
      stream->on_thinking("planning", stream->ctx);
   if (stream->on_tool)
   {
      gemini_headless_tool_event_t ev = {.step_index = 2,
                                         .call_id = "agy_step_2",
                                         .server_label = "host",
                                         .tool_name = "host_exec",
                                         .arguments_json = "{\"command\":\"echo hi\"}"};
      stream->on_tool(&ev, stream->ctx);
      ev.is_done = 1;
      ev.output = "hi\n";
      stream->on_tool(&ev, stream->ctx);
   }
   if (stream->on_text)
      stream->on_text("OK", stream->ctx);
   return 0;
}

static void reset_capture(void)
{
   free(g_last_body);
   g_last_body = NULL;
   free(g_first_body);
   g_first_body = NULL;
   g_mutation_mode = g_post_count = g_reject_first = g_policy_calls = g_router_calls = 0;
   free(g_last_extra);
   g_last_extra = NULL;
   g_stream_status = 200;
   g_stream_payload = NULL;
   g_response_body = NULL;
   g_response_status = 200;
   g_proof_gated = 0;
   g_requested_agent[0] = '\0';
   g_agent_auth_type[0] = '\0';
   g_agent_backend[0] = '\0';
   g_agent_cli_kind[0] = '\0';
   g_gemini_headless_calls = 0;
   g_gemini_headless_fail = 0;
   g_agent_context_window = 0;
   g_audit_calls = 0;
   g_audit_kind[0] = 0;
}

int agent_load_config(agent_config_t *cfg)
{
   memset(cfg, 0, sizeof(*cfg));
   cfg->agent_count = 1;
   snprintf(cfg->agents[0].name, sizeof(cfg->agents[0].name), "primary");
   snprintf(cfg->agents[0].provider, sizeof(cfg->agents[0].provider), "%s",
            g_driver && g_driver->name ? g_driver->name : "anthropic");
   snprintf(cfg->agents[0].model, sizeof(cfg->agents[0].model), "configured-claude");
   if (g_agent_auth_type[0])
      snprintf(cfg->agents[0].auth_type, sizeof(cfg->agents[0].auth_type), "%s", g_agent_auth_type);
   if (g_agent_backend[0])
      snprintf(cfg->agents[0].backend, sizeof(cfg->agents[0].backend), "%s", g_agent_backend);
   if (g_agent_cli_kind[0])
      snprintf(cfg->agents[0].cli_kind, sizeof(cfg->agents[0].cli_kind), "%s", g_agent_cli_kind);
   cfg->agents[0].middleware.context_window = g_agent_context_window;
   cfg->agents[0].timeout_ms = 1;
   return 0;
}

agent_t *agent_find(agent_config_t *cfg, const char *name)
{
   (void)name;
   return cfg && cfg->agent_count ? &cfg->agents[0] : NULL;
}

agent_t *agent_default_primary(agent_config_t *cfg)
{
   return cfg && cfg->agent_count ? &cfg->agents[0] : NULL;
}

/* Registry accessors (see agent_config.h): the production ones read a cached
 * registry in place; here they answer from this file's stubbed loader so the
 * test's fixture still decides the outcome. */
int agent_registry_find(const char *name, agent_t *out)
{
   agent_config_t cfg;
   if (!name || !out || agent_load_config(&cfg) != 0)
      return -1;
   agent_t *found = agent_find(&cfg, name);
   if (!found)
      return -1;
   *out = *found;
   return 0;
}

int agent_registry_default_primary(agent_t *out)
{
   agent_config_t cfg;
   if (!out || agent_load_config(&cfg) != 0)
      return -1;
   agent_t *found = agent_default_primary(&cfg);
   if (!found)
      return -1;
   *out = *found;
   return 0;
}

int agent_registry_resolve_ingress_model(const char *model, agent_t *out)
{
   snprintf(g_requested_agent, sizeof(g_requested_agent), "%s", model ? model : "");
   if (model && strcmp(model, "missing") == 0)
      return -1;
   if (model && model[0] && strcmp(model, "aimee") != 0)
      return agent_registry_find(model, out);
   return agent_registry_default_primary(out);
}

void delegate_drivers_init(void)
{
}

const delegate_driver_t *delegate_driver_get(const char *provider)
{
   (void)provider;
   return g_driver;
}

void delegate_get_caps(const delegate_driver_t *driver, const agent_t *agent, driver_caps_t *caps)
{
   memset(caps, 0, sizeof(*caps));
   if (driver && driver->get_caps)
   {
      driver->get_caps(agent, caps);
      return;
   }
   caps->capability_flags = DRIVER_CAP_TOOL_CALLS | DRIVER_CAP_STREAMING;
   caps->context_limit = DRIVER_CTX_LARGE;
}

int delegate_build_url(const delegate_driver_t *driver, const agent_t *agent, char *url,
                       size_t url_len)
{
   (void)driver;
   (void)agent;
   if (g_driver && g_driver->name && strcmp(g_driver->name, "chatgpt") == 0)
      snprintf(url, url_len, "https://example.invalid/v1/responses");
   else
      snprintf(url, url_len, "https://example.invalid/v1/messages");
   return 0;
}

int agent_resolve_auth_headers(const agent_t *agent, char *buf, size_t buf_len, char *headers,
                               size_t headers_capacity)
{
   (void)agent;
   if (headers_capacity)
      headers[0] = 0;
   snprintf(buf, buf_len, "Bearer test");
   return 0;
}

/* Stub: the ingress passes the incoming request's max_tokens through this
 * resolver; an explicit value wins, otherwise a model-derived ceiling applies. */
int agent_request_max_tokens(const agent_t *agent, int requested)
{
   (void)agent;
   return requested > 0 ? requested : 8192;
}

int agent_http_post(const char *url, const char *auth_header, const char *body, char **response_buf,
                    int timeout_ms, const char *extra_headers)
{
   snprintf(g_last_url, sizeof g_last_url, "%s", url);
   (void)auth_header;
   (void)timeout_ms;
   free(g_last_body);
   g_last_body = strdup(body ? body : "");
   assert(g_last_body != NULL);
   free(g_last_extra);
   g_last_extra = strdup(extra_headers ? extra_headers : "");
   *response_buf = g_response_body ? strdup(g_response_body)
                                   : native_response_fixture(g_driver ? g_driver->name : NULL, "ok",
                                                             NULL, NULL);
   g_post_count++;
   if (g_reject_first && g_post_count == 1)
   {
      g_first_body = strdup(body);
      assert(g_first_body);
      return 400;
   }
   return g_response_status;
}

int agent_http_post_stream(const char *url, const char *auth_header, const char *body,
                           agent_http_stream_cb callback, void *userdata, int timeout_ms,
                           const char *extra_headers)
{
   snprintf(g_last_url, sizeof g_last_url, "%s", url);
   (void)auth_header;
   (void)timeout_ms;
   (void)extra_headers;
   free(g_last_body);
   g_last_body = strdup(body ? body : "");
   assert(g_last_body != NULL);
   g_provider_active = 1;
   int failed = g_stream_payload && callback &&
                callback(g_stream_payload, strlen(g_stream_payload), userdata) != 0;
   g_provider_active = 0;
   if (failed)
      return -1;
   return g_stream_status;
}

int session_compact_estimate_tokens(cJSON *messages)
{
   return messages ? cJSON_GetArraySize(messages) : 0;
}

int session_compact_pressure(int prompt_tokens, int completion_tokens, int context_window,
                             const session_compact_config_t *cfg)
{
   (void)cfg;
   if (context_window <= 0)
      return SESSION_PRESSURE_OK;
   return ((long long)(prompt_tokens + completion_tokens) * 100 / context_window) >= 80
              ? SESSION_PRESSURE_COMPACT
              : SESSION_PRESSURE_OK;
}

int session_compact(cJSON *messages, const session_compact_config_t *cfg,
                    session_compact_result_t *out)
{
   (void)cfg;
   if (!cJSON_IsArray(messages))
      return -1;
   int before = cJSON_GetArraySize(messages);
   if (before < 6)
      return 0;
   while (cJSON_GetArraySize(messages) > 4)
      cJSON_DeleteItemFromArray(messages, 0);
   if (out)
   {
      memset(out, 0, sizeof(*out));
      out->compacted = 1;
      out->messages_before = before;
      out->messages_after = cJSON_GetArraySize(messages);
      out->messages_removed = before - out->messages_after;
   }
   return 0;
}

void server_http_set_messages_handler(server_http_completion_fn fn)
{
   (void)fn;
}
void server_http_set_messages_stream_handler(server_http_responses_stream_fn fn)
{
   (void)fn;
}
void server_http_set_count_tokens_handler(server_http_completion_fn fn)
{
   (void)fn;
}

/* The ingress cost write is exercised by test_token_audit via the shared helper;
 * here we only validate the SSE usage tap, so no-op stubs suffice. */
void agent_record_token_audit(const agent_result_t *result, const char *role, const char *source)
{
   (void)result;
   (void)role;
   (void)source;
}
void agent_record_token_audit_kind(const agent_result_t *result, const char *role,
                                   const char *source, const char *usage_kind)
{
   (void)result;
   (void)role;
   (void)source;
   (void)usage_kind;
}
void agent_ingress_record_cost(const char *agent_name, const char *agent_model,
                               const char *requested_model, const char *stop_reason,
                               int prompt_tokens, int completion_tokens, int cache_write_tokens,
                               int cache_read_tokens, const char *source, const char *kind)
{
   (void)agent_name;
   (void)agent_model;
   (void)requested_model;
   (void)stop_reason;
   (void)prompt_tokens;
   (void)completion_tokens;
   (void)cache_write_tokens;
   (void)cache_read_tokens;
   (void)source;
   snprintf(g_audit_kind, sizeof g_audit_kind, "%s", kind ? kind : "realized");
   g_audit_calls++;
}
/* Enable accounting in this unit so the tap/record path is exercised. */
int agent_ingress_accounting_enabled(void)
{
   return 1;
}

/* Pre-injection build returns the per-test envelope
 * (default NULL = no-op, so the passthrough/shape tests are unaffected).
 * The injection-coverage test sets g_stub_preinject_env. */
static char *g_stub_preinject_env = NULL;
char *ingress_preinject_build(const char *query, int request_disabled)
{
   (void)query;
   (void)request_disabled;
   return g_stub_preinject_env ? strdup(g_stub_preinject_env) : NULL;
}
/* Link-only: the OpenAI branch of the shared gw_stage_memory references this, but
 * these /v1/messages whitebox tests only exercise the Anthropic branch. */
char *ingress_preinject_apply(const char *instructions, const char *envelope)
{
   (void)instructions;
   return envelope ? strdup(envelope) : NULL;
}
/* Mirror the configured economizer mode for these assertions. */
int econ_mode_current(void)
{
   return g_proof_gated ? ECON_MODE_SAFE : ECON_MODE_OFF;
}

/* HTTP-layer stub: agent_http_last_retry_after has no upstream socket here, so 0
 * (no Retry-After) suffices. */
int agent_http_last_retry_after(void)
{
   return 0;
}
/* Gateway policy is no-op in these whitebox shape tests (its own behavior is
 * covered by test_gateway_policy); keeps the request shape unaltered. */
int gateway_policy_apply_ir(aimee_request_t *request)
{
   assert(!aimee_ir_request_admit(request));
   g_policy_calls++;
   return 0;
}
int config_gateway_pin_model(void)
{
   return 0;
}
/* P2c streaming branch gate: off by default in these whitebox shape tests
 * (the real predicate is exercised by test_anthropic_http-p2c). */
int gateway_prevent_subagents_enabled(void)
{
   return 0;
}
void router_advise_ir(const aimee_request_t *request)
{
   assert(!aimee_ir_request_admit(request));
   g_router_calls++;
}
int gw_mutate_upstream_ok(int native)
{
   (void)native;
   return g_mutation_mode != 0;
}
void gw_mutate_ctx_free(gw_mutate_ctx_t *context)
{
   cJSON_Delete(context->original);
   context->original = NULL;
}
void gw_buffered_mutate(cJSON *container, const char *key, const char *model, const char *system,
                        const char *session, const char *bearer, const char *principal,
                        gw_mutate_ctx_t *context)
{
   (void)model;
   (void)system;
   (void)session;
   (void)bearer;
   (void)principal;
   cJSON *history = cJSON_GetObjectItemCaseSensitive(container, key);
   assert(cJSON_GetArraySize(history) == 3);
   for (const cJSON *message = history->child; message; message = message->next)
      assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(message, "blocks")) &&
             !cJSON_GetObjectItemCaseSensitive(message, "content"));
   context->original = cJSON_DetachItemFromObjectCaseSensitive(container, key);
   cJSON *reduced = cJSON_Parse(
       g_mutation_mode == 2
           ? "[{\"role\":\"user\",\"content\":\"invalid native bypass\"}]"
           : "[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"reduced\"}]}]");
   assert(reduced && cJSON_AddItemToObject(container, key, reduced));
   context->mutated = 1;
}
gw_post_action_t gw_buffered_after_status(cJSON *container, const char *key, int status,
                                          gw_mutate_ctx_t *context)
{
   if (!context->mutated || status != 400)
      return GW_POST_NONE;
   cJSON_DeleteItemFromObjectCaseSensitive(container, key);
   assert(cJSON_AddItemToObject(container, key, context->original));
   context->original = NULL;
   context->mutated = 0;
   return GW_POST_RESEND;
}

#include "../server/providers/anthropic_http.c"

/* Sized for the longest relayed sequence a test drives (a full thinking turn is
 * message_start + two content blocks + message_delta/stop = 10 events). */
#define EMIT_CAP_MAX 96

typedef struct
{
   char events[EMIT_CAP_MAX][64];
   char data[EMIT_CAP_MAX][8192];
   int count;
} emit_capture_t;

static cJSON *parse(const char *json)
{
   cJSON *j = cJSON_Parse(json);
   assert(j != NULL);
   return j;
}

static const cJSON *obj(const cJSON *parent, const char *key)
{
   const cJSON *v = cJSON_GetObjectItemCaseSensitive((cJSON *)parent, key);
   assert(v != NULL);
   return v;
}

static void system_prompt_driver_caps(const agent_t *agent, driver_caps_t *caps)
{
   (void)agent;
   caps->capability_flags = DRIVER_CAP_STREAMING | DRIVER_CAP_SYSTEM_MSG;
   caps->context_limit = DRIVER_CTX_HUGE;
}

static void cap_emit(void *ctx, const char *event, const char *data_json)
{
   g_provider_emits += g_provider_active;
   emit_capture_t *cap = (emit_capture_t *)ctx;
   assert(cap->count < EMIT_CAP_MAX);
   snprintf(cap->events[cap->count], sizeof(cap->events[cap->count]), "%s", event);
   snprintf(cap->data[cap->count], sizeof(cap->data[cap->count]), "%s", data_json);
   cap->count++;
}

static void test_unknown_usage_has_no_anthropic_success_projection(void)
{
   aimee_response_t response = {0};
   assert(!fixture_ir_response_from_text(&response, "Canonical answer", "fixture"));
   response.usage_unobserved = 1;
   emit_capture_t cap = {0};
   assert(messages_emit_response(&response, "unknown", "fixture", cap_emit, &cap) < 0);
   assert(cap.count == 0); /* No numeric-zero start or terminal can escape. */
   response.usage_unobserved = 0;
   assert(!messages_emit_response(&response, "zero", "fixture", cap_emit, &cap));
   assert(cap.count > 0 && !strcmp(cap.events[cap.count - 1], "message_stop"));
   aimee_response_free(&response);
   const delegate_driver_t openai = {.name = "openai"};
   const char *request = "{\"model\":\"ignored\",\"max_tokens\":64,\"messages\":[{\"role\":"
                         "\"user\",\"content\":\"hi\"}]}";
   for (int known = 0; known <= 1; known++)
   {
      reset_capture();
      g_driver = &openai;
      g_response_body =
          known ? "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"role\":\"assistant\","
                  "\"content\":\"ok\"}}],\"usage\":{\"prompt_tokens\":0,\"completion_tokens\":0}}"
                : "{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"role\":\"assistant\","
                  "\"content\":\"ok\"}}]}";
      char output[4096];
      int status = messages_buffered(request, output, sizeof output);
      assert((status == 200) == known);
      assert(g_audit_calls == 1 && !strcmp(g_audit_kind, known ? "realized" : "unobserved"));
      memset(&cap, 0, sizeof cap);
      g_audit_calls = 0;
      agent_t agent = {0};
      messages_stream_buffered_replay("fixture", "", "{}", 2, "", &agent, &openai, "model",
                                      "buffered-usage", 0, NULL, cap_emit, &cap);
      assert(g_audit_calls == 1 && !strcmp(g_audit_kind, known ? "realized" : "unobserved"));
      assert(cap.count > 0 && !strcmp(cap.events[cap.count - 1], known ? "message_stop" : "error"));
      memset(&cap, 0, sizeof cap);
      g_audit_calls = 0;
      g_stream_payload = known ? "data: "
                                 "{\"choices\":[{\"delta\":{\"content\":\"ok\"},\"finish_reason\":"
                                 "\"stop\"}]}\n\ndata: "
                                 "{\"choices\":[],\"usage\":{\"prompt_tokens\":0,\"completion_"
                                 "tokens\":0}}\n\ndata: [DONE]\n\n"
                               : "data: "
                                 "{\"choices\":[{\"delta\":{\"content\":\"ok\"},\"finish_reason\":"
                                 "\"stop\"}]}\n\ndata: [DONE]\n\n";
      assert(!messages_stream(request, cap_emit, &cap));
      assert(g_audit_calls == 1 && !strcmp(g_audit_kind, known ? "realized" : "unobserved"));
      int stopped = 0, errors = 0;
      for (int i = 0; i < cap.count; i++)
      {
         stopped += !strcmp(cap.events[i], "message_stop");
         errors += !strcmp(cap.events[i], "error");
      }
      assert(stopped == known && (known || errors));
      assert(known || (cap.count >= 1 && !strcmp(cap.events[cap.count - 1], "error")));
      if (known)
         assert(strstr(cap.data[0], "\"input_tokens\":0"));
   }
   const delegate_driver_t anthropic = {.name = "anthropic"};
   for (int known = 0; known <= 1; known++)
   {
      reset_capture();
      g_driver = &anthropic;
      memset(&cap, 0, sizeof cap);
      g_stream_payload =
          known ? "event: message_start\ndata: "
                  "{\"message\":{\"id\":\"usage-zero\",\"role\":\"assistant\",\"usage\":{\"input_"
                  "tokens\":0,\"output_tokens\":0}}}\n\nevent: message_delta\ndata: "
                  "{\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":0}}"
                  "\n\nevent: message_stop\ndata: {}\n\n"
                : "event: message_start\ndata: "
                  "{\"message\":{\"id\":\"usage-unknown\",\"role\":\"assistant\"}}\n\nevent: "
                  "message_delta\ndata: {\"delta\":{\"stop_reason\":\"end_turn\"}}\n\nevent: "
                  "message_stop\ndata: {}\n\n";
      assert(!messages_stream(request, cap_emit, &cap));
      assert(g_audit_calls == 1 && !strcmp(g_audit_kind, known ? "realized" : "unobserved"));
      int stopped = 0, errors = 0;
      for (int i = 0; i < cap.count; i++)
      {
         stopped += !strcmp(cap.events[i], "message_stop");
         errors += !strcmp(cap.events[i], "error");
      }
      assert(stopped == known && (known || errors));
      assert(known || (cap.count >= 1 && !strcmp(cap.events[cap.count - 1], "error")));
      if (known)
         assert(strstr(cap.data[0], "\"input_tokens\":0"));
   }
   reset_capture();
   g_driver = NULL;
   PASS("unknown usage cannot become Anthropic success or realized zero cost");
}

static void test_native_opening_usage_requires_observed_pair(void)
{
   const char *usage[] = {"",
                          ",\"usage\":null",
                          ",\"usage\":{}",
                          ",\"usage\":{\"input_tokens\":0}",
                          ",\"usage\":{\"output_tokens\":0}",
                          ",\"usage\":{\"input_tokens\":null,\"output_tokens\":0}",
                          ",\"usage\":{\"input_tokens\":20,\"output_tokens\":3,\"cache_read_input_"
                          "tokens\":7,\"cache_creation_input_tokens\":5}",
                          ",\"usage\":{\"input_tokens\":0,\"output_tokens\":0}"};
   for (size_t i = 0; i < sizeof usage / sizeof *usage; i++)
   {
      emit_capture_t cap = {0};
      native_ir_stream_ctx_t stream = {.emit = cap_emit, .emit_ctx = &cap, .model = "model"};
      anthropic_backend_stream_state_init(&stream.backend);
      sse_parser_init(&stream.parser);
      char frame[512];
      snprintf(frame, sizeof frame,
               "event: message_start\ndata: "
               "{\"message\":{\"id\":\"native-start\",\"role\":\"assistant\"%s}}\n\n",
               usage[i]);
      int rc = native_ir_chunk_cb(frame, strlen(frame), &stream);
      assert((rc == 0) == (i >= 6));
      assert(cap.count == (i >= 6));
      if (i == 6)
         assert(strstr(cap.data[0], "\"input_tokens\":20") &&
                strstr(cap.data[0], "\"output_tokens\":3") &&
                strstr(cap.data[0], "\"cache_read_input_tokens\":7") &&
                strstr(cap.data[0], "\"cache_creation_input_tokens\":5"));
      if (i == 7)
         assert(strstr(cap.data[0], "\"input_tokens\":0"));
      /* Native admission counts only final output observation at message_delta. */
      assert(!(stream.backend.usage_fields & 2));
      sse_parser_free(&stream.parser);
      free(stream.data);
      free(stream.message_id);
      aimee_ir_response_builder_free(&stream.assembled);
   }
   PASS("native initial usage requires actual pair before incremental first frame");
}

static void test_chat_assembly_retains_tools_reasoning_and_usage(void)
{
   const char *frames =
       "data: {\"choices\":[{\"delta\":{\"role\":\"assistant\",\"reasoning_content\":\"private "
       "thought\"}}]}\n\n"
       "data: "
       "{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"original-call-id\","
       "\"function\":{\"name\":\"read_file\",\"arguments\":\"{\\\"path\\\":\\\"source.c\\\"}\"}}]},"
       "\"finish_reason\":\"tool_calls\"}]}\n\n"
       "data: "
       "{\"choices\":[],\"usage\":{\"prompt_tokens\":20,\"completion_tokens\":6,\"prompt_tokens_"
       "details\":{\"cached_tokens\":7},\"completion_tokens_details\":{\"reasoning_tokens\":4}}}"
       "\n\n"
       "data: [DONE]\n\n";
   prov_stream_ctx_t stream = {.msg_id = "source"};
   sse_parser_init(&stream.parser);
   openai_stream_state_init(&stream.ir_ost);
   assert(!prov_chunk_cb(frames, strlen(frames), &stream));
   const aimee_response_t *response = &stream.assembled.response;
   assert(stream.assembled.complete && !response->usage_unobserved);
   assert(response->usage_in == 20 && response->usage_out == 6 && response->usage_cache_read == 7 &&
          response->usage_reasoning == 4);
   assert(response->n_content == 2 && response->content[0].type == AIMEE_BLK_THINKING &&
          !strcmp(response->content[0].text, "private thought"));
   const aimee_block_t *tool = &response->content[1];
   assert(tool->type == AIMEE_BLK_TOOL_USE && !strcmp(tool->tool_id, "original-call-id") &&
          !strcmp(tool->tool_name, "read_file") &&
          !strcmp(cJSON_GetStringValue(obj(tool->tool_input, "path")), "source.c"));
   emit_capture_t cap = {0};
   assert(!messages_emit_response(response, "source", "model", cap_emit, &cap));
   int saw_tool = 0, saw_args = 0;
   for (int i = 0; i < cap.count; i++)
   {
      saw_tool |= strstr(cap.data[i], "original-call-id") != NULL;
      saw_args |= strstr(cap.data[i], "source.c") != NULL;
   }
   assert(saw_tool && saw_args && !strcmp(cap.events[cap.count - 1], "message_stop"));
   sse_parser_free(&stream.parser);
   aimee_ir_response_builder_free(&stream.assembled);
   PASS("canonical Chat assembly retains full tool arguments, reasoning and observed cache usage");
}

static void test_explicit_unknown_model_is_rejected(void)
{
   const char *request =
       "{\"model\":\"missing\",\"max_tokens\":16,\"messages\":[{\"role\":\"user\","
       "\"content\":\"hello\"}]}";
   char resp[1024];
   emit_capture_t cap;

   reset_capture();
   assert(messages_buffered(request, resp, sizeof(resp)) == 404);
   assert(strstr(resp, "not_found_error") != NULL);
   assert(strcmp(g_requested_agent, "missing") == 0);

   memset(&cap, 0, sizeof(cap));
   assert(messages_stream(request, cap_emit, &cap) == 0);
   assert(cap.count == 1);
   assert(strcmp(cap.events[0], "error") == 0);
   assert(strstr(cap.data[0], "not_found_error") != NULL);
   assert(strcmp(g_requested_agent, "missing") == 0);
   reset_capture();
   PASS("explicit_unknown_model_is_rejected");
}

static const char *native_empty_stream =
    "event: message_start\ndata: "
    "{\"type\":\"message_start\",\"message\":{\"id\":\"native-id\",\"role\":\"assistant\","
    "\"usage\":{\"input_tokens\":0,\"output_tokens\":0}}}\n\n"
    "event: message_delta\ndata: "
    "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_"
    "tokens\":0}}\n\n"
    "event: message_stop\ndata: {\"type\":\"message_stop\"}\n\n";

static const char *native_stream_request =
    "{\"model\":\"m\",\"messages\":[{\"role\":\"user\",\"content\":\"q\"}]}";
static int stream_sink_calls, stream_sink_fail_at;
static int stream_sink(const aimee_session_event_t *event, void *context)
{
   (void)context;
   assert((event->kind == AIMEE_SESSION_DELTA && event->delta) ||
          (event->kind == AIMEE_SESSION_MESSAGE && event->message));
   if (event->kind == AIMEE_SESSION_MESSAGE)
   {
      assert(event->message->n_blocks == 3);
      assert(event->message->blocks[0].thinking_binding);
      assert(event->message->blocks[1].thinking_binding);
   }
   assert(event->message_id && event->message_id[0]);
   cJSON *wire = aimee_ir_session_event_json(event);
   assert(wire);
   cJSON_Delete(wire);
   stream_sink_calls++;
   return stream_sink_fail_at && stream_sink_calls >= stream_sink_fail_at ? -1 : 0;
}

static void test_native_ir_fragmentation_and_persistence(void)
{
   const char *frames =
       "event: message_start\r\ndata: "
       "{\"message\":{\"id\":\"opaque-id\",\"role\":\"assistant\",\"usage\":{\"input_tokens\":120,"
       "\"output_tokens\":3,"
       "\"cache_creation_input_tokens\":30,\"cache_read_input_tokens\":10}}}\r\n\r\n"
       "event: content_block_start\ndata: "
       "{\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"initial\"}}\n\n"
       "event: content_block_delta\ndata: "
       "{\"index\":0,\"delta\":{\"type\":\"signature_delta\",\"signature\":\"opaque-signature\"}}"
       "\n\n"
       "event: content_block_stop\ndata: {\"index\":0}\n\n"
       "event: content_block_start\ndata: "
       "{\"index\":1,\"content_block\":{\"type\":\"redacted_thinking\",\"data\":\"opaque-"
       "redaction\"}}\n\n"
       "event: content_block_stop\ndata: {\"index\":1}\n\n"
       "event: content_block_start\ndata: "
       "{\"index\":2,\"content_block\":{\"type\":\"tool_use\",\"id\":\"full-tool-id\",\"name\":"
       "\"Read\",\"input\":{}}}\n\n"
       "event: content_block_delta\ndata: "
       "{\"index\":2,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"path\\\":"
       "\\\"a\\\"}\"}}\n\n"
       "event: content_block_stop\ndata: {\"index\":2}\n\n"
       "event: message_delta\ndata: "
       "{\"delta\":{\"stop_reason\":\"tool_use\"},\"usage\":{\"output_tokens\":55}}\n\n"
       "event: message_stop\ndata: {}\n\n";
   for (size_t step = 1; step <= 61; step += 15)
   {
      emit_capture_t cap = {0};
      native_ir_stream_ctx_t stream = {.emit = cap_emit, .emit_ctx = &cap, .model = "model"};
      assert(!aimee_anthropic_replay_prepare(native_stream_request, strlen(native_stream_request),
                                             &stream.replay));
      stream_sink_calls = stream_sink_fail_at = 0;
      aimee_ir_session_set_sink(stream_sink, NULL);
      size_t length = strlen(frames);
      for (size_t at = 0; at < length; at += step)
         assert(native_ir_chunk_cb(frames + at, length - at < step ? length - at : step, &stream) ==
                0);
      assert(stream.backend.terminal_emitted && !stream.failed);
      assert(stream.backend.pending_usage_in == 120 && stream.backend.pending_usage_out == 55);
      assert(stream.backend.pending_cache_write == 30 && stream.backend.pending_cache_read == 10);
      assert(stream_sink_calls == 11 && cap.count == 11);
      assert(strstr(cap.data[0], "opaque-id"));
      assert(strstr(cap.data[1], "initial"));
      assert(strstr(cap.data[2], "opaque-signature"));
      assert(strstr(cap.data[4], "opaque-redaction"));
      assert(!strcmp(cap.events[cap.count - 1], "message_stop"));
      aimee_ir_session_set_sink(NULL, NULL);
      aimee_ir_response_builder_free(&stream.assembled);
      free(stream.data);
      free(stream.message_id);
      sse_parser_free(&stream.parser);
   }
   /* A rejected durable append prevents that delta and all later client output. */
   emit_capture_t cap = {0};
   native_ir_stream_ctx_t stream = {.emit = cap_emit, .emit_ctx = &cap};
   stream_sink_calls = 0;
   stream_sink_fail_at = 2;
   aimee_ir_session_set_sink(stream_sink, NULL);
   assert(native_ir_chunk_cb(frames, strlen(frames), &stream) < 0);
   assert(cap.count == 1 && stream.failed && aimee_ir_session_capture_failed());
   aimee_ir_session_set_sink(NULL, NULL);
   stream_sink_fail_at = 0;
   aimee_ir_response_builder_free(&stream.assembled);
   free(stream.data);
   free(stream.message_id);
   sse_parser_free(&stream.parser);
   PASS("native IR fragmentation preserves signed state and persists before rendering");
}

static int preframe_error_sink(const aimee_session_event_t *event, void *context)
{
   int *count = context;
   assert(event->kind == AIMEE_SESSION_DELTA && event->delta &&
          event->delta->type == AIMEE_DELTA_ERROR);
   assert(!strcmp(event->message_id, "native")); /* host correlation, no provider message */
   assert(!strcmp(event->delta->error_message,
                  "Provider stream failed canonical admission or ended before completion"));
   (*count)++;
   return 0;
}
static void test_native_ir_preframe_transport_error(void)
{
   reset_capture();
   g_stream_status = 503;
   g_stream_payload = NULL;
   emit_capture_t cap = {0};
   agent_t agent = {0};
   int diagnostics = 0;
   aimee_ir_session_set_sink(preframe_error_sink, &diagnostics);
   assert(messages_stream_native_ir("fixture", "", native_stream_request,
                                    strlen(native_stream_request), "", &agent, "model", cap_emit,
                                    &cap, NULL) < 0);
   aimee_ir_session_set_sink(NULL, NULL);
   assert(diagnostics == 1 && cap.count == 1 && !strcmp(cap.events[0], "error"));
   reset_capture();
   PASS("pre-frame transport failure emits only its typed error diagnostic");
}

static void test_native_ir_refuses_incomplete_and_invalid_streams(void)
{
   const char *bad[] = {
       "event: message_stop\ndata: {}\n\n",
       "event: content_block_start\ndata: {\"index\":0,\"content_block\":{\"type\":\"text\"}}\n\n",
       "event: message_start\ndata: "
       "{\"message\":{\"role\":\"assistant\",\"usage\":{\"input_tokens\":0,\"output_tokens\":0}}}"
       "\n\n",
       "event: message_start\ndata: "
       "{\"message\":{\"role\":\"assistant\",\"usage\":{\"input_tokens\":1e300}}}\n\n",
       "event: message_start\ndata: {\"message\":{\"role\":\"assistant\"}}\n\nevent: "
       "content_block_start\ndata: "
       "{\"index\":0,\"content_block\":{\"type\":\"future-content\"}}\n\n",
       "event: message_start\ndata: {\"message\":{\"role\":\"assistant\"}}\n\nevent: "
       "content_block_start\ndata: {\"index\":0,\"content_block\":{\"type\":\"text\"}}\n\nevent: "
       "message_delta\ndata: "
       "{\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":0}}\n\n",
       "event: message_start\ndata: {\"message\":{\"role\":\"assistant\"}} trailing\n\n",
   };
   agent_t agent = {0};
   for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
   {
      emit_capture_t cap = {0};
      reset_capture();
      g_stream_payload = bad[i];
      assert(messages_stream_native_ir("fixture", "", native_stream_request,
                                       strlen(native_stream_request), "", &agent, "model", cap_emit,
                                       &cap, NULL) < 0);
      assert(!strcmp(cap.events[cap.count - 1], "error"));
      for (int j = 0; j < cap.count; j++)
         assert(strcmp(cap.events[j], "message_stop"));
   }
   reset_capture();
   PASS("native IR refuses malformed, unsupported and unfinished streams");
}

static void test_native_response_retains_all_typed_blocks_and_long_tools(void)
{
   const delegate_driver_t driver = {
       .name = "anthropic",
   };
   reset_capture();
   g_driver = &driver;
   cJSON *native = cJSON_Parse("{\"role\":\"assistant\",\"stop_reason\":\"tool_use\","
                               "\"content\":[{\"type\":\"thinking\",\"thinking\":\"private "
                               "reasoning\",\"signature\":\"signed-state\"},"
                               "{\"type\":\"redacted_thinking\",\"data\":\"opaque-state\"},"
                               "{\"type\":\"text\",\"text\":\"visible answer\"},"
                               "{\"type\":\"image\",\"source\":{\"type\":\"url\",\"url\":\"https://"
                               "example.invalid/image.png\"}}],"
                               "\"usage\":{\"input_tokens\":120,\"output_tokens\":7,\"cache_read_"
                               "input_tokens\":20,\"cache_creation_input_tokens\":10}}");
   assert(native);
   cJSON *blocks = cJSON_GetObjectItemCaseSensitive(native, "content");
   char ids[17][512], argument[1024];
   memset(argument, 'x', sizeof argument - 1);
   argument[sizeof argument - 1] = 0;
   for (int i = 0; i < 17; i++)
   {
      memset(ids[i], 'a' + i, sizeof ids[i] - 1);
      ids[i][sizeof ids[i] - 1] = 0;
      cJSON *tool = cJSON_CreateObject();
      cJSON_AddStringToObject(tool, "type", "tool_use");
      cJSON_AddStringToObject(tool, "id", ids[i]);
      cJSON_AddStringToObject(tool, "name", "Read");
      cJSON *input = cJSON_AddObjectToObject(tool, "input");
      cJSON_AddStringToObject(input, "path", argument);
      cJSON_AddItemToArray(blocks, tool);
   }
   char *frame = cJSON_PrintUnformatted(native);
   assert(frame);
   g_response_body = frame;
   char reply[65536];
   assert(messages_buffered("{\"model\":\"ignored\",\"max_tokens\":16,\"messages\":["
                            "{\"role\":\"user\",\"content\":\"hi\"}]}",
                            reply, sizeof reply) == 200);
   cJSON *rendered = parse(reply);
   const cJSON *result = obj(rendered, "content");
   assert(cJSON_Compare(blocks, result, 1));
   assert(cJSON_Compare(obj(native, "usage"), obj(rendered, "usage"), 1));
   cJSON_Delete(rendered);
   emit_capture_t cap = {0};
   agent_t agent;
   int selected = agent_registry_default_primary(&agent);
   assert(!selected);
   messages_stream_buffered_replay("https://example.invalid/v1/messages", "", native_stream_request,
                                   strlen(native_stream_request), "", &agent, &driver,
                                   "client-model", "client-id", 0, NULL, cap_emit, &cap);
   int tools = 0, signatures = 0, redacted = 0, images = 0;
   for (int i = 0; i < cap.count; i++)
   {
      cJSON *event = parse(cap.data[i]);
      if (!strcmp(cap.events[i], "content_block_start"))
      {
         const cJSON *block = obj(event, "content_block");
         const char *kind = cJSON_GetStringValue(obj(block, "type"));
         if (!strcmp(kind, "tool_use"))
         {
            assert(tools < 17 && !strcmp(cJSON_GetStringValue(obj(block, "id")), ids[tools]));
            tools++;
         }
         if (!strcmp(kind, "redacted_thinking"))
            redacted += !strcmp(cJSON_GetStringValue(obj(block, "data")), "opaque-state");
         if (!strcmp(kind, "image"))
            images++;
      }
      if (strstr(cap.data[i], "signed-state"))
         signatures++;
      cJSON_Delete(event);
   }
   assert(tools == 17 && signatures == 1 && redacted == 1 && images == 1);
   assert(!strcmp(cap.events[cap.count - 1], "message_stop"));
   free(frame);
   cJSON_Delete(native);
   reset_capture();
   PASS("typed native response retains 17 long tools, thinking, redaction, media and cache usage");
}

static void test_invalid_native_response_never_uses_legacy_parser(void)
{
   const delegate_driver_t driver = {
       .name = "anthropic",
   };
   const char *frames[] = {
       "{}",
       "{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"forged\"}]}",
       "{\"role\":\"assistant\",\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"forged\","
       "\"content\":\"forged\"}]}",
       "{\"role\":\"assistant\",\"content\":[{\"type\":\"tool_use\",\"id\":\"same\",\"name\":"
       "\"Read\",\"input\":{}},"
       "{\"type\":\"tool_use\",\"id\":\"same\",\"name\":\"Read\",\"input\":{}}]}",
       "{\"role\":\"assistant\",\"content\":[{\"type\":\"unknown_future_type\"}]}",
       "{\"role\":\"assistant\",\"content\":[]} trailing-junk"};
   for (size_t i = 0; i < sizeof frames / sizeof frames[0]; i++)
   {
      reset_capture();
      g_driver = &driver;
      g_response_body = frames[i];
      char reply[1024];
      assert(messages_buffered("{\"model\":\"ignored\",\"max_tokens\":16,\"messages\":["
                               "{\"role\":\"user\",\"content\":\"hi\"}]}",
                               reply, sizeof reply) == 502);
      assert(strstr(reply, "invalid canonical provider response"));
   }
   reset_capture();
   PASS("invalid response framing and forged model blocks fail without a legacy parser");
}

static void test_messages_buffered_anthropic_preserves_request_shape(void)
{
   const delegate_driver_t anthropic = {
       .name = "anthropic",
   };
   char resp[4096];
   cJSON *sent;
   const cJSON *system;
   const cJSON *cc;

   reset_capture();
   g_driver = &anthropic;
   assert(
       messages_buffered("{\"model\":\"ignored\",\"max_tokens\":64,"
                         "\"system\":[{\"type\":\"text\",\"text\":\"SYS\","
                         "\"cache_control\":{\"type\":\"ephemeral\"}}],"
                         "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],"
                         "\"tools\":[{\"name\":\"Read\",\"input_schema\":{\"type\":\"object\"}}],"
                         "\"tool_choice\":{\"type\":\"tool\",\"name\":\"Read\"},"
                         "\"thinking\":{\"type\":\"enabled\",\"budget_tokens\":1024},"
                         "\"stop_sequences\":[\"STOP\"],\"top_k\":7}",
                         resp, sizeof(resp)) == 200);
   assert(g_last_body != NULL);
   assert(strcmp(g_requested_agent, "ignored") == 0);
   sent = parse(g_last_body);
   /* Anthropic primary speaks the Anthropic API -> inbound model honored verbatim. */
   assert(strcmp(obj(sent, "model")->valuestring, "ignored") == 0);
   system = obj(sent, "system");
   assert(cJSON_IsArray(system));
   cc = obj(cJSON_GetArrayItem((cJSON *)system, 0), "cache_control");
   assert(strcmp(obj(cc, "type")->valuestring, "ephemeral") == 0);
   assert(cJSON_IsObject(obj(sent, "tool_choice")));
   assert(cJSON_IsObject(obj(sent, "thinking")));
   assert(cJSON_IsArray(obj(sent, "stop_sequences")));
   assert(obj(sent, "top_k")->valueint == 7);
   assert(cJSON_GetObjectItemCaseSensitive(sent, "stream") == NULL);
   cJSON_Delete(sent);
   reset_capture();
   PASS("messages_buffered_anthropic_preserves_request_shape");
}

/* Anthropic primary -> passthrough: inbound model honored, pre-injection skipped,
 * and the client's anthropic-beta forwarded upstream. */
static void test_messages_buffered_anthropic_parity_passthrough(void)
{
   const delegate_driver_t anthropic = {
       .name = "anthropic",
   };
   char resp[4096];
   cJSON *sent;

   reset_capture();
   g_driver = &anthropic;
   g_stub_preinject_env = "<aimee-context>INJECTED</aimee-context>";
   anthropic_ingress_set_request_headers("2023-06-01", "test-beta-flag,extended-cache-ttl");

   assert(messages_buffered("{\"model\":\"claude-opus-4-8\",\"max_tokens\":64,"
                            "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}",
                            resp, sizeof(resp)) == 200);
   sent = parse(g_last_body);
   /* inbound model honored (an OpenAI primary would translate + swap the model) */
   assert(strcmp(obj(sent, "model")->valuestring, "claude-opus-4-8") == 0);
   /* with IR memory disabled in this isolated stub fixture, no legacy envelope is injected */
   assert(strstr(g_last_body, "INJECTED") == NULL);
   /* client beta forwarded upstream */
   assert(g_last_extra != NULL && strstr(g_last_extra, "anthropic-beta: test-beta-flag") != NULL);
   assert(strstr(g_last_extra, "anthropic-version: 2023-06-01") != NULL);
   cJSON_Delete(sent);

   anthropic_ingress_set_request_headers("", "");
   g_stub_preinject_env = NULL;
   reset_capture();
   PASS("messages_buffered_anthropic_parity_passthrough");
}

/* The connection parser is a peer of this isolated ingress fixture. Native
 * duplicate/length/control checks are exercised in the production helper. */
int http_header(const char *headers, const char *name, char *out, size_t capacity)
{
   out[0] = 0;
   for (const char *line = headers ? headers : ""; *line;)
   {
      const char *end = strstr(line, "\r\n");
      if (!end)
         end = line + strlen(line);
      size_t n = strlen(name);
      if ((size_t)(end - line) > n && !strncasecmp(line, name, n) && line[n] == ':')
      {
         const char *value = line + n + 1;
         while (value < end && *value == ' ')
            value++;
         size_t length = (size_t)(end - value);
         if (length >= capacity)
            length = capacity - 1;
         memcpy(out, value, length);
         out[length] = 0;
         return 1;
      }
      line = *end ? end + 2 : end;
   }
   return 0;
}

static void test_native_beta_query(void)
{
   const delegate_driver_t anthropic = {.name = "anthropic"};
   const char *body = "{\"max_tokens\":64,\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
   char response[4096], url[128];
   reset_capture();
   g_driver = &anthropic;
   assert(!anthropic_http_capture_native_request_headers(NULL));
   assert(!anthropic_http_capture_native_request_path("/v1/messages?beta=true"));
   assert(messages_buffered(body, response, sizeof response) == 200);
   assert(!strcmp(g_last_url, "https://example.invalid/v1/messages?beta=true"));
   emit_capture_t capture = {0};
   assert(!messages_stream(body, cap_emit, &capture));
   assert(!strcmp(g_last_url, "https://example.invalid/v1/messages?beta=true"));
   assert(messages_buffered(body, response, sizeof response) == 200);
   assert(!strcmp(g_last_url, "https://example.invalid/v1/messages?beta=true"));
   assert(!anthropic_http_capture_native_request_path("/v1/messages/count_tokens?beta=true"));
   assert(count_tokens(body, response, sizeof response) == 200);
   assert(!strcmp(g_last_url, "https://example.invalid/v1/messages/count_tokens?beta=true"));
   strcpy(url, "https://example.invalid/v1/chat/completions");
   assert(!native_beta_url(url, sizeof url, 0) && !strchr(url, '?'));
   const char *invalid[] = {"/v1/messages?beta=false", "/v1/messages?beta=true&model=other",
                            "/v1/responses?beta=true", "/v1/messages?beta=true#fragment"};
   for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; i++)
   {
      assert(anthropic_http_capture_native_request_path(invalid[i]));
      strcpy(url, "https://example.invalid/v1/messages");
      assert(!native_beta_url(url, sizeof url, 1) && !strchr(url, '?'));
   }
   assert(!anthropic_http_capture_native_request_path("/v1/messages?beta=true"));
   strcpy(url, "https://example.invalid/v1/messages?other=1");
   assert(native_beta_url(url, sizeof url, 1));
   strcpy(url, "https://example.invalid/v1/messages");
   assert(native_beta_url(url, strlen(url) + 1, 1));
   anthropic_http_capture_request_headers(NULL);
   assert(messages_buffered(body, response, sizeof response) == 200);
   assert(!strcmp(g_last_url, "https://example.invalid/v1/messages"));
   assert(!anthropic_http_capture_native_request_path("/v1/messages"));
   assert(messages_buffered(body, response, sizeof response) == 200);
   assert(!strcmp(g_last_url, "https://example.invalid/v1/messages"));
   reset_capture();
   PASS("native beta surface is exact, host-routed and request-scoped");
}

static void test_native_transport_headers(void)
{
   agent_t agent = {0};
   char headers[2048];
   const char *original = "claude-cli/2.1.227 (external, sdk-cli)";
   assert(!anthropic_http_capture_native_request_headers(
       "User-Agent: claude-cli/2.1.227 (external, sdk-cli)\r\nx-app: cli\r\n"
       "Anthropic-Version: 2023-06-01\r\nAnthropic-Beta: original-beta\r\n"));
   assert(!build_anthropic_parity_headers(headers, sizeof headers, &agent));
   assert(strstr(headers, original) && strstr(headers, "x-app: cli") &&
          strstr(headers, "original-beta"));
   /* An ordinary request, and an exit/reset, cannot inherit the SDK profile. */
   anthropic_http_capture_request_headers("User-Agent: foreign-client\r\n");
   assert(!build_anthropic_parity_headers(headers, sizeof headers, &agent));
   assert(!strstr(headers, "User-Agent") && !strstr(headers, "x-app"));
   const char *bad[] = {"User-Agent: one\r\nuser-agent: two\r\n", "x-app: one\r\nX-App: two\r\n",
                        "User-Agent: bad\tvalue\r\n", "User-Agent: \r\n", "x-app: value"};
   for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++)
   {
      assert(anthropic_http_capture_native_request_headers(bad[i]));
      assert(!build_anthropic_parity_headers(headers, sizeof headers, &agent));
      assert(!strstr(headers, "User-Agent") && !strstr(headers, "x-app"));
   }
   char oversized[300];
   memset(oversized, 'a', sizeof oversized);
   memcpy(oversized, "User-Agent: ", 12);
   memcpy(oversized + sizeof oversized - 3, "\r\n", 3);
   assert(anthropic_http_capture_native_request_headers(oversized));
   anthropic_http_capture_request_headers(NULL);
   PASS("native transport metadata is exact, bounded and cleared between requests");
}

static void test_native_admission_failure_sends_no_provider_request(void)
{
   const delegate_driver_t anthropic = {
       .name = "anthropic",
   };
   const char *request =
       "{\"model\":\"ignored\",\"max_tokens\":16,\"messages\":[{\"role\":\"user\",\"content\":"
       "\"hi\"}],\"tool_choice\":{\"type\":\"unsupported\"}}";
   char response[4096];
   reset_capture();
   g_driver = &anthropic;
   assert(messages_buffered(request, response, sizeof response) == 400 && !g_last_body);
   assert(!g_policy_calls && !g_router_calls);
   emit_capture_t cap = {0};
   assert(messages_stream(request, cap_emit, &cap) == 0 && !g_last_body);
   assert(cap.count == 1 && !strcmp(cap.events[0], "error"));
   assert(!g_policy_calls && !g_router_calls);
   reset_capture();
   PASS("native_admission_failure_sends_no_provider_request");
}

static void test_native_host_guidance_retains_client_cache(void)
{
   const delegate_driver_t anthropic = {
       .name = "anthropic",
   };
   const char *request =
       "{\"model\":\"ignored\",\"max_tokens\":16,\"system\":[{\"type\":\"text\",\"text\":"
       "\"stable\",\"cache_control\":{\"type\":\"ephemeral\",\"ttl\":\"1h\"}}],\"messages\":[{"
       "\"role\":\"user\",\"content\":\"hi\"}],\"tools\":[{\"name\":\"Bash\",\"input_schema\":{"
       "\"type\":\"object\",\"properties\":{\"command\":{\"type\":\"string\"}}}}]}";
   char response[4096];
   reset_capture();
   g_driver = &anthropic;
   assert(messages_buffered(request, response, sizeof response) == 200);
   cJSON *sent = parse(g_last_body);
   cJSON *system = cJSON_GetObjectItemCaseSensitive(sent, "system");
   assert(cJSON_IsArray(system) && cJSON_GetArraySize(system) == 2);
   cJSON *stable = cJSON_GetArrayItem(system, 0);
   assert(
       !strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(stable, "text")), "stable"));
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                      cJSON_GetObjectItemCaseSensitive(stable, "cache_control"), "ttl")),
                  "1h"));
   assert(strstr(cJSON_GetStringValue(
                     cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(system, 1), "text")),
                 "aimee-tool-policy"));
   cJSON_Delete(sent);
   reset_capture();
   PASS("native_host_guidance_retains_client_cache");
}

static void test_messages_native_frame_retains_exact_bytes(void)
{
   const delegate_driver_t anthropic = {
       .name = "anthropic",
   };
   const char *frame =
       " { \"model\": \"ignored\", \"max_tokens\": 16, \"stream\": false, \"future\": "
       "9007199254740993, \"system\": "
       "[{\"type\":\"text\",\"text\":\"stable\",\"cache_control\":{\"type\":\"ephemeral\",\"ttl\":"
       "\"1h\"}}], \"messages\": [{\"role\":\"user\",\"content\":\"hi\"}] } \n";
   char response[4096];
   reset_capture();
   g_driver = &anthropic;
   assert(messages_buffered(frame, response, sizeof response) == 200);
   assert(g_last_body && !strcmp(g_last_body, frame));
   reset_capture();
   PASS("messages_native_frame_retains_exact_bytes");
}

static void test_messages_buffered_anthropic_strips_stream_false_path(void)
{
   const delegate_driver_t anthropic = {
       .name = "anthropic",
   };
   char resp[4096];
   cJSON *sent;

   reset_capture();
   g_driver = &anthropic;
   assert(messages_buffered("{\"max_tokens\":16,\"model\":\"ignored\",\"stream\":true,"
                            "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}",
                            resp, sizeof(resp)) == 200);
   sent = parse(g_last_body);
   assert(cJSON_GetObjectItemCaseSensitive(sent, "stream") == NULL);
   cJSON_Delete(sent);
   reset_capture();
   PASS("messages_buffered_anthropic_strips_stream_false_path");
}

static void test_messages_stream_anthropic_preserves_request_shape(void)
{
   const delegate_driver_t anthropic = {
       .name = "anthropic",
   };
   emit_capture_t cap;
   cJSON *sent;

   reset_capture();
   memset(&cap, 0, sizeof(cap));
   g_driver = &anthropic;
   g_stream_payload = native_empty_stream;
   assert(messages_stream("{\"model\":\"ignored\",\"max_tokens\":64,"
                          "\"system\":[{\"type\":\"text\",\"text\":\"SYS\","
                          "\"cache_control\":{\"type\":\"ephemeral\"}}],"
                          "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],"
                          "\"tool_choice\":{\"type\":\"auto\"},"
                          "\"thinking\":{\"type\":\"enabled\",\"budget_tokens\":1024}}",
                          cap_emit, &cap) == 0);
   assert(g_last_body != NULL);
   sent = parse(g_last_body);
   /* Anthropic primary speaks the Anthropic API -> inbound model honored verbatim. */
   assert(strcmp(obj(sent, "model")->valuestring, "ignored") == 0);
   assert(cJSON_IsArray(obj(sent, "system")));
   assert(cJSON_IsObject(obj(sent, "tool_choice")));
   assert(cJSON_IsObject(obj(sent, "thinking")));
   assert(cJSON_IsTrue(obj(sent, "stream")));
   assert(cap.count == 3);
   assert(strcmp(cap.events[2], "message_stop") == 0);
   cJSON_Delete(sent);
   reset_capture();
   PASS("messages_stream_anthropic_preserves_request_shape");
}

/* End-to-end through the REAL native-relay entry point: the counters are the whole
 * deliverable of the reasoning tap, so "the tap fills a buffer" is not enough -- the
 * metric must actually move on a live stream, and stay still when there is nothing
 * to observe. (This target links the real aimee_ir_metrics.o; the weak stub in
 * ir_ingress_stubs.c would otherwise make every counter inert.) */
static void test_messages_stream_anthropic_reasoning_metrics(void)
{
   const delegate_driver_t anthropic = {
       .name = "anthropic",
   };
   emit_capture_t cap;
   const char *REQ = "{\"model\":\"m\",\"max_tokens\":64,"
                     "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";

   /* (1) a turn with no reasoning must leave BOTH counters alone -- a tap that
    * fires on ordinary turns would make the base rate meaningless. */
   aimee_ir_metrics_reset();
   reset_capture();
   memset(&cap, 0, sizeof(cap));
   g_driver = &anthropic;
   g_stream_payload =
       "event: message_start\n"
       "data: "
       "{\"type\":\"message_start\",\"message\":{\"role\":\"assistant\",\"usage\":{\"input_"
       "tokens\":0,\"output_tokens\":0}}}\n\n"
       "event: content_block_start\n"
       "data: {\"type\":\"content_block_start\",\"index\":0,"
       "\"content_block\":{\"type\":\"text\"}}\n\n"
       "event: content_block_delta\n"
       "data: {\"type\":\"content_block_delta\",\"index\":0,"
       "\"delta\":{\"type\":\"text_delta\",\"text\":\"plain answer\"}}\n\n"
       "event: content_block_stop\n"
       "data: {\"index\":0}\n\n"
       "event: message_delta\n"
       "data: {\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":0}}\n\n"
       "event: message_stop\n"
       "data: {\"type\":\"message_stop\"}\n\n";
   assert(messages_stream(REQ, cap_emit, &cap) == 0);
   assert(aimee_ir_metric_total(AIMEE_IR_M_REASONING_OBSERVED) == 0);
   assert(aimee_ir_metric_total(AIMEE_IR_M_REASONING_INCOMPLETE) == 0);

   /* (2) a turn that carries reasoning counts as observed, and NOT as incomplete */
   aimee_ir_metrics_reset();
   reset_capture();
   memset(&cap, 0, sizeof(cap));
   g_stream_payload =
       "event: message_start\n"
       "data: "
       "{\"type\":\"message_start\",\"message\":{\"role\":\"assistant\",\"usage\":{\"input_"
       "tokens\":0,\"output_tokens\":0}}}\n\n"
       "event: content_block_start\n"
       "data: {\"type\":\"content_block_start\",\"index\":0,"
       "\"content_block\":{\"type\":\"thinking\"}}\n\n"
       "event: content_block_delta\n"
       "data: {\"type\":\"content_block_delta\",\"index\":0,"
       "\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"weighing it up\"}}\n\n"
       "event: content_block_stop\n"
       "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
       "event: message_delta\n"
       "data: {\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":0}}\n\n"
       "event: message_stop\n"
       "data: {\"type\":\"message_stop\"}\n\n";
   assert(messages_stream(REQ, cap_emit, &cap) == 0);
   assert(aimee_ir_metric_total(AIMEE_IR_M_REASONING_OBSERVED) == 1);
   assert(aimee_ir_metric_total(AIMEE_IR_M_REASONING_INCOMPLETE) == 0);

   /* (3) reasoning the parser had to abandon counts ONLY as incomplete: it was
    * discarded, so counting it as observed would inflate the base rate with
    * thoughts nothing can actually act on. */
   aimee_ir_metrics_reset();
   reset_capture();
   memset(&cap, 0, sizeof(cap));
   g_stream_payload = "event: message_start\n"
                      "data: "
                      "{\"type\":\"message_start\",\"message\":{\"role\":\"assistant\",\"usage\":{"
                      "\"input_tokens\":0,\"output_tokens\":0}}}\n\n"
                      "event: content_block_start\n"
                      "data: {\"type\":\"content_block_start\",\"index\":0,"
                      "\"content_block\":{\"type\":\"thinking\"}}\n\n"
                      "event: content_block_delta\n"
                      "data: {\"type\":\"content_block_delta\",\"index\":0,"
                      "\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"half a thought\"}}\n\n"
                      "event: content_block_start\n"
                      "data: {\"type\":\"content_block_start\",\"index\":424242,"
                      "\"content_block\":{\"type\":\"thinking\"}}\n\n"
                      "event: message_stop\n"
                      "data: {\"type\":\"message_stop\"}\n\n";
   assert(messages_stream(REQ, cap_emit, &cap) == 0);
   assert(aimee_ir_metric_total(AIMEE_IR_M_REASONING_OBSERVED) == 0);
   assert(aimee_ir_metric_total(AIMEE_IR_M_REASONING_INCOMPLETE) == 1);

   aimee_ir_metrics_reset();
   reset_capture();
   PASS("messages_stream_anthropic_reasoning_metrics");
}

static void test_foreign_ingress_cannot_fall_back_from_ir(void)
{
   const delegate_driver_t drivers[] = {{
                                            .name = "openai",
                                        },
                                        {
                                            .name = "chatgpt",
                                        }};
   const char *old = getenv("AIMEE_IR_PATH");
   char *previous = old ? strdup(old) : NULL;
   setenv("AIMEE_IR_PATH", "0", 1);
   for (size_t i = 0; i < sizeof drivers / sizeof drivers[0]; i++)
   {
      reset_capture();
      g_driver = &drivers[i];
      const char *invalid = "{\"model\":\"ignored\",\"max_tokens\":16,\"messages\":["
                            "{\"role\":\"user\",\"content\":\"hi\"}],"
                            "\"tool_choice\":{\"type\":\"unsupported\"}}";
      char reply[1024];
      assert(messages_buffered(invalid, reply, sizeof reply) == 400);
      assert(!g_last_body && strstr(reply, "canonical"));
      emit_capture_t cap = {0};
      assert(!messages_stream(invalid, cap_emit, &cap));
      assert(!g_last_body && cap.count == 1 && !strcmp(cap.events[0], "error"));
   }
   if (previous)
      setenv("AIMEE_IR_PATH", previous, 1);
   else
      unsetenv("AIMEE_IR_PATH");
   free(previous);
   reset_capture();
   PASS("foreign ingress refuses invalid IR even with the retired flag disabled");
}

static void test_messages_buffered_openai_family_translates(void)
{
   const delegate_driver_t openai = {
       .name = "openai",
   };
   cJSON *sent;
   const cJSON *messages;
   const cJSON *tools;
   char resp[4096];

   reset_capture();
   g_driver = &openai;
   assert(
       messages_buffered("{\"max_tokens\":16,\"model\":\"ignored\",\"system\":\"SYS\","
                         "\"messages\":[{\"role\":\"assistant\",\"content\":["
                         "{\"type\":\"tool_use\",\"id\":\"toolu_1\",\"name\":\"Read\","
                         "\"input\":{\"path\":\"a.c\"}}]}],"
                         "\"tools\":[{\"name\":\"Read\",\"input_schema\":{\"type\":\"object\"}}]}",
                         resp, sizeof(resp)) == 200);
   sent = parse(g_last_body);
   assert(cJSON_IsString(obj(sent, "model")));
   messages = obj(sent, "messages");
   assert(cJSON_IsArray(messages));
   assert(strcmp(obj(cJSON_GetArrayItem((cJSON *)messages, 0), "role")->valuestring, "system") ==
          0);
   assert(strcmp(obj(cJSON_GetArrayItem((cJSON *)messages, 1), "role")->valuestring, "assistant") ==
          0);
   tools = obj(sent, "tools");
   assert(cJSON_IsArray(tools));
   assert(strcmp(obj(cJSON_GetArrayItem((cJSON *)tools, 0), "type")->valuestring, "function") == 0);
   cJSON_Delete(sent);
   reset_capture();
   PASS("messages_buffered_openai_family_translates");
}

static void test_messages_buffered_system_prompt_driver_no_duplicate_system(void)
{
   const delegate_driver_t chatgpt = {.name = "chatgpt",

                                      .get_caps = system_prompt_driver_caps};
   cJSON *sent;
   const cJSON *input;
   char resp[4096];

   reset_capture();
   g_driver = &chatgpt;
   assert(messages_buffered("{\"max_tokens\":16,\"model\":\"ignored\",\"system\":\"SYS\","
                            "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}",
                            resp, sizeof(resp)) == 200);
   sent = parse(g_last_body);
   assert(strcmp(obj(sent, "instructions")->valuestring, "SYS") == 0);
   input = obj(sent, "input");
   assert(cJSON_IsArray(input));
   assert(cJSON_GetArraySize((cJSON *)input) == 1);
   assert(strcmp(obj(cJSON_GetArrayItem((cJSON *)input, 0), "role")->valuestring, "user") == 0);
   cJSON_Delete(sent);
   reset_capture();
   PASS("messages_buffered_system_prompt_driver_no_duplicate_system");
}

static void test_messages_buffered_capability_does_not_override_wire(void)
{
   const delegate_driver_t capable = {.name = "future-responses",

                                      .get_caps = system_prompt_driver_caps};
   cJSON *sent;
   const cJSON *input;
   char resp[4096];

   reset_capture();
   g_driver = &capable;
   assert(messages_buffered("{\"max_tokens\":16,\"model\":\"ignored\",\"system\":\"SYS\","
                            "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}",
                            resp, sizeof(resp)) == 200);
   sent = parse(g_last_body);
   input = obj(sent, "messages");
   assert(cJSON_IsArray(input));
   assert(cJSON_GetArraySize((cJSON *)input) == 2);
   assert(strcmp(obj(cJSON_GetArrayItem((cJSON *)input, 0), "role")->valuestring, "system") == 0);
   cJSON_Delete(sent);
   reset_capture();
   PASS("messages_buffered_capability_does_not_override_wire");
}

static void test_messages_stream_openai_family_translates(void)
{
   const delegate_driver_t openai = {
       .name = "openai",
   };
   emit_capture_t cap;
   cJSON *sent;
   const cJSON *messages;

   reset_capture();
   memset(&cap, 0, sizeof(cap));
   g_driver = &openai;
   g_provider_emits = 0;
   g_stream_payload =
       "data: {\"choices\":[{\"delta\":{\"role\":\"assistant\",\"content\":\"hi\"}}]}\n\n"
       "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n"
       "data: "
       "{\"choices\":[],\"usage\":{\"prompt_tokens\":20,\"completion_tokens\":2,"
       "\"prompt_tokens_details\":{\"cached_tokens\":12}}}\n\n"
       "data: [DONE]\n\n";
   assert(messages_stream("{\"model\":\"ignored\",\"system\":\"SYS\","
                          "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],"
                          "\"stream\":true}",
                          cap_emit, &cap) == 0);
   sent = parse(g_last_body);
   messages = obj(sent, "messages");
   assert(cJSON_IsArray(messages));
   assert(strcmp(obj(cJSON_GetArrayItem((cJSON *)messages, 0), "role")->valuestring, "system") ==
          0);
   assert(cJSON_IsTrue(obj(sent, "stream")));
   assert(cJSON_IsTrue(obj(obj(sent, "stream_options"), "include_usage")));
   assert(cap.count >= 2);
   assert(strcmp(cap.events[0], "message_start") == 0);
   assert(!strcmp(cap.events[cap.count - 1], "message_stop"));
   assert(g_provider_emits > 0); /* Live incremental SSE deltas before stream completion. */
   assert(strstr(cap.data[cap.count - 2], "\"input_tokens\":8") &&
          strstr(cap.data[cap.count - 2], "\"cache_read_input_tokens\":12") &&
          strstr(cap.data[cap.count - 2], "\"output_tokens\":2"));
   cJSON_Delete(sent);
   memset(&cap, 0, sizeof cap);
   g_stream_payload = "data: {\"choices\":[{\"delta\":{\"content\":\"incomplete\"}}]}\n\n";
   assert(messages_stream("{\"model\":\"ignored\",\"messages\":[{\"role\":\"user\",\"content\":"
                          "\"hi\"}],\"stream\":true}",
                          cap_emit, &cap) == 0);
   assert(!strcmp(cap.events[cap.count - 1], "error"));
   for (int i = 0; i < cap.count; i++)
      assert(strcmp(cap.events[i], "message_stop"));
   reset_capture();
   PASS("messages_stream_openai_family_translates");
}

static void test_same_wire_chat_stream_options_keep_exact_client_bytes(void)
{
   const char *options[] = {"", ",\"stream_options\":{\"include_usage\":false}",
                            ",\"stream_options\":{\"include_usage\":true}"};
   for (size_t i = 0; i < sizeof options / sizeof *options; i++)
   {
      char frame[256];
      snprintf(frame, sizeof frame,
               "{ "
               "\"model\":\"chat\",\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],"
               "\"stream\":true%s }",
               options[i]);
      aimee_request_t request = {0};
      char error[128];
      assert(!aimee_frontend_parse_wire(frame, strlen(frame), AIMEE_WIRE_OPENAI_CHAT, &request,
                                        error, sizeof error));
      char *rendered = aimee_backend_render_wire(&request, AIMEE_WIRE_OPENAI_CHAT);
      assert(rendered && !strcmp(rendered, frame));
      free(rendered);
      aimee_request_free(&request);
   }
   PASS("same-wire client true/false/omitted stream options retain exact bytes");
}

static void test_messages_stream_chatgpt_buffered_replays_responses(void)
{
   const delegate_driver_t chatgpt = {.name = "chatgpt",

                                      .get_caps = system_prompt_driver_caps};
   emit_capture_t cap;
   cJSON *sent;

   reset_capture();
   memset(&cap, 0, sizeof(cap));
   g_driver = &chatgpt;
   g_response_body =
       "event: response.output_text.delta\n"
       "data: {\"delta\":\"hello from codex\"}\n\n"
       "event: response.completed\n"
       "data: {\"response\":{\"usage\":{\"input_tokens\":12,\"output_tokens\":34}}}\n\n";
   g_response_status = 200;

   assert(messages_stream("{\"model\":\"ignored\",\"system\":\"SYS\","
                          "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],"
                          "\"stream\":true}",
                          cap_emit, &cap) == 0);
   sent = parse(g_last_body);
   assert(cJSON_IsArray(obj(sent, "input")));
   assert(strcmp(obj(sent, "instructions")->valuestring, "SYS") == 0);
   assert(cJSON_IsTrue(obj(sent, "stream")));
   assert(cap.count >= 4);
   assert(strcmp(cap.events[0], "message_start") == 0);
   assert(strcmp(cap.events[1], "content_block_start") == 0);
   assert(strcmp(cap.events[2], "content_block_delta") == 0);
   assert(strcmp(cap.events[3], "content_block_stop") == 0);
   assert(strstr(cap.data[2], "hello from codex") != NULL);
   cJSON_Delete(sent);
   reset_capture();
   PASS("messages_stream_chatgpt_buffered_replays_responses");
}

static void test_proof_gated_ingress_wire_parity(void)
{
   const char *request = "{\"model\":\"ignored\",\"max_tokens\":64,"
                         "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
   const delegate_driver_t anthropic = {
       .name = "anthropic",
   };
   const delegate_driver_t openai = {
       .name = "openai",
   };
   char resp[4096];
   char *off_body;
   emit_capture_t cap;

   reset_capture();
   g_driver = &anthropic;
   assert(messages_buffered(request, resp, sizeof(resp)) == 200);
   off_body = strdup(g_last_body);
   assert(off_body != NULL);
   g_proof_gated = 1;
   assert(messages_buffered(request, resp, sizeof(resp)) == 200);
   assert(strcmp(g_last_body, off_body) == 0);
   free(off_body);

   reset_capture();
   memset(&cap, 0, sizeof(cap));
   g_driver = &anthropic;
   g_stream_payload = native_empty_stream;
   assert(messages_stream(request, cap_emit, &cap) == 0);
   off_body = strdup(g_last_body);
   assert(off_body != NULL);
   g_proof_gated = 1;
   memset(&cap, 0, sizeof(cap));
   assert(messages_stream(request, cap_emit, &cap) == 0);
   assert(strcmp(g_last_body, off_body) == 0);
   free(off_body);

   reset_capture();
   g_driver = &openai;
   assert(messages_buffered(request, resp, sizeof(resp)) == 200);
   off_body = strdup(g_last_body);
   assert(off_body != NULL);
   g_proof_gated = 1;
   assert(messages_buffered(request, resp, sizeof(resp)) == 200);
   assert(strcmp(g_last_body, off_body) == 0);
   free(off_body);
   reset_capture();
   PASS("proof_gated_ingress_wire_parity");
}

/* Exercise the actual buffered/streaming handlers and their final fence.
 * A missing status provider in this minimal link retains HTTP 502; the owner
 * kind must still be present and neither transport may be called. */
static void test_memory_refusal_blocks_provider_dispatch(void)
{
   const char *request = "{\"model\":\"ignored\",\"max_tokens\":64,"
                         "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
   const delegate_driver_t drivers[] = {
       {
           .name = "anthropic",
       },
       {
           .name = "openai",
       },
       {
           .name = "chatgpt",
       },
   };
   for (size_t i = 0; i < sizeof(drivers) / sizeof(drivers[0]); i++)
      for (int gated = 0; gated <= 1; gated++)
      {
         reset_capture();
         g_driver = &drivers[i];
         g_proof_gated = gated;
         request_context_t context = {0};
         request_context_set(&context);
         assert(request_context_refuse_assembly("protected_context_overflow") == 0);
         char response[4096];
         assert(messages_buffered(request, response, sizeof(response)) == 502);
         assert(strstr(response, "protected_context_overflow") && !g_last_body);
         emit_capture_t cap = {0};
         (void)messages_stream(request, cap_emit, &cap);
         assert(cap.count == 1 && !strcmp(cap.events[0], "error"));
         assert(strstr(cap.data[0], "protected_context_overflow") && !g_last_body);
         request_context_clear();
      }
   reset_capture();
   PASS("memory_refusal_blocks_provider_dispatch");
}

static void assert_terminal_receipt_error(const emit_capture_t *cap)
{
   int errors = 0;
   for (int i = 0; i < cap->count; i++)
   {
      assert(strcmp(cap->events[i], "message_stop") != 0);
      if (!strcmp(cap->events[i], "error"))
      {
         errors++;
         assert(strstr(cap->data[i], "unavailable"));
      }
   }
   assert(errors == 1 && !g_last_body && g_receipt_calls == 1);
}
static void test_durable_receipt_refusal_blocks_buffered_and_streamed(void)
{
   const char *request = "{\"model\":\"ignored\",\"max_tokens\":64,"
                         "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
   const delegate_driver_t drivers[] = {
       {
           .name = "anthropic",
       },
       {
           .name = "openai",
       },
       {
           .name = "chatgpt",
       },
   };
   g_receipt_refuse = 1;
   for (size_t i = 0; i < sizeof(drivers) / sizeof(drivers[0]); i++)
      for (int gated = 0; gated <= 1; gated++)
         for (int versioned = 0; versioned <= 1; versioned++)
         {
            reset_capture();
            g_driver = &drivers[i];
            g_proof_gated = gated;
            request_context_t context = {0};
            context.memory_receipt_required = 1;
            if (versioned)
               strcpy(context.memory_source_release, "0123456789abcdef0123456789abcdef");
            request_context_set(&context);
            g_receipt_calls = 0;
            char response[4096];
            assert(messages_buffered(request, response, sizeof(response)) == 502);
            assert(strstr(response, "unavailable") && !g_last_body && g_receipt_calls == 1);
            request_context_set(&context);
            g_receipt_calls = 0;
            emit_capture_t cap = {0};
            assert(messages_stream(request, cap_emit, &cap) == 0);
            assert_terminal_receipt_error(&cap);
            if (i == 1)
            {
               request_context_set(&context);
               g_receipt_calls = 0;
               memset(&cap, 0, sizeof(cap));
               agent_t agent = {0};
               int relayed = messages_stream_ir_relay("fixture", "", "{}", 2, "", &agent, "model",
                                                      "message", cap_emit, &cap);
               assert(relayed == HTTP_RETRY_ADMISSION_REFUSED);
               assert_terminal_receipt_error(&cap);
            }
            request_context_clear();
         }
   g_receipt_refuse = 0;
   reset_capture();
   PASS("durable_receipt_refusal_blocks_buffered_and_streamed");
}

static void test_count_tokens_validates_request_shape(void)
{
   const delegate_driver_t openai = {
       .name = "openai",
   };
   static const char *const invalid[] = {
       "{", "[]", "null", "{}", "{\"messages\":\"not-an-array\"}", NULL,
   };
   char resp[4096];

   reset_capture();
   g_driver = &openai;
   for (int i = 0; invalid[i]; i++)
   {
      assert(count_tokens(invalid[i], resp, sizeof(resp)) == 400);
      assert(strstr(resp, "invalid_request_error") != NULL);
   }
   assert(count_tokens("{\"messages\":[]}", resp, sizeof(resp)) == 200);
   assert(strcmp(resp, "{\"input_tokens\":0}") == 0);
   assert(count_tokens("{\"messages\":[{\"role\":\"user\",\"content\":\"hello\"}]}", resp,
                       sizeof(resp)) == 200);
   assert(strcmp(resp, "{\"input_tokens\":1}") == 0);
   reset_capture();
   PASS("count_tokens_validates_request_shape");
}

static void test_messages_buffered_rejects_missing_messages(void)
{
   const delegate_driver_t openai = {
       .name = "openai",
   };
   char resp[4096];

   reset_capture();
   g_driver = &openai;
   assert(messages_buffered("{\"max_tokens\":16}", resp, sizeof(resp)) == 400);
   assert(strstr(resp, "messages must be a non-empty array") != NULL);
   assert(g_last_body == NULL);
   reset_capture();
   PASS("messages_buffered_rejects_missing_messages");
}

static void test_native_alias_uses_provider_model(void)
{
   const char *body =
       "{\"model\":\"registered-agent\",\"max_tokens\":16,\"system\":[{\"type\":\"text\",\"text\":"
       "\"prefix\",\"cache_control\":{\"type\":\"ephemeral\",\"ttl\":\"1h\"}}],"
       "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
   agent_t agent = {0};
   snprintf(agent.name, sizeof agent.name, "registered-agent");
   snprintf(agent.model, sizeof agent.model, "actual-provider-model");
   cJSON *request = parse(body);
   aimee_request_t canonical = {0};
   char error[128];
   assert(!messages_prepare_request(body, &agent, 1, &canonical, error, sizeof error));
   char *wire = agent_render_gateway_request_ir(NULL, &canonical, AIMEE_WIRE_ANTHROPIC);
   cJSON *native = wire ? cJSON_Parse(wire) : NULL;
   assert(native && !strcmp(cJSON_GetStringValue(obj(native, "model")), "actual-provider-model"));
   assert(cJSON_Compare(obj(request, "system"), obj(native, "system"), 1));
   assert(cJSON_Compare(obj(request, "messages"), obj(native, "messages"), 1));
   free(wire);
   cJSON_Delete(native);
   cJSON_Delete(request);
   aimee_request_free(&canonical);
}

static void test_canonical_economizer_restore_resends_once(void)
{
   const delegate_driver_t driver = {.name = "anthropic"};
   const char *request = "{\"model\":\"ignored\",\"max_tokens\":32,\"messages\":["
                         "{\"role\":\"user\",\"content\":\"first\"},"
                         "{\"role\":\"assistant\",\"content\":\"answer\"},"
                         "{\"role\":\"user\",\"content\":\"last\"}]}";
   char response[4096];
   reset_capture();
   g_driver = &driver;
   g_mutation_mode = g_reject_first = 1;
   assert(messages_buffered(request, response, sizeof response) == 200);
   assert(g_post_count == 2 && g_policy_calls == 1 && g_router_calls == 1);
   cJSON *reduced = parse(g_first_body), *restored = parse(g_last_body), *original = parse(request);
   assert(cJSON_GetArraySize(obj(reduced, "messages")) == 1 && strstr(g_first_body, "reduced"));
   assert(cJSON_Compare(obj(restored, "messages"), obj(original, "messages"), 1));
   cJSON_Delete(reduced);
   cJSON_Delete(restored);
   cJSON_Delete(original);
   reset_capture();
   g_driver = &driver;
   g_mutation_mode = 2;
   assert(messages_buffered(request, response, sizeof response) == 500 && !g_post_count);
   reset_capture();
   PASS("canonical economizer restores original history once; native bypass refuses before "
        "dispatch");
}

static int count_owned_profile(aimee_request_t *request, void *context)
{
   return aimee_ir_request_clone(context, request);
}
static void test_count_uses_owned_model_and_history(void)
{
   reset_capture();
   const delegate_driver_t driver = {.name = "anthropic"};
   g_driver = &driver;
   aimee_block_t text = {.type = AIMEE_BLK_TEXT, .text = "owned count source"};
   aimee_message_t message = {.role = "user", .blocks = &text, .n_blocks = 1};
   aimee_request_t profile = {.model = "aimee",
                              .frontend = AIMEE_WIRE_ANTHROPIC,
                              .messages = &message,
                              .n_messages = 1,
                              .max_tokens = 128,
                              .has_max_tokens = 1,
                              .mutated = 1};
   aimee_frontend_state_scope_t previous =
       aimee_frontend_bind_request_owner(count_owned_profile, &profile);
   char response[1024];
   int status = count_tokens("{\"model\":\"unknown-sdk-model\",\"messages\":[{\"role\":\"user\","
                             "\"content\":\"SDK source\"}]}",
                             response, sizeof response);
   aimee_frontend_bind_request_owner(previous.guard, previous.context);
   assert(status == 200 && g_post_count == 1);
   cJSON *sent = parse(g_last_body);
   assert(!strcmp(cJSON_GetStringValue(obj(sent, "model")), "configured-claude"));
   assert(strstr(g_last_body, "owned count source") && !strstr(g_last_body, "SDK source"));
   cJSON_Delete(sent);
   reset_capture();
}

static void test_native_count_admits_before_dispatch(void)
{
   const delegate_driver_t driver = {.name = "anthropic"};
   const char *invalid[] = {
       "{\"model\":\"aimee\",\"messages\":[{\"role\":\"forged\",\"content\":\"x\"}]}",
       "{\"model\":\"aimee\",\"messages\":[{\"role\":\"user\",\"content\":\"x\"}]} trailing"};
   for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; i++)
   {
      reset_capture();
      g_driver = &driver;
      char response[1024];
      assert(count_tokens(invalid[i], response, sizeof response) == 400 && !g_post_count);
   }
   reset_capture();
   g_driver = &driver;
   char response[1024];
   assert(count_tokens("{\"model\":\"aimee\",\"messages\":[{\"role\":\"user\",\"content\":\"x\"}]}",
                       response, sizeof response) == 200 &&
          g_post_count == 1);
   cJSON *sent = parse(g_last_body);
   assert(!strcmp(cJSON_GetStringValue(obj(sent, "model")), "configured-claude"));
   cJSON_Delete(sent);
   reset_capture();
}

static int opaque_guard_calls;
static int discard_unproved_signature(aimee_request_t *request, void *deny)
{
   opaque_guard_calls++;
   if (deny)
      return -1;
   for (int i = 0; i < request->n_messages; i++)
      for (int j = 0; j < request->messages[i].n_blocks; j++)
      {
         aimee_block_t *b = &request->messages[i].blocks[j];
         free(b->thinking_signature);
         free(b->thinking_binding);
         b->thinking_signature = b->thinking_binding = NULL;
      }
   return 0;
}
static void test_native_provenance_is_rechecked_at_actual_egress(void)
{
   const char *body =
       "{\"model\":\"m\",\"max_tokens\":8,\"messages\":[{\"role\":\"assistant\",\"content\":[{"
       "\"type\":\"thinking\",\"thinking\":\"source thought\",\"signature\":\"source "
       "signature\"}]},{\"role\":\"user\",\"content\":\"next\"}]}";
   aimee_request_t request = {0};
   char error[128];
   assert(!aimee_frontend_parse_wire(body, strlen(body), AIMEE_WIRE_ANTHROPIC, &request, error,
                                     sizeof error));
   aimee_frontend_state_scope_t previous =
       aimee_frontend_bind_state_guard(discard_unproved_signature, NULL);
   char *wire = agent_render_gateway_request_ir(NULL, &request, AIMEE_WIRE_ANTHROPIC);
   assert(wire && !strstr(wire, "source signature") && !strstr(wire, "source thought"));
   assert(opaque_guard_calls == 1);
   free(wire);
   aimee_request_free(&request);
   aimee_frontend_bind_state_guard(previous.guard, previous.context);
   assert(!aimee_frontend_parse_wire(body, strlen(body), AIMEE_WIRE_ANTHROPIC, &request, error,
                                     sizeof error));
   previous = aimee_frontend_bind_state_guard(discard_unproved_signature, &request);
   assert(!agent_render_gateway_request_ir(NULL, &request, AIMEE_WIRE_ANTHROPIC) &&
          !request.messages && !request.model);
   aimee_request_free(&request);
   aimee_frontend_bind_state_guard(previous.guard, previous.context);
}

static void test_parity_header_refusal(void)
{
   const delegate_driver_t anthropic = {.name = "anthropic"};
   const char *body = "{\"model\":\"ignored\",\"max_tokens\":16,\"messages\":[{\"role\":\"user\","
                      "\"content\":\"hi\"}]}";
   char response[4096] = {0};
   reset_capture();
   g_driver = &anthropic;
   g_header_refuse = 1;
   assert(messages_buffered(body, response, sizeof response) == 400);
   cJSON *error = parse(response);
   assert(!strcmp(obj(error, "type")->valuestring, "error") &&
          !strcmp(obj(obj(error, "error"), "type")->valuestring, "invalid_request_error") &&
          !strcmp(obj(obj(error, "error"), "message")->valuestring,
                  "invalid OAuth capability headers"));
   cJSON_Delete(error);
   assert(!g_post_count && !g_last_body && !strstr(response, "synthetic_header_refusal_canary"));
   PASS("buffered header refusal emits static400,0upstream,no header echo");
   reset_capture();
   emit_capture_t cap = {0};
   assert(!messages_stream(body, cap_emit, &cap));
   assert(cap.count == 1 && !strcmp(cap.events[0], "error") &&
          strstr(cap.data[0], "invalid OAuth capability headers") &&
          !strstr(cap.data[0], "synthetic_header_refusal_canary"));
   assert(!g_post_count && !g_last_body);
   PASS("streamed header refusal emits exactly1staticerror,0upstream,no header echo");
   g_header_refuse = 0;
   reset_capture();
}
static int empty_projection_count, reject_empty_projection;
static int capture_empty_projection(const aimee_session_event_t *event, void *context)
{
   (void)context;
   if (event->kind != AIMEE_SESSION_PROJECTION || !event->projection_empty_messages)
      return 0;
   assert(event->projection_empty_messages == 1 && !event->projection_reasoning &&
          !event->projection_opaque && !event->projection_cache_controls);
   cJSON *json = aimee_ir_session_event_json(event);
   assert(json);
   cJSON_Delete(json);
   empty_projection_count++;
   return reject_empty_projection;
}
static int unexpected_upstream_errors;
static void count_upstream_error(int status, const char *body, char *error, size_t size)
{
   (void)status;
   (void)body;
   unexpected_upstream_errors++;
   snprintf(error, size, "unexpected upstream error");
}
static void test_native_empty_assistant_projection_requires_capture(void)
{
   const delegate_driver_t driver = {.name = "anthropic"};
   const char *request =
       "{\"model\":\"m\",\"max_tokens\":32,\"metadata\":{\"user_id\":\"sdk-correlation\"},"
       "\"messages\":["
       "{\"role\":\"user\",\"content\":\"old task\"},{\"role\":\"assistant\",\"content\":[]},"
       "{\"role\":\"user\",\"content\":\"continue now\"}]}";
   for (int rejected = 0; rejected < 2; rejected++)
   {
      reset_capture();
      g_driver = &driver;
      empty_projection_count = 0;
      reject_empty_projection = rejected;
      aimee_ir_session_set_sink(capture_empty_projection, NULL);
      char response[8192];
      int status = messages_buffered(request, response, sizeof response);
      assert(empty_projection_count == 1);
      if (rejected)
      {
         assert(status == 500 && !g_post_count && aimee_ir_session_capture_failed());
         /* The shared executor also serves the OpenAI edge: a local render
          * refusal must retain its diagnostic without claiming an upstream call. */
         aimee_ir_session_set_sink(capture_empty_projection, NULL);
         agent_t selected = {0};
         snprintf(selected.model, sizeof selected.model, "m");
         aimee_request_t canonical = {0};
         aimee_response_t output = {0};
         char error[256];
         assert(!messages_prepare_request(request, &selected, 1, &canonical, error, sizeof error));
         messages_http_error_t edge_error = {0};
         server_model_execution_options_t options = {.retry_attempts = 1,
                                                     .upstream_error = count_upstream_error,
                                                     .native_error = messages_native_error,
                                                     .error_context = &edge_error};
         unexpected_upstream_errors = 0;
         assert(server_model_execute_prepared(&selected, &canonical, &output, error, sizeof error,
                                              &options) == SERVER_MODEL_RENDER_REFUSED);
         assert(!g_post_count && !unexpected_upstream_errors && !edge_error.status &&
                !edge_error.body && strstr(error, "cannot represent the canonical request"));
         aimee_response_free(&output);
         aimee_request_free(&canonical);
      }
      else
      {
         assert(status == 200 && g_post_count == 1);
         cJSON *sent = parse(g_last_body), *original = parse(request);
         const cJSON *messages = obj(sent, "messages");
         assert(cJSON_GetArraySize(messages) == 2 &&
                cJSON_Compare(cJSON_GetArrayItem(messages, 0),
                              cJSON_GetArrayItem(obj(original, "messages"), 0), 1) &&
                cJSON_Compare(cJSON_GetArrayItem(messages, 1),
                              cJSON_GetArrayItem(obj(original, "messages"), 2), 1) &&
                cJSON_Compare(obj(sent, "metadata"), obj(original, "metadata"), 1));
         cJSON_Delete(sent);
         cJSON_Delete(original);
      }
      aimee_ir_session_set_sink(NULL, NULL);
   }
   reset_capture();
   PASS("native_empty_assistant_projection_requires_capture");
}

static void test_anthropic_safeguards_passthrough(void)
{
   const delegate_driver_t anthropic = {.name = "anthropic"};
   const delegate_driver_t openai = {.name = "openai"};
   char response[8192];

   /* 1. Buffered Anthropic parity: safeguards preserved even when host guidance
    *    re-renders the request, and safeguard_results preserved on the JSON reply. */
   reset_capture();
   g_driver = &anthropic;
   g_response_body =
       "{\"id\":\"msg_sg1\",\"type\":\"message\",\"role\":\"assistant\",\"model\":\"claude\","
       "\"content\":[{\"type\":\"tool_use\",\"id\":\"tu_1\",\"name\":\"Bash\","
       "\"input\":{\"command\":\"ls\"}}],\"stop_reason\":\"tool_use\","
       "\"usage\":{\"input_tokens\":10,\"output_tokens\":5},"
       "\"safeguard_results\":[{\"tool_use_id\":\"tu_1\",\"decision\":\"allow\"}]}";
   const char *buffered_req = "{\"model\":\"ignored\",\"max_tokens\":64,"
                              "\"safeguards\":{\"mode\":\"auto\",\"rules\":[{\"id\":\"r1\"}]},"
                              "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}],"
                              "\"tools\":[{\"name\":\"Bash\",\"input_schema\":{\"type\":\"object\","
                              "\"properties\":{\"command\":{\"type\":\"string\"}}}}]}";
   assert(messages_buffered(buffered_req, response, sizeof response) == 200);
   cJSON *sent = parse(g_last_body);
   cJSON *sg = cJSON_GetObjectItemCaseSensitive(sent, "safeguards");
   assert(cJSON_IsObject(sg) &&
          !strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sg, "mode")), "auto"));
   cJSON_Delete(sent);
   cJSON *out = parse(response);
   cJSON *sgr = cJSON_GetObjectItemCaseSensitive(out, "safeguard_results");
   assert(cJSON_IsArray(sgr) && cJSON_GetArraySize(sgr) == 1);
   cJSON *first = cJSON_GetArrayItem(sgr, 0);
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(first, "tool_use_id")),
                  "tu_1"));
   assert(
       !strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(first, "decision")), "allow"));
   cJSON_Delete(out);

   /* 2. Native Anthropic SSE streaming: safeguards forwarded, and safeguard_results
    *    preserved across message_start, message_delta (top-level & delta), message_stop,
    *    and standalone safeguard_results SSE events. */
   reset_capture();
   g_driver = &anthropic;
   g_stream_payload =
       "event: message_start\n"
       "data: {\"type\":\"message_start\",\"message\":{\"id\":\"msg_sg2\",\"type\":\"message\","
       "\"role\":\"assistant\",\"model\":\"claude\",\"content\":[],"
       "\"usage\":{\"input_tokens\":12,\"output_tokens\":0},"
       "\"safeguard_results\":{\"stage\":\"start\"}}}\n\n"
       "event: content_block_start\n"
       "data: {\"type\":\"content_block_start\",\"index\":0,"
       "\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
       "event: content_block_delta\n"
       "data: {\"type\":\"content_block_delta\",\"index\":0,"
       "\"delta\":{\"type\":\"text_delta\",\"text\":\"ok\"}}\n\n"
       "event: content_block_stop\n"
       "data: {\"type\":\"content_block_stop\",\"index\":0}\n\n"
       "event: safeguard_results\n"
       "data: {\"type\":\"safeguard_results\",\"results\":[{\"decision\":\"allow\"}]}\n\n"
       "event: message_delta\n"
       "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\","
       "\"safeguard_results\":{\"inner\":true}},\"usage\":{\"output_tokens\":4},"
       "\"safeguard_results\":[{\"decision\":\"allow\",\"id\":\"tu_2\"}]}\n\n"
       "event: message_stop\n"
       "data: {\"type\":\"message_stop\",\"safeguard_results\":{\"stage\":\"stop\"}}\n\n";
   const char *stream_req = "{\"model\":\"ignored\",\"max_tokens\":64,\"stream\":true,"
                            "\"safeguards\":{\"mode\":\"auto\"},"
                            "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
   emit_capture_t cap = {0};
   assert(messages_stream(stream_req, cap_emit, &cap) == 0);
   sent = parse(g_last_body);
   sg = cJSON_GetObjectItemCaseSensitive(sent, "safeguards");
   assert(cJSON_IsObject(sg) &&
          !strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sg, "mode")), "auto"));
   cJSON_Delete(sent);
   int saw_start = 0, saw_standalone = 0, saw_delta = 0, saw_stop = 0;
   for (int i = 0; i < cap.count; i++)
   {
      if (!strcmp(cap.events[i], "message_start"))
      {
         cJSON *ev = parse(cap.data[i]);
         cJSON *msg = cJSON_GetObjectItemCaseSensitive(ev, "message");
         cJSON *msgr = cJSON_GetObjectItemCaseSensitive(msg, "safeguard_results");
         assert(cJSON_IsObject(msgr) &&
                !strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msgr, "stage")),
                        "start"));
         cJSON_Delete(ev);
         saw_start = 1;
      }
      else if (!strcmp(cap.events[i], "safeguard_results"))
      {
         assert(strstr(cap.data[i], "\"decision\":\"allow\""));
         saw_standalone = 1;
      }
      else if (!strcmp(cap.events[i], "message_delta"))
      {
         cJSON *ev = parse(cap.data[i]);
         cJSON *top = cJSON_GetObjectItemCaseSensitive(ev, "safeguard_results");
         cJSON *d = cJSON_GetObjectItemCaseSensitive(ev, "delta");
         cJSON *inner = cJSON_GetObjectItemCaseSensitive(d, "safeguard_results");
         assert(cJSON_IsArray(top) && cJSON_GetArraySize(top) == 1);
         assert(cJSON_IsObject(inner) &&
                cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(inner, "inner")));
         cJSON_Delete(ev);
         saw_delta = 1;
      }
      else if (!strcmp(cap.events[i], "message_stop"))
      {
         cJSON *ev = parse(cap.data[i]);
         cJSON *ssgr = cJSON_GetObjectItemCaseSensitive(ev, "safeguard_results");
         assert(cJSON_IsObject(ssgr) &&
                !strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ssgr, "stage")),
                        "stop"));
         cJSON_Delete(ev);
         saw_stop = 1;
      }
   }
   assert(saw_start && saw_standalone && saw_delta && saw_stop);

   /* 3. Non-Anthropic providers must not receive Anthropic-only safeguards. */
   reset_capture();
   g_driver = &openai;
   assert(messages_buffered(buffered_req, response, sizeof response) == 200);
   sent = parse(g_last_body);
   assert(cJSON_GetObjectItemCaseSensitive(sent, "safeguards") == NULL);
   cJSON_Delete(sent);
   reset_capture();
   PASS("anthropic_safeguards_passthrough");
}

static void test_messages_gemini_oauth_uses_headless(void)
{
   const char *req = "{\"model\":\"gemini:gemini-4-neon\",\"max_tokens\":32,"
                     "\"messages\":[{\"role\":\"user\",\"content\":\"Reply with exactly OK\"}]}";
   char response[4096];

   /* 1. Buffered /v1/messages dispatches gemini-oauth via gemini_headless_run without HTTP. */
   reset_capture();
   snprintf(g_agent_auth_type, sizeof(g_agent_auth_type), "gemini-oauth");
   snprintf(g_agent_backend, sizeof(g_agent_backend), "%s", AGENT_BACKEND_PROVIDER_CLI);
   snprintf(g_agent_cli_kind, sizeof(g_agent_cli_kind), "gemini");
   assert(messages_buffered(req, response, sizeof response) == 200);
   assert(g_gemini_headless_calls == 1);
   assert(g_post_count == 0);
   assert(strstr(response, "\"text\":\"OK\"") != NULL);

   /* 2. Streaming /v1/messages dispatches gemini-oauth via gemini_headless_run without HTTP. */
   reset_capture();
   snprintf(g_agent_auth_type, sizeof(g_agent_auth_type), "gemini-oauth");
   snprintf(g_agent_backend, sizeof(g_agent_backend), "%s", AGENT_BACKEND_PROVIDER_CLI);
   snprintf(g_agent_cli_kind, sizeof(g_agent_cli_kind), "gemini");
   emit_capture_t cap = {0};
   assert(messages_stream(req, cap_emit, &cap) == 0);
   assert(g_gemini_headless_calls == 1);
   assert(g_post_count == 0);
   int saw_text = 0, saw_stop = 0, saw_srv_tool = 0, saw_srv_res = 0, saw_delta_usage = 0;
   for (int i = 0; i < cap.count; i++)
   {
      if (!strcmp(cap.events[i], "content_block_start") &&
          strstr(cap.data[i], "\"type\":\"server_tool_use\"") &&
          strstr(cap.data[i], "\"name\":\"code_execution\""))
         saw_srv_tool = 1;
      if (!strcmp(cap.events[i], "content_block_start") &&
          strstr(cap.data[i], "\"type\":\"code_execution_tool_result\"") &&
          strstr(cap.data[i], "\"stdout\":\"hi\\n\""))
         saw_srv_res = 1;
      if (!strcmp(cap.events[i], "content_block_delta") && strstr(cap.data[i], "\"text\":\"OK\""))
         saw_text = 1;
      if (!strcmp(cap.events[i], "message_delta"))
         saw_delta_usage = strstr(cap.data[i], "\"input_tokens\":12") &&
                           strstr(cap.data[i], "\"cache_read_input_tokens\":88") &&
                           strstr(cap.data[i], "\"output_tokens\":3");
      if (!strcmp(cap.events[i], "message_stop"))
         saw_stop = 1;
   }
   assert(saw_srv_tool && saw_srv_res && saw_text && saw_delta_usage && saw_stop);
   /* 3. Headless failure surfaces error and never falls back to unauthenticated HTTP. */
   reset_capture();
   snprintf(g_agent_auth_type, sizeof(g_agent_auth_type), "gemini-oauth");
   snprintf(g_agent_backend, sizeof(g_agent_backend), "%s", AGENT_BACKEND_PROVIDER_CLI);
   snprintf(g_agent_cli_kind, sizeof(g_agent_cli_kind), "gemini");
   g_gemini_headless_fail = 1;
   assert(messages_buffered(req, response, sizeof response) == 502 &&
          g_gemini_headless_calls == 1 && g_post_count == 0 &&
          strstr(response, "gemini-oauth credential not found") != NULL);
   reset_capture();
   PASS("messages_gemini_oauth_uses_headless");
}

static void test_messages_returns_400_prompt_too_long_on_overflow(void)
{
   reset_capture();
   delegate_driver_t openai = {.name = "openai"};
   g_driver = &openai;
   g_agent_context_window = 262144;
   g_response_status = 400;
   g_response_body =
       "{\"error\":{\"message\":\"This model's maximum context length is 262144 tokens: "
       "the request (265526 tokens) exceeds the available context size (262144 tokens)\","
       "\"type\":\"invalid_request_error\",\"code\":\"context_length_exceeded\","
       "\"n_prompt_tokens\":265526,\"n_ctx\":262144}}";

   char response[4096];
   int st = messages_buffered("{\"model\":\"primary\",\"max_tokens\":32,"
                              "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}",
                              response, sizeof response);
   assert(st == 400);
   assert(strstr(response, "\"type\":\"invalid_request_error\"") != NULL);
   /* Reports effective input maximum (262144 - 16384 = 245760) so Claude Code
    * trims enough history to leave output headroom for compaction summaries. */
   assert(strstr(response, "prompt is too long: 265526 tokens > 245760 maximum") != NULL);

   /* Radiance KV-pool exhaustion returns HTTP 500 with "no room in the context". */
   g_response_status = 500;
   g_response_body = "{\"error\":{\"message\":\"the engine failed this request: it leaves no room "
                     "in the context (pool or table exhausted)\",\"type\":\"internal_server_error\""
                     "}}";
   st = messages_buffered("{\"model\":\"primary\",\"max_tokens\":32,"
                          "\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}",
                          response, sizeof response);
   assert(st == 400);
   assert(strstr(response, "\"type\":\"invalid_request_error\"") != NULL);
   assert(strstr(response, "prompt is too long") != NULL);

   reset_capture();
   g_driver = NULL;
   PASS("messages_returns_400_prompt_too_long_on_overflow");
}

static void test_messages_tokcal_and_headroom(void)
{
   agent_t ag = {0};
   snprintf(ag.name, sizeof(ag.name), "qwen4-test");
   snprintf(ag.model, sizeof(ag.model), "qwen4-unbound-iq6r");
   ag.middleware.context_window = 262144;
   ag.max_tokens = 8192;

   aimee_request_t req = {0};
   req.has_max_tokens = 1;
   req.max_tokens = 16384;
   assert(messages_effective_context_window(&req, &ag) == 262144 - 16384);

   int has = 0;
   double def = messages_tokcal_ratio(&ag, &has);
   assert(!has && def > 1.3 && def < 1.4);

   /* Observe real upstream prompt_tokens = 2000 for raw_est = 1000 -> ratio 2.0 */
   messages_tokcal_observe(&ag, 1000, 2000, 0);
   double r1 = messages_tokcal_ratio(&ag, &has);
   assert(has && r1 > 1.99 && r1 < 2.01);

   /* Overflow observation with higher ratio (2.5) jumps immediately upward. */
   messages_tokcal_observe(&ag, 1000, 2500, 1);
   double r2 = messages_tokcal_ratio(&ag, &has);
   assert(has && r2 > 2.49 && r2 < 2.51);

   assert(messages_parse_overflow_prompt_tokens(
              "{\"error\":{\"code\":\"context_length_exceeded\",\"n_prompt_tokens\":265526}}") ==
          265526);
   PASS("messages_tokcal_and_headroom");
}

static void test_short_utility_request_skips_host_policy_and_memory_stages(void)
{
   agent_t ag = {0};
   snprintf(ag.name, sizeof(ag.name), "qwen4");
   snprintf(ag.model, sizeof(ag.model), "qwen4-unbound-iq6r");
   ag.max_tokens = 8192;

   char error[128] = {0};
   aimee_request_t classifier = {0};
   const char *classifier_body = "{\"model\":\"qwen4-unbound-iq6r\",\"max_tokens\":64,"
                                 "\"system\":\"You are a security classifier.\","
                                 "\"messages\":[{\"role\":\"user\",\"content\":\"ls\"}]}";
   assert(!messages_prepare_request(classifier_body, &ag, 0, &classifier, error, sizeof error));
   assert(messages_is_short_utility_request(&classifier));
   assert(classifier.reasoning_effort == AIMEE_EFFORT_NONE);
   assert(classifier.n_system == 1);
   aimee_request_free(&classifier);

   aimee_request_t with_tools = {0};
   const char *tools_body = "{\"model\":\"qwen4-unbound-iq6r\",\"max_tokens\":64,"
                            "\"tools\":[{\"name\":\"bash\",\"description\":\"run\",\"input_"
                            "schema\":{\"type\":\"object\"}}],"
                            "\"messages\":[{\"role\":\"user\",\"content\":\"ls\"}]}";
   assert(!messages_prepare_request(tools_body, &ag, 0, &with_tools, error, sizeof error));
   assert(!messages_is_short_utility_request(&with_tools));
   aimee_request_free(&with_tools);

   aimee_request_t normal = {0};
   const char *normal_body = "{\"model\":\"qwen4-unbound-iq6r\",\"max_tokens\":2048,"
                             "\"system\":\"You are a coding assistant.\","
                             "\"messages\":[{\"role\":\"user\",\"content\":\"hello\"}]}";
   assert(!messages_prepare_request(normal_body, &ag, 0, &normal, error, sizeof error));
   assert(!messages_is_short_utility_request(&normal));
   aimee_request_free(&normal);

   PASS("short_utility_request_skips_host_policy_and_memory_stages");
}

int main(void)
{
   test_parity_header_refusal();
   test_native_empty_assistant_projection_requires_capture();
   test_native_provenance_is_rechecked_at_actual_egress();
   test_canonical_economizer_restore_resends_once();
   test_native_count_admits_before_dispatch();
   test_count_uses_owned_model_and_history();
   test_native_alias_uses_provider_model();
   test_unknown_usage_has_no_anthropic_success_projection();
   test_explicit_unknown_model_is_rejected();
   test_messages_stream_anthropic_reasoning_metrics();
   test_native_ir_fragmentation_and_persistence();
   test_native_ir_preframe_transport_error();
   test_native_ir_refuses_incomplete_and_invalid_streams();
   test_native_response_retains_all_typed_blocks_and_long_tools();
   test_invalid_native_response_never_uses_legacy_parser();
   test_messages_buffered_anthropic_preserves_request_shape();
   test_messages_buffered_anthropic_parity_passthrough();
   test_native_beta_query();
   test_native_transport_headers();
   test_native_admission_failure_sends_no_provider_request();
   test_native_host_guidance_retains_client_cache();
   test_messages_native_frame_retains_exact_bytes();
   test_messages_buffered_anthropic_strips_stream_false_path();
   test_messages_stream_anthropic_preserves_request_shape();
   test_foreign_ingress_cannot_fall_back_from_ir();
   test_messages_buffered_openai_family_translates();
   test_messages_buffered_system_prompt_driver_no_duplicate_system();
   test_messages_buffered_capability_does_not_override_wire();
   test_messages_stream_openai_family_translates();
   test_same_wire_chat_stream_options_keep_exact_client_bytes();
   test_native_opening_usage_requires_observed_pair();
   test_chat_assembly_retains_tools_reasoning_and_usage();
   test_messages_stream_chatgpt_buffered_replays_responses();
   test_proof_gated_ingress_wire_parity();
   test_memory_refusal_blocks_provider_dispatch();
   test_durable_receipt_refusal_blocks_buffered_and_streamed();
   test_count_tokens_validates_request_shape();
   test_messages_buffered_rejects_missing_messages();
   test_anthropic_safeguards_passthrough();
   test_messages_gemini_oauth_uses_headless();
   test_messages_returns_400_prompt_too_long_on_overflow();
   test_messages_tokcal_and_headroom();
   test_short_utility_request_skips_host_policy_and_memory_stages();
   printf("anthropic_http: OK\n");
   return 0;
}

/* Configuration is readable, modules are unspecified (-1) so the environment
 * default decides, economizer is on, and the P5 injection opt-in is off. */
int config_present(void)
{
   return 1;
}

int config_module_governance(void)
{
   return -1;
}

int config_ingress_preinject_anthropic_enabled(void)
{
   return 0;
}
