/* anthropic_http_emit.c: canonical response decoding, rendering, cost
 * accounting, and Anthropic SSE replay helpers split from anthropic_http.c. */
#include "anthropic_http_emit.h"

#include "agent_exec.h"
#include "log.h"
#include <aimee/ir/session_event.h>
#include <aimee/translation/aimee_frontend.h>

#include <stdlib.h>
#include <string.h>

static int driver_is_anthropic_emit(const delegate_driver_t *driver)
{
   return driver && driver->name && strcmp(driver->name, "anthropic") == 0;
}

static aimee_wire_t shadow_provider_wire_emit(const delegate_driver_t *driver)
{
   return driver_is_anthropic_emit(driver) ? AIMEE_WIRE_ANTHROPIC : AIMEE_WIRE_OPENAI_CHAT;
}

int messages_response_projection(const aimee_response_t *response)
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
int messages_decode_response(const char *frame, const delegate_driver_t *driver, int responses_wire,
                             const aimee_anthropic_replay_t *replay, aimee_response_t *out)
{
   char error[160] = "";
   aimee_wire_t wire = responses_wire ? AIMEE_WIRE_RESPONSES : shadow_provider_wire_emit(driver);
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

const char *messages_stop_reason(const aimee_response_t *response)
{
   if (response->stop_reason == AIMEE_STOP_CONTENT_FILTER)
      return "refusal";
   return response->stop_reason == AIMEE_STOP_UNKNOWN && response->raw_stop_reason
              ? response->raw_stop_reason
              : aimee_stop_reason_name(response->stop_reason);
}

cJSON *messages_render_response(const aimee_response_t *response, const char *id, const char *model,
                                int subtract_cached)
{
   aimee_response_t view = *response;
   view.id = (char *)id;
   view.model = (char *)model;
   if (subtract_cached && view.usage_cache_read > 0 && view.usage_in >= view.usage_cache_read)
      view.usage_in -= view.usage_cache_read;
   return anthropic_frontend_render(&view);
}

int messages_emit_json(server_http_sse_event_emit emit, void *context, const char *event,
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

void messages_emit_error_delta(anthropic_stream_state_t *state, const char *id, const char *model,
                               server_http_sse_event_emit emit, void *context, const char *message)
{
   anthropic_stream_state_t local = {0};
   aimee_delta_t error = {.type = AIMEE_DELTA_ERROR, .error_message = message};
   anthropic_delta_emit(&error, state ? state : &local, id, model, emit, context);
}

void messages_record_response_cost(const agent_t *ag, const char *model,
                                   const aimee_response_t *response)
{
   if (!ag || !response || !agent_ingress_accounting_enabled())
      return;
   agent_ingress_record_cost(ag->name, ag->model, model, messages_stop_reason(response),
                             (int)response->usage_in, (int)response->usage_out,
                             (int)response->usage_cache_write, (int)response->usage_cache_read,
                             "anthropic-ingress", response->usage_unobserved ? "unobserved" : NULL);
}

int messages_emit_tool_use_block(const aimee_block_t *block, int block_id,
                                 anthropic_stream_state_t *state, const char *id, const char *model,
                                 server_http_sse_event_emit emit, void *context)
{
   char *arguments = block->tool_input ? cJSON_PrintUnformatted(block->tool_input) : strdup("{}");
   if (!arguments)
      return -1;
   aimee_delta_t d = {.type = AIMEE_DELTA_BLOCK_START,
                      .block_id = block_id,
                      .kind = AIMEE_BLK_TOOL_USE,
                      .tool_id = block->tool_id,
                      .tool_name = block->tool_name};
   int ok = anthropic_delta_emit(&d, state, id, model, emit, context) > 0;
   if (ok)
   {
      d.type = AIMEE_DELTA_BLOCK_DELTA;
      d.tool_args_delta = arguments;
      ok = anthropic_delta_emit(&d, state, id, model, emit, context) > 0;
   }
   if (ok)
   {
      d.type = AIMEE_DELTA_BLOCK_STOP;
      d.tool_args_delta = NULL;
      ok = anthropic_delta_emit(&d, state, id, model, emit, context) > 0;
   }
   free(arguments);
   return ok ? 0 : -1;
}

int messages_emit_terminal_events_ex(const aimee_response_t *response,
                                     server_http_sse_event_emit emit, void *context,
                                     int include_input_usage)
{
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
   if (include_input_usage)
   {
      /* Live-streamed headless turns emit message_start before usage is known,
       * so surface final input/cache usage on message_delta using Anthropic's
       * non-overlapping semantics (input_tokens excludes cache_read_input_tokens). */
      int64_t uncached_in = response->usage_in;
      if (response->usage_cache_read > 0 && uncached_in >= response->usage_cache_read)
         uncached_in -= response->usage_cache_read;
      if (uncached_in > 0)
         cJSON_AddNumberToObject(usage, "input_tokens", (double)uncached_in);
      if (response->usage_cache_write > 0)
         cJSON_AddNumberToObject(usage, "cache_creation_input_tokens",
                                 (double)response->usage_cache_write);
      if (response->usage_cache_read > 0)
         cJSON_AddNumberToObject(usage, "cache_read_input_tokens",
                                 (double)response->usage_cache_read);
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

int messages_emit_terminal_events(const aimee_response_t *response, server_http_sse_event_emit emit,
                                  void *context)
{
   return messages_emit_terminal_events_ex(response, emit, context, 0);
}

/* Buffered native output is replayed from typed blocks, without a fixed tool
 * array, truncated IDs, or flattening signed thinking into answer text. */
int messages_emit_response_ex(const aimee_response_t *response, const char *id, const char *model,
                              server_http_sse_event_emit emit, void *context, int subtract_cached)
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
      if (block->type == AIMEE_BLK_TOOL_USE)
      {
         if (messages_emit_tool_use_block(block, block_index++, &state, id, model, emit, context))
            return -1;
         continue;
      }
      delta = (aimee_delta_t){.type = AIMEE_DELTA_BLOCK_START,
                              .block_id = block_index,
                              .kind = block->type,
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
         delta.text_delta = block->text;
         if (!block->thinking_redacted &&
             anthropic_delta_emit(&delta, &state, id, model, emit, context) <= 0)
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
   return messages_emit_terminal_events(response, emit, context);
}

int messages_emit_response(const aimee_response_t *response, const char *id, const char *model,
                           server_http_sse_event_emit emit, void *context)
{
   return messages_emit_response_ex(response, id, model, emit, context, 0);
}
