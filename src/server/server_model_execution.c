/* One canonical provider-step executor shared by the HTTP frontends. Native
 * body construction/transport/admission are one external boundary; intermediate
 * policy, reduction, persistence and cache hooks use Request/Response IR. */
#include "server_model_execution.h"
#include "agent_request_build.h"
#include "agent_config.h"
#include "config.h"
#include "gateway_mutate_wire.h"
#include "server_http_identity.h"
#include "server_responses_stream.h"
#include "wire_fence.h"
#include "http_retry.h"
#include "gw_stage_governance.h"
#include <aimee/gateway/gateway_policy.h>
#include "gw_stage_completion.h"
#include "agent_response_projection.h"
#include <aimee/delegates/delegate_driver.h>
#include <aimee/translation/aimee_backend.h>
#include <aimee/translation/aimee_frontend.h>
#include <aimee/ir/session_event.h>
#include <aimee/tools/agent_tools.h>
#include "provider_cli_adapter.h"
#include "gemini_headless.h"
#include "vibe_headless.h"
#include "cJSON.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

/* Standalone unit tests may link server_model_execution.o without gemini_headless.o
 * or aimee_ir_serve.o. */
extern int gemini_headless_run(const provider_cli_cfg_t *cfg, agent_result_t *out)
    __attribute__((weak));
extern int gemini_headless_run_stream(const provider_cli_cfg_t *cfg,
                                      const gemini_headless_stream_cb_t *stream,
                                      agent_result_t *out) __attribute__((weak));
extern int vibe_headless_run(const provider_cli_cfg_t *cfg, agent_result_t *out)
    __attribute__((weak));
extern int vibe_headless_run_stream(const provider_cli_cfg_t *cfg,
                                    const gemini_headless_stream_cb_t *stream, agent_result_t *out)
    __attribute__((weak));
extern server_responses_direct_t *server_responses_direct_new(server_responses_stream_t *stream,
                                                              const char *id, const char *model,
                                                              long created) __attribute__((weak));
extern void server_responses_direct_on_text(const char *delta, void *ctx) __attribute__((weak));
extern void server_responses_direct_on_thinking(const char *delta, void *ctx) __attribute__((weak));
extern void server_responses_direct_on_tool(const gemini_headless_tool_event_t *ev, void *ctx)
    __attribute__((weak));
extern void server_responses_direct_on_keepalive(void *ctx) __attribute__((weak));
extern void server_responses_direct_flush(server_responses_direct_t *direct) __attribute__((weak));
extern int agent_uses_native_memory(const void *agent) __attribute__((weak));
extern const char *agent_reasoning_effort(const void *agent) __attribute__((weak));
extern void aimee_ir_append_native_headers(char *extra, size_t cap, const char *persona,
                                           const char *role) __attribute__((weak));

int server_model_uses_gemini_headless(const agent_t *agent)
{
   if (!agent)
      return 0;
   if (strcmp(agent->auth_type, "gemini-oauth") == 0)
      return 1;
   return strcmp(agent->backend, AGENT_BACKEND_PROVIDER_CLI) == 0 &&
          strcmp(agent->cli_kind, "gemini") == 0;
}

int server_model_uses_vibe_headless(const agent_t *agent)
{
   if (!agent)
      return 0;
   if (strcmp(agent->auth_type, "vibe-oauth") == 0)
      return 1;
   return strcmp(agent->backend, AGENT_BACKEND_PROVIDER_CLI) == 0 &&
          strcmp(agent->cli_kind, "vibe") == 0 && !agent->endpoint[0] &&
          strcmp(agent->auth_type, "bearer") != 0 && strcmp(agent->auth_type, "x-api-key") != 0;
}

int server_model_governance_enabled(void)
{
   int tri = config_present() ? config_module_governance() : -1;
   return config_module_enabled(tri, gw_response_governance_enabled());
}

static int server_model_post_ir(const agent_t *agent, aimee_request_t *request, aimee_wire_t wire,
                                const char *url, const char *auth, const char *headers,
                                char **reply, aimee_anthropic_replay_t *replay, char *error,
                                size_t capacity, const server_model_execution_options_t *options,
                                server_responses_stream_t *stream,
                                aimee_response_t *streamed_response)
{
   /* Completion repair may append a governed tool call after the answer. Its
    * existing owner requires buffering before any response is projected. */
   int base_can_stream =
       !server_model_governance_enabled() && !gw_ir_response_completion_armed(request) &&
       !agent_tools_module_native_requires_buffered_v1(request->tools, (size_t)request->n_tools);
   int incremental = stream && options && options->stream_post && wire == AIMEE_WIRE_RESPONSES &&
                     base_can_stream && !gateway_prevent_subagents_enabled();
   int chat_incremental = !incremental && options && options->chat_stream &&
                          options->chat_stream_post &&
                          (wire == AIMEE_WIRE_OPENAI_CHAT || wire == AIMEE_WIRE_ANTHROPIC ||
                           wire == AIMEE_WIRE_RESPONSES) &&
                          base_can_stream;
   if (chat_incremental && gateway_prevent_subagents_enabled())
      options->chat_stream->suppress_tool = gateway_is_subagent_tool_name;
   if (incremental || chat_incremental)
      request->stream = 1;
   char *body = agent_render_gateway_request_ir(agent, request, wire);
   if (body && options && options->request_body_patch)
      body = options->request_body_patch(body, wire, options->request_body_patch_context);
   if (!body)
   {
      snprintf(error, capacity, "the selected provider cannot represent the canonical request");
      return SERVER_MODEL_RENDER_REFUSED;
   }
   wire_fence_route_t route = wire == AIMEE_WIRE_ANTHROPIC   ? WIRE_FENCE_ANTHROPIC_MESSAGES
                              : wire == AIMEE_WIRE_RESPONSES ? WIRE_FENCE_OPENAI_RESPONSES
                                                             : WIRE_FENCE_OPENAI_CHAT;
   wire_fence_t *snapshot = NULL;
   wire_fence_bytes_t bytes;
   if (wire_fence_select(econ_mode_current() != ECON_MODE_OFF, route, body, strlen(body), &snapshot,
                         &bytes))
   {
      snprintf(error, capacity, "%s", wire_fence_last_error());
      free(body);
      return HTTP_RETRY_ADMISSION_REFUSED;
   }
   if (options && options->before_send && options->before_send(options->before_send_context))
   {
      wire_fence_destroy(snapshot);
      free(body);
      return SERVER_MODEL_PREFLIGHT_REFUSED;
   }
   if (wire == AIMEE_WIRE_ANTHROPIC &&
       aimee_anthropic_replay_prepare(bytes.data, bytes.len, replay))
   {
      wire_fence_destroy(snapshot);
      free(body);
      snprintf(error, capacity, "cannot bind native replay prefix");
      return SERVER_MODEL_RENDER_REFUSED;
   }
   int attempts = options && options->retry_attempts > 0 ? options->retry_attempts : 1;
   int base = options ? options->retry_base_ms : 0;
   int maximum = options ? options->retry_max_ms : 0;
   int status = -1;
   if (incremental)
   {
      status =
          options->stream_post(stream, url, auth, bytes.data, bytes.len, headers, agent->provider,
                               agent->model, agent->timeout_ms, streamed_response);
   }
   else if (chat_incremental)
   {
      int delay_ms = base > 0 ? base : 500;
      int max_ms = maximum > 0 ? maximum : 8000;
      for (int attempt = 0; attempt < attempts; ++attempt)
      {
         if (attempt > 0)
         {
            free(options->chat_stream->fallback_body);
            options->chat_stream->fallback_body = NULL;
            usleep((useconds_t)delay_ms * 1000u);
            delay_ms *= 2;
            if (delay_ms > max_ms)
               delay_ms = max_ms;
         }
         status = options->chat_stream_post(options->chat_stream, wire, url, auth, bytes.data,
                                            bytes.len, headers, agent->provider, agent->model,
                                            agent->timeout_ms, streamed_response);
         int retryable =
             status != HTTP_RETRY_ADMISSION_REFUSED &&
             (status <= 0 || status == 429 || status == 502 || status == 503 || status == 504);
         if (!retryable || options->chat_stream->used)
            break;
      }
   }
   else
   {
      status = wire_fence_post(url, auth, bytes.data, bytes.len, reply, agent->timeout_ms, headers,
                               attempts, base, maximum, agent->provider, agent->model, NULL, route);
   }
   wire_fence_destroy(snapshot);
   free(body);
   if (status == HTTP_RETRY_ADMISSION_REFUSED)
      snprintf(error, capacity, "%s", wire_fence_last_error());
   return status;
}

static int server_model_error_is_unreadable_media(const char *reply)
{
   if (!reply || !reply[0])
      return 0;
   return strstr(reply, "the media could not be used") != NULL ||
          strstr(reply, "could not read the stream headers") != NULL ||
          strstr(reply, "Could not process image") != NULL ||
          strstr(reply, "invalid_image") != NULL || strstr(reply, "image data is invalid") != NULL;
}

int server_model_error_is_media_limit(const char *reply)
{
   if (!reply || !reply[0])
      return 0;
   return strstr(reply, "num of image is larger than the limit") != NULL ||
          strstr(reply, "too many images") != NULL ||
          strstr(reply, "maximum number of images") != NULL ||
          strstr(reply, "exceeds the maximum number of images") != NULL ||
          strstr(reply, "exceeded the maximum number of images") != NULL ||
          strstr(reply, "image count exceeds") != NULL ||
          (strstr(reply, "number of images") != NULL &&
           (strstr(reply, "limit") != NULL || strstr(reply, "maximum") != NULL ||
            strstr(reply, "exceed") != NULL));
}

static int tool_result_array_item_is_media(const cJSON *el)
{
   if (!cJSON_IsObject(el))
      return 0;
   const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(el, "type"));
   if (!t)
      return 0;
   return strcmp(t, "image") == 0 || strcmp(t, "image_url") == 0 || strcmp(t, "file") == 0 ||
          strcmp(t, "document") == 0 || strcmp(t, "input_image") == 0 ||
          strcmp(t, "input_audio") == 0;
}

static int tool_result_ir_item_is_media(const cJSON *el)
{
   if (!cJSON_IsObject(el))
      return 0;
   const char *k = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(el, "kind"));
   return k && (strcmp(k, "image") == 0 || strcmp(k, "document") == 0);
}

static int server_model_count_media_blocks(const aimee_request_t *request)
{
   if (!request || !request->messages || request->n_messages <= 0)
      return 0;
   int total = 0;
   for (int i = 0; i < request->n_messages; ++i)
   {
      const aimee_message_t *m = &request->messages[i];
      for (int j = 0; j < m->n_blocks; ++j)
      {
         const aimee_block_t *b = &m->blocks[j];
         if (b->type == AIMEE_BLK_IMAGE || b->type == AIMEE_BLK_DOCUMENT)
            total++;
         else if (b->type == AIMEE_BLK_TOOL_RESULT && cJSON_IsArray(b->tool_result))
         {
            const cJSON *el = NULL;
            cJSON_ArrayForEach(el, b->tool_result)
            {
               if (tool_result_array_item_is_media(el))
                  total++;
            }
         }
         else if (b->type == AIMEE_BLK_TOOL_RESULT && cJSON_IsObject(b->tool_result))
         {
            const cJSON *ir_arr =
                cJSON_GetObjectItemCaseSensitive(b->tool_result, "$aimee_ir_blocks");
            if (cJSON_IsArray(ir_arr))
            {
               const cJSON *el = NULL;
               cJSON_ArrayForEach(el, ir_arr)
               {
                  if (tool_result_ir_item_is_media(el))
                     total++;
               }
            }
         }
      }
   }
   return total;
}

int server_model_prune_media_blocks(aimee_request_t *request, int keep_newest,
                                    const char *placeholder)
{
   if (!request || !request->messages || request->n_messages <= 0)
      return 0;
   int total = server_model_count_media_blocks(request);
   if (total <= 0)
      return 0;
   int to_drop = (keep_newest > 0 && total > keep_newest) ? (total - keep_newest) : total;
   const char *note_text =
       (placeholder && placeholder[0]) ? placeholder : "[unreadable media attachment omitted]";
   int replaced = 0;
   for (int i = 0; i < request->n_messages && replaced < to_drop; ++i)
   {
      aimee_message_t *m = &request->messages[i];
      int msg_changed = 0;
      for (int j = 0; j < m->n_blocks && replaced < to_drop; ++j)
      {
         aimee_block_t *b = &m->blocks[j];
         if (b->type == AIMEE_BLK_IMAGE || b->type == AIMEE_BLK_DOCUMENT)
         {
            free(b->media_type);
            b->media_type = NULL;
            free(b->media_ref);
            b->media_ref = NULL;
            cJSON_Delete(b->raw);
            b->raw = NULL;
            free(b->text);
            b->text = strdup(note_text);
            b->type = AIMEE_BLK_TEXT;
            replaced++;
            msg_changed = 1;
         }
         else if (b->type == AIMEE_BLK_TOOL_RESULT && cJSON_IsArray(b->tool_result))
         {
            for (cJSON *el = b->tool_result->child, *next = NULL; el && replaced < to_drop;
                 el = next)
            {
               next = el->next;
               if (!tool_result_array_item_is_media(el))
                  continue;
               cJSON *note = cJSON_CreateObject();
               if (!note)
                  continue;
               cJSON_AddStringToObject(note, "type", "text");
               cJSON_AddStringToObject(note, "text", note_text);
               cJSON_ReplaceItemViaPointer(b->tool_result, el, note);
               cJSON_Delete(b->raw);
               b->raw = NULL;
               replaced++;
               msg_changed = 1;
            }
         }
         else if (b->type == AIMEE_BLK_TOOL_RESULT && cJSON_IsObject(b->tool_result))
         {
            cJSON *ir_arr = cJSON_GetObjectItemCaseSensitive(b->tool_result, "$aimee_ir_blocks");
            if (cJSON_IsArray(ir_arr))
            {
               for (cJSON *el = ir_arr->child, *next = NULL; el && replaced < to_drop; el = next)
               {
                  next = el->next;
                  if (!tool_result_ir_item_is_media(el))
                     continue;
                  cJSON *note = cJSON_CreateObject();
                  if (!note)
                     continue;
                  cJSON_AddStringToObject(note, "kind", "text");
                  cJSON_AddStringToObject(note, "text", note_text);
                  cJSON_ReplaceItemViaPointer(ir_arr, el, note);
                  cJSON_Delete(b->raw);
                  b->raw = NULL;
                  replaced++;
                  msg_changed = 1;
               }
            }
         }
      }
      if (msg_changed)
      {
         cJSON_Delete(m->raw);
         m->raw = NULL;
      }
   }
   if (replaced > 0)
   {
      cJSON_Delete(request->raw);
      request->raw = NULL;
      free(request->raw_bytes);
      request->raw_bytes = NULL;
      request->raw_length = 0;
      request->mutated = 1;
   }
   return replaced;
}

int server_model_execute_prepared(const agent_t *agent, aimee_request_t *request,
                                  aimee_response_t *out, char *error, size_t capacity,
                                  const server_model_execution_options_t *options)
{
   server_responses_stream_t *stream = options ? options->stream : NULL;
   int preserve_messages = options && options->preserve_messages;
   memset(out, 0, sizeof *out);
   snprintf(error, capacity, "canonical provider request failed");
   if (!agent || aimee_ir_request_admit(request))
      return -1;
   if (request->reasoning_effort == AIMEE_EFFORT_UNSET && agent_reasoning_effort)
   {
      const char *default_effort = agent_reasoning_effort(agent);
      if (default_effort && default_effort[0])
         (void)aimee_ir_effort_parse(default_effort, &request->reasoning_effort);
   }
   int gemini_headless = server_model_uses_gemini_headless(agent);
   int vibe_headless = !gemini_headless && server_model_uses_vibe_headless(agent);
   int cli_headless = gemini_headless || vibe_headless;
   const delegate_driver_t *driver = NULL;
   char url[MAX_ENDPOINT_LEN + 64] = "", auth[MAX_API_KEY_LEN + 32] = "", headers[2048] = "";
   aimee_wire_t wire = AIMEE_WIRE_OPENAI_CHAT;
   if (!cli_headless)
   {
      delegate_drivers_init();
      driver = delegate_driver_get(agent->provider);
      if (!driver || delegate_build_url(driver, agent, url, sizeof url))
      {
         snprintf(error, capacity, "upstream model provider or endpoint is unavailable");
         return SERVER_MODEL_CONNECTION_UNAVAILABLE;
      }
      if (agent_resolve_auth_headers(agent, auth, sizeof auth, headers, sizeof headers))
      {
         const char *why = agent_request_auth_error();
         snprintf(error, capacity, "%s", why ? why : "upstream model credentials are unavailable");
         return SERVER_MODEL_CONNECTION_UNAVAILABLE;
      }
      if (agent_uses_native_memory && agent_uses_native_memory(agent) &&
          aimee_ir_append_native_headers)
         aimee_ir_append_native_headers(headers, sizeof headers, NULL, NULL);
      wire = (driver->name && !strcmp(driver->name, "anthropic")) ? AIMEE_WIRE_ANTHROPIC
             : strstr(url, "/responses")                          ? AIMEE_WIRE_RESPONSES
                                                                  : AIMEE_WIRE_OPENAI_CHAT;
      if (options && options->connection &&
          options->connection(agent, wire, url, sizeof url, headers, sizeof headers))
      {
         snprintf(error, capacity, "upstream model transport metadata is unavailable");
         return SERVER_MODEL_CONNECTION_UNAVAILABLE;
      }
      if (options && options->responses_stream)
         request->stream = wire == AIMEE_WIRE_RESPONSES;
   }
   gw_mutate_ctx_t mutation;
   gw_mutate_ctx_init(&mutation);
   cJSON *container = NULL;
   if (!preserve_messages && gw_mutate_upstream_ok(wire == AIMEE_WIRE_ANTHROPIC))
   {
      container = cJSON_CreateObject();
      cJSON *history = aimee_ir_request_history_json(request);
      if (!container || !history || !cJSON_AddItemToObject(container, "messages", history))
      {
         cJSON_Delete(history);
         cJSON_Delete(container);
         return SERVER_MODEL_HISTORY_REFUSED;
      }
      gw_buffered_mutate(container, "messages", request->model, "",
                         server_http_identity_session_hdr(), server_http_identity_bearer(),
                         server_http_identity_principal(), &mutation);
      if (mutation.mutated && aimee_ir_request_history_replace(
                                  request, cJSON_GetObjectItemCaseSensitive(container, "messages")))
         goto refused;
   }
   if (options && options->admitted)
      options->admitted(request);
   if (options && options->cache_read)
   {
      int cached =
          options->cache_read(agent, request, out, error, capacity, options->cache_context);
      if (cached)
      {
         cJSON_Delete(container);
         gw_mutate_ctx_free(&mutation);
         return cached > 0 ? 0 : -1;
      }
   }
   int rc = 0;
   if (cli_headless)
   {
      cJSON_Delete(container);
      gw_mutate_ctx_free(&mutation);
      int (*const run_fn)(const provider_cli_cfg_t *, agent_result_t *) =
          vibe_headless ? vibe_headless_run : gemini_headless_run;
      int (*const run_stream_fn)(const provider_cli_cfg_t *, const gemini_headless_stream_cb_t *,
                                 agent_result_t *) =
          vibe_headless ? vibe_headless_run_stream : gemini_headless_run_stream;
      if (!run_fn && !run_stream_fn)
      {
         snprintf(error, capacity, "%s headless runtime is unavailable",
                  vibe_headless ? "vibe" : "gemini");
         return SERVER_MODEL_CONNECTION_UNAVAILABLE;
      }
      provider_cli_cfg_t cli_cfg = {0};
      agent_result_t cli_out = {0};
      cli_cfg.agent = agent;
      cli_cfg.canonical_request = request;
      int run_rc;
      server_responses_direct_t *(*const direct_new_fn)(server_responses_stream_t *, const char *,
                                                        const char *, long) =
          server_responses_direct_new;
      void (*const direct_flush_fn)(server_responses_direct_t *) = server_responses_direct_flush;
      if (stream && stream->emit && stream->message_id && run_stream_fn && direct_new_fn &&
          direct_flush_fn)
      {
         const char *resp_model =
             (stream->model && stream->model[0])
                 ? stream->model
                 : (request->model && request->model[0] ? request->model : agent->model);
         server_responses_direct_t *direct =
             direct_new_fn(stream, stream->message_id, resp_model,
                           stream->created ? stream->created : (long)time(NULL));
         if (direct)
         {
            gemini_headless_stream_cb_t gstream = {0};
            gstream.on_text = server_responses_direct_on_text;
            gstream.on_thinking = server_responses_direct_on_thinking;
            gstream.on_tool = server_responses_direct_on_tool;
            gstream.on_keepalive = server_responses_direct_on_keepalive;
            gstream.ctx = direct;
            run_rc = run_stream_fn(&cli_cfg, &gstream, &cli_out);
            direct_flush_fn(direct);
            stream->direct = direct;
            stream->direct_streamed = 1;
         }
         else
            run_rc = run_stream_fn(&cli_cfg, NULL, &cli_out);
      }
      else if (options && (options->on_keepalive || options->on_text || options->on_thinking) &&
               run_stream_fn)
      {
         gemini_headless_stream_cb_t gstream = {0};
         gstream.on_text = options->on_text;
         gstream.on_thinking = options->on_thinking;
         gstream.on_keepalive = options->on_keepalive;
         gstream.ctx = options->keepalive_context;
         run_rc = run_stream_fn(&cli_cfg, &gstream, &cli_out);
      }
      else if (run_fn)
         run_rc = run_fn(&cli_cfg, &cli_out);
      else
         run_rc = run_stream_fn(&cli_cfg, NULL, &cli_out);
      if (run_rc != 0 || !cli_out.success)
      {
         snprintf(error, capacity, "%s",
                  cli_out.error[0] ? cli_out.error : "gemini headless execution failed");
         if (options && options->native_error)
            options->native_error(502, error, options->error_context);
         aimee_response_free(&cli_out.canonical_response);
         return -1;
      }
      *out = cli_out.canonical_response;
      memset(&cli_out.canonical_response, 0, sizeof(cli_out.canonical_response));
   }
   else
   {
      char *reply = NULL;
      aimee_anthropic_replay_t replay = {0};
      server_chat_stream_t *chat_stream = options ? options->chat_stream : NULL;
      int status = server_model_post_ir(agent, request, wire, url, auth, headers, &reply, &replay,
                                        error, capacity, options, stream, out);
      if (chat_stream && !chat_stream->used && chat_stream->fallback_body)
      {
         reply = chat_stream->fallback_body;
         chat_stream->fallback_body = NULL;
      }
      int streamed_post = (stream && stream->used) || (chat_stream && chat_stream->used);
      for (int media_retry = 0; media_retry < 2 && !streamed_post && status == 400 && reply;
           ++media_retry)
      {
         int is_limit = server_model_error_is_media_limit(reply);
         int is_unreadable = !is_limit && server_model_error_is_unreadable_media(reply);
         if (!is_limit && !is_unreadable)
            break;
         int keep_newest = (is_limit && media_retry == 0) ? 16 : 0;
         const char *placeholder = is_limit ? "[older media attachment omitted]"
                                            : "[unreadable media attachment omitted]";
         if (server_model_prune_media_blocks(request, keep_newest, placeholder) <= 0)
            break;
         if (options && options->cache_invalidate)
            options->cache_invalidate(options->cache_context);
         free(reply);
         reply = NULL;
         if (chat_stream)
         {
            free(chat_stream->fallback_body);
            chat_stream->fallback_body = NULL;
         }
         status = server_model_post_ir(agent, request, wire, url, auth, headers, &reply, &replay,
                                       error, capacity, options, stream, out);
         if (chat_stream && !chat_stream->used && chat_stream->fallback_body)
         {
            reply = chat_stream->fallback_body;
            chat_stream->fallback_body = NULL;
         }
         streamed_post = (stream && stream->used) || (chat_stream && chat_stream->used);
      }
      if (!streamed_post && status != HTTP_RETRY_ADMISSION_REFUSED &&
          status != SERVER_MODEL_RENDER_REFUSED && status != SERVER_MODEL_PREFLIGHT_REFUSED &&
          container &&
          gw_buffered_after_status(container, "messages", status, &mutation) == GW_POST_RESEND)
      {
         if (options && options->cache_invalidate)
            options->cache_invalidate(options->cache_context);
         free(reply);
         reply = NULL;
         if (aimee_ir_request_history_replace(
                 request, cJSON_GetObjectItemCaseSensitive(container, "messages")))
            goto refused;
         status = server_model_post_ir(agent, request, wire, url, auth, headers, &reply, &replay,
                                       error, capacity, options, stream, out);
         streamed_post = (stream && stream->used) || (chat_stream && chat_stream->used);
      }
      cJSON_Delete(container);
      gw_mutate_ctx_free(&mutation);
      if (status != 200 || (!reply && !streamed_post))
      {
         int terminal_local = status == HTTP_RETRY_ADMISSION_REFUSED ||
                              status == SERVER_MODEL_RENDER_REFUSED ||
                              status == SERVER_MODEL_PREFLIGHT_REFUSED;
         if (!terminal_local)
         {
            if (options && options->upstream_error)
               options->upstream_error(status, reply, error, capacity);
            else
               snprintf(error, capacity, "primary provider call failed with status %d", status);
         }
         if (options && options->native_error && status != 200 && !terminal_local)
            options->native_error(status, reply, options->error_context);
         free(reply);
         return terminal_local ? status : -1;
      }
      rc = streamed_post
               ? 0
               : aimee_backend_parse_wire(reply, strlen(reply), wire, out, error, capacity);
      if (!rc && !streamed_post && reply && options && options->raw_reply)
         options->raw_reply(reply, wire, options->raw_reply_context);
      free(reply);
      if (!rc && wire == AIMEE_WIRE_ANTHROPIC && aimee_anthropic_bind_response(&replay, out))
      {
         aimee_ir_session_fail_capture();
         rc = -1;
         snprintf(error, capacity, "cannot retain native replay binding");
      }
      if (rc)
         return -1;
   }
   aimee_ir_capture_cause_t capture_cause = AIMEE_IR_CAPTURE_CAUSE_NONE;
   if (!(stream && stream->used) &&
       (!out->error_message || (options && options->capture_error_observations)) &&
       aimee_ir_session_emit_buffered_response_checked(out, NULL, &capture_cause))
   {
      /* Once live chat deltas have already been streamed to the client on an
       * HTTP 200 SSE connection, do not abort the completed response (dropping
       * finish_reason) on a transient post-stream session persistence failure.
       * Explicit tool input admission refusals remain fail-closed. */
      if (!(options && options->chat_stream && options->chat_stream->streamed &&
            capture_cause != AIMEE_IR_CAPTURE_CAUSE_INPUT_ADMISSION))
      {
         snprintf(error, capacity, "%s",
                  capture_cause == AIMEE_IR_CAPTURE_CAUSE_INPUT_ADMISSION
                      ? "module tool input admission refused"
                      : "canonical response persistence failed");
         return -1;
      }
   }
   if (options && options->response_projection && options->response_projection(out))
      return -1;
   if (out->error_message)
   {
      snprintf(error, capacity, "%s", out->error_message);
      return -1;
   }
   rc = agent_response_govern(out, server_model_governance_enabled(),
                              gateway_prevent_subagents_enabled(), NULL, 0);
   if (rc >= 0 && !preserve_messages)
      rc = gw_ir_response_run_completion(out, request);
   if (rc < 0)
   {
      snprintf(error, capacity, "canonical response policy or persistence failed");
      return -1;
   }
   if (stream && stream->used &&
       (aimee_responses_frontend_matches(stream->frontend, out) ||
        aimee_ir_session_emit_response(out, stream->message_id)))
   {
      snprintf(error, capacity, "canonical streamed response policy or persistence failed");
      return -1;
   }
   if (options && options->cache_write)
      options->cache_write(agent, out, options->cache_context);
   return 0;
refused:
   cJSON_Delete(container);
   gw_mutate_ctx_free(&mutation);
   snprintf(error, capacity, "canonical economizer history is invalid");
   return SERVER_MODEL_HISTORY_REFUSED;
}
