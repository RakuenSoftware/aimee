#include "server_responses_stream.h"
#include "log.h"
#include "wire_fence.h"
#include "sse_parser.h"
#include <aimee/ir/session_event.h>
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RESPONSE_FRAME_LIMIT (16u * 1024u * 1024u)
typedef struct
{
   server_responses_stream_t *client;
   aimee_responses_stream_t *backend;
   sse_parser_t parser;
   char event[128];
   char *data;
   size_t length, data_cap, bytes;
   int failed, terminal;
} response_transport_t;

static int sse_data_append(char **buf, size_t *len, size_t *cap, const char *src, size_t size)
{
   size_t sep = *len ? 1 : 0;
   if (size + sep > RESPONSE_FRAME_LIMIT || *len > RESPONSE_FRAME_LIMIT - size - sep)
      return -1;
   size_t need = *len + size + sep + 1;
   if (need > *cap)
   {
      size_t new_cap = *cap ? *cap : 256;
      while (new_cap < need)
         new_cap =
             new_cap <= (RESPONSE_FRAME_LIMIT + 1) / 2 ? new_cap * 2 : RESPONSE_FRAME_LIMIT + 1;
      char *grown = realloc(*buf, new_cap);
      if (!grown)
         return -1;
      *buf = grown;
      *cap = new_cap;
   }
   if (sep)
      (*buf)[(*len)++] = '\n';
   memcpy(*buf + *len, src, size);
   *len += size;
   (*buf)[*len] = 0;
   return 0;
}

int server_responses_stream_publish(server_responses_stream_t *stream, const aimee_delta_t *delta)
{
   if (!stream || !delta || stream->terminal)
      return -1;
   aimee_session_event_t event = {.kind = AIMEE_SESSION_DELTA,
                                  .role = "assistant",
                                  .message_id = stream->message_id,
                                  .delta = delta};
   int rc = aimee_ir_session_emit(&event);
   if (!rc && delta->type == AIMEE_DELTA_TURN_STOP)
      stream->terminal = 1;
   return rc;
}

static int delta(void *context, const aimee_delta_t *value)
{
   response_transport_t *transport = context;
   server_responses_stream_t *stream = transport->client;
   if (server_responses_stream_publish(stream, value))
      return -1;
   return aimee_responses_frontend_delta(stream->frontend, value, stream->emit, stream->context);
}

static int flush(response_transport_t *transport)
{
   if (!transport->length)
   {
      transport->event[0] = 0;
      return 0;
   }
   if (transport->terminal && transport->length == 6 && !memcmp(transport->data, "[DONE]", 6))
   {
      free(transport->data);
      transport->data = NULL;
      transport->length = 0;
      transport->data_cap = 0;
      transport->event[0] = 0;
      return 0;
   }
   cJSON *frame = aimee_ir_json_parse_frame(transport->data, transport->length);
   int rc = !frame || aimee_responses_stream_feed(transport->backend, transport->event, frame,
                                                  delta, transport);
   const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(frame, "type"));
   const char *event = transport->event[0] ? transport->event : type;
   if (!rc && event &&
       (!strcmp(event, "response.completed") || !strcmp(event, "response.incomplete")))
      transport->terminal = 1;
   cJSON_Delete(frame);
   free(transport->data);
   transport->data = NULL;
   transport->length = 0;
   transport->data_cap = 0;
   transport->event[0] = 0;
   return rc ? -1 : 0;
}

static int line(const char *text, size_t length, void *context)
{
   response_transport_t *transport = context;
   if (!length)
      return flush(transport);
   if (length >= 6 && !strncmp(text, "event:", 6))
   {
      size_t offset = length > 6 && text[6] == ' ' ? 7 : 6;
      if (length - offset >= sizeof transport->event || transport->event[0])
         return -1;
      memcpy(transport->event, text + offset, length - offset);
      transport->event[length - offset] = 0;
   }
   else if (length >= 5 && !strncmp(text, "data:", 5))
   {
      size_t offset = length > 5 && text[5] == ' ' ? 6 : 5;
      return sse_data_append(&transport->data, &transport->length, &transport->data_cap,
                             text + offset, length - offset);
   }
   return 0;
}

static int chunk(const char *data, size_t length, void *context)
{
   response_transport_t *transport = context;
   /* Bound framing, including a peer that never terminates an SSE line. */
   if (length > RESPONSE_FRAME_LIMIT || transport->bytes > RESPONSE_FRAME_LIMIT - length)
   {
      transport->failed = 1;
      return -1;
   }
   transport->bytes += length;
   int rc = sse_parser_feed(&transport->parser, data, length, line, transport);
   if (rc)
      transport->failed = 1;
   return rc;
}

int server_responses_stream_post(server_responses_stream_t *stream, const char *url,
                                 const char *auth, const void *body, size_t length,
                                 const char *headers, const char *provider, const char *model,
                                 int timeout_ms, aimee_response_t *response)
{
   if (!stream || !stream->frontend || !stream->emit || !stream->message_id || stream->used)
      return -1;
   stream->used = 1;
   response_transport_t transport = {.client = stream, .backend = aimee_responses_stream_new()};
   if (!transport.backend)
      return -1;
   sse_parser_init(&transport.parser);
   int status = wire_fence_post_stream(url, auth, body, length, chunk, &transport, timeout_ms,
                                       headers, provider, model, WIRE_FENCE_OPENAI_RESPONSES);
   /* A partial line or un-delimited event is truncation, even if its JSON happens
    * to parse. The native terminal event must have been fully received. */
   if (status == 200 &&
       (transport.failed || transport.parser.buf_len || transport.length || transport.event[0] ||
        aimee_responses_stream_take(transport.backend, response)))
      status = -1;
   sse_parser_free(&transport.parser);
   free(transport.data);
   aimee_responses_stream_free(transport.backend);
   return status;
}

static void chat_stream_emit_frame(server_chat_stream_t *stream, cJSON *delta_obj,
                                   const char *finish_reason, cJSON *usage_obj)
{
   if (!stream || !stream->emit)
   {
      cJSON_Delete(delta_obj);
      cJSON_Delete(usage_obj);
      return;
   }
   cJSON *root = cJSON_CreateObject();
   cJSON *choices = root ? cJSON_AddArrayToObject(root, "choices") : NULL;
   cJSON *choice = choices ? cJSON_CreateObject() : NULL;
   if (!root || !choices || !choice)
   {
      cJSON_Delete(choice);
      cJSON_Delete(root);
      cJSON_Delete(delta_obj);
      cJSON_Delete(usage_obj);
      return;
   }
   cJSON_AddStringToObject(root, "id", stream->id ? stream->id : "");
   cJSON_AddStringToObject(root, "object", "chat.completion.chunk");
   cJSON_AddNumberToObject(root, "created", (double)stream->created);
   cJSON_AddStringToObject(root, "model", stream->model ? stream->model : "");
   cJSON_AddNumberToObject(choice, "index", 0);
   cJSON_AddItemToObject(choice, "delta", delta_obj ? delta_obj : cJSON_CreateObject());
   if (finish_reason && finish_reason[0])
      cJSON_AddStringToObject(choice, "finish_reason", finish_reason);
   else
      cJSON_AddNullToObject(choice, "finish_reason");
   cJSON_AddItemToArray(choices, choice);
   if (usage_obj)
      cJSON_AddItemToObject(root, "usage", usage_obj);
   char *json = cJSON_PrintUnformatted(root);
   cJSON_Delete(root);
   if (json)
   {
      stream->emit(stream->context, json);
      free(json);
   }
}

static void chat_stream_ensure_role(server_chat_stream_t *stream)
{
   if (!stream || !stream->emit || stream->role_sent)
      return;
   cJSON *delta_obj = cJSON_CreateObject();
   if (!delta_obj)
      return;
   cJSON_AddStringToObject(delta_obj, "role", "assistant");
   stream->role_sent = 1;
   stream->streamed = 1;
   chat_stream_emit_frame(stream, delta_obj, NULL, NULL);
}

void server_chat_stream_init(server_chat_stream_t *stream,
                             void (*emit)(void *ctx, const char *json), void *context,
                             const char *id, const char *model, long created)
{
   if (!stream)
      return;
   memset(stream, 0, sizeof *stream);
   stream->emit = emit;
   stream->context = context;
   stream->id = id;
   stream->model = model;
   stream->created = created;
   for (int i = 0; i < AIMEE_STREAM_MAX_TOOLS; i++)
      stream->tool_block_to_idx[i] = -1;
}

void server_chat_stream_on_text(const char *delta_text, void *ctx)
{
   server_chat_stream_t *stream = (server_chat_stream_t *)ctx;
   if (!stream || !stream->emit || !delta_text || !delta_text[0])
      return;
   chat_stream_ensure_role(stream);
   cJSON *delta_obj = cJSON_CreateObject();
   if (!delta_obj)
      return;
   cJSON_AddStringToObject(delta_obj, "content", delta_text);
   chat_stream_emit_frame(stream, delta_obj, NULL, NULL);
}

void server_chat_stream_on_thinking(const char *delta_text, void *ctx)
{
   server_chat_stream_t *stream = (server_chat_stream_t *)ctx;
   if (!stream || !stream->emit || !delta_text || !delta_text[0])
      return;
   chat_stream_ensure_role(stream);
   cJSON *delta_obj = cJSON_CreateObject();
   if (!delta_obj)
      return;
   cJSON_AddStringToObject(delta_obj, "reasoning_content", delta_text);
   chat_stream_emit_frame(stream, delta_obj, NULL, NULL);
}

void server_chat_stream_on_keepalive(void *ctx)
{
   server_chat_stream_t *stream = (server_chat_stream_t *)ctx;
   if (stream && stream->emit)
      stream->emit(stream->context, ": keepalive");
}

int server_chat_stream_emit_terminal(server_chat_stream_t *stream, const aimee_response_t *response)
{
   if (!stream || !stream->emit || !response)
      return -1;
   chat_stream_ensure_role(stream);
   /* If no tool calls were streamed incrementally (e.g. gemini_headless text
    * streams or a post-stream completion-gate tool call), emit every tool_use
    * block on the canonical response before the terminal finish_reason frame. */
   if (stream->next_tool_idx == 0)
   {
      for (int i = 0; i < response->n_content; i++)
      {
         const aimee_block_t *block = &response->content[i];
         if (block->type != AIMEE_BLK_TOOL_USE)
            continue;
         if (stream->suppress_tool && block->tool_name && stream->suppress_tool(block->tool_name))
            continue;
         int tidx = stream->next_tool_idx++;
         char *args = block->tool_input ? cJSON_PrintUnformatted(block->tool_input) : strdup("{}");
         if (!args)
            return -1;
         cJSON *delta_obj = cJSON_CreateObject();
         cJSON *tcs = delta_obj ? cJSON_AddArrayToObject(delta_obj, "tool_calls") : NULL;
         cJSON *tc = tcs ? cJSON_CreateObject() : NULL;
         cJSON *fn = tc ? cJSON_AddObjectToObject(tc, "function") : NULL;
         if (delta_obj && tcs && tc && fn)
         {
            cJSON_AddNumberToObject(tc, "index", tidx);
            if (block->tool_id)
               cJSON_AddStringToObject(tc, "id", block->tool_id);
            cJSON_AddStringToObject(tc, "type", "function");
            if (block->tool_name)
               cJSON_AddStringToObject(fn, "name", block->tool_name);
            cJSON_AddStringToObject(fn, "arguments", args);
            cJSON_AddItemToArray(tcs, tc);
            chat_stream_emit_frame(stream, delta_obj, NULL, NULL);
         }
         else
         {
            cJSON_Delete(tc);
            cJSON_Delete(delta_obj);
            free(args);
            return -1;
         }
         free(args);
      }
   }
   const char *finish = "stop";
   if (response->stop_reason == AIMEE_STOP_TOOL_USE)
      finish = "tool_calls";
   else if (response->stop_reason == AIMEE_STOP_MAX_TOKENS)
      finish = "length";
   else if (response->stop_reason == AIMEE_STOP_CONTENT_FILTER)
      finish = "content_filter";
   cJSON *usage = NULL;
   if (!response->usage_unobserved && (response->usage_in > 0 || response->usage_out > 0))
   {
      usage = cJSON_CreateObject();
      if (usage)
      {
         cJSON_AddNumberToObject(usage, "prompt_tokens", (double)response->usage_in);
         cJSON_AddNumberToObject(usage, "completion_tokens", (double)response->usage_out);
         cJSON_AddNumberToObject(usage, "total_tokens",
                                 (double)(response->usage_in + response->usage_out));
         if (response->usage_cache_read > 0)
         {
            cJSON *pdetails = cJSON_AddObjectToObject(usage, "prompt_tokens_details");
            if (pdetails)
               cJSON_AddNumberToObject(pdetails, "cached_tokens",
                                       (double)response->usage_cache_read);
         }
         if (response->usage_reasoning > 0)
         {
            cJSON *cdetails = cJSON_AddObjectToObject(usage, "completion_tokens_details");
            if (cdetails)
               cJSON_AddNumberToObject(cdetails, "reasoning_tokens",
                                       (double)response->usage_reasoning);
         }
      }
   }
   chat_stream_emit_frame(stream, cJSON_CreateObject(), finish, usage);
   return 0;
}

typedef struct
{
   server_chat_stream_t *client;
   aimee_wire_t wire;
   openai_stream_state_t ost;
   anthropic_backend_stream_state_t ast;
   aimee_responses_stream_t *rst;
   aimee_ir_response_builder_t assembled;
   sse_parser_t parser;
   char event[128];
   char last_event[128];
   char fail_reason[128];
   size_t fail_frame_len;
   char *data;
   size_t data_len, data_cap;
   char *raw;
   size_t raw_len, raw_cap;
   size_t bytes;
   int saw_sse;
   int failed;
   int terminal;
} chat_transport_t;

static int chat_accept_delta(chat_transport_t *transport, const aimee_delta_t *value)
{
   if (aimee_ir_response_builder_apply(&transport->assembled, value))
   {
      transport->failed = 1;
      return -1;
   }
   server_chat_stream_t *stream = transport->client;
   if (value->type == AIMEE_DELTA_BLOCK_START && value->kind == AIMEE_BLK_TOOL_USE)
   {
      if (stream->suppress_tool && value->tool_name && stream->suppress_tool(value->tool_name))
      {
         if (value->block_id >= 0 && value->block_id < AIMEE_STREAM_MAX_TOOLS)
            stream->tool_block_to_idx[value->block_id] = -2;
         return 0;
      }
      int tidx = stream->next_tool_idx++;
      if (value->block_id >= 0 && value->block_id < AIMEE_STREAM_MAX_TOOLS)
         stream->tool_block_to_idx[value->block_id] = tidx;
      chat_stream_ensure_role(stream);
      cJSON *delta_obj = cJSON_CreateObject();
      cJSON *tcs = delta_obj ? cJSON_AddArrayToObject(delta_obj, "tool_calls") : NULL;
      cJSON *tc = tcs ? cJSON_CreateObject() : NULL;
      cJSON *fn = tc ? cJSON_AddObjectToObject(tc, "function") : NULL;
      if (delta_obj && tcs && tc && fn)
      {
         cJSON_AddNumberToObject(tc, "index", tidx);
         if (value->tool_id)
            cJSON_AddStringToObject(tc, "id", value->tool_id);
         cJSON_AddStringToObject(tc, "type", "function");
         if (value->tool_name)
            cJSON_AddStringToObject(fn, "name", value->tool_name);
         cJSON_AddStringToObject(fn, "arguments", "");
         cJSON_AddItemToArray(tcs, tc);
         chat_stream_emit_frame(stream, delta_obj, NULL, NULL);
      }
      else
      {
         cJSON_Delete(tc);
         cJSON_Delete(delta_obj);
      }
   }
   else if (value->type == AIMEE_DELTA_BLOCK_DELTA)
   {
      if (value->kind == AIMEE_BLK_TEXT && value->text_delta && value->text_delta[0])
         server_chat_stream_on_text(value->text_delta, stream);
      else if (value->kind == AIMEE_BLK_THINKING && value->text_delta && value->text_delta[0])
         server_chat_stream_on_thinking(value->text_delta, stream);
      else if (value->kind == AIMEE_BLK_TOOL_USE && value->tool_args_delta &&
               value->tool_args_delta[0])
      {
         if (value->block_id >= 0 && value->block_id < AIMEE_STREAM_MAX_TOOLS &&
             stream->tool_block_to_idx[value->block_id] == -2)
            return 0;
         int tidx = (value->block_id >= 0 && value->block_id < AIMEE_STREAM_MAX_TOOLS &&
                     stream->tool_block_to_idx[value->block_id] >= 0)
                        ? stream->tool_block_to_idx[value->block_id]
                        : 0;
         chat_stream_ensure_role(stream);
         cJSON *delta_obj = cJSON_CreateObject();
         cJSON *tcs = delta_obj ? cJSON_AddArrayToObject(delta_obj, "tool_calls") : NULL;
         cJSON *tc = tcs ? cJSON_CreateObject() : NULL;
         cJSON *fn = tc ? cJSON_AddObjectToObject(tc, "function") : NULL;
         if (delta_obj && tcs && tc && fn)
         {
            cJSON_AddNumberToObject(tc, "index", tidx);
            cJSON_AddStringToObject(fn, "arguments", value->tool_args_delta);
            cJSON_AddItemToArray(tcs, tc);
            chat_stream_emit_frame(stream, delta_obj, NULL, NULL);
         }
         else
         {
            cJSON_Delete(tc);
            cJSON_Delete(delta_obj);
         }
      }
   }
   return 0;
}

static int chat_responses_delta(void *context, const aimee_delta_t *value)
{
   return chat_accept_delta(context, value);
}

static int chat_flush_event(chat_transport_t *transport)
{
   if (!transport->data_len)
   {
      transport->event[0] = 0;
      return 0;
   }
   if (transport->wire == AIMEE_WIRE_RESPONSES && transport->terminal && transport->data_len == 6 &&
       memcmp(transport->data, "[DONE]", 6) == 0)
   {
      free(transport->data);
      transport->data = NULL;
      transport->data_len = 0;
      transport->data_cap = 0;
      transport->event[0] = 0;
      return 0;
   }
   cJSON *frame = aimee_ir_json_parse_frame(transport->data, transport->data_len);
   int rc = 0;
   if (!frame)
   {
      rc = -1;
      if (!transport->fail_reason[0])
      {
         const char *end = NULL;
         cJSON *raw = cJSON_ParseWithLengthOpts(transport->data, transport->data_len, &end, 0);
         const char *why = "parse_syntax";
         if (raw)
         {
            why = !aimee_ir_json_unique(raw) ? "parse_dup_keys" : "parse_utf8_or_ctrl";
            cJSON_Delete(raw);
         }
         snprintf(transport->fail_reason, sizeof transport->fail_reason, "%s", why);
         transport->fail_frame_len = transport->data_len;
      }
   }
   else if (transport->wire == AIMEE_WIRE_ANTHROPIC)
   {
      const char *ev = transport->event[0]
                           ? transport->event
                           : cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(frame, "type"));
      aimee_delta_t deltas[4];
      int count = anthropic_stream_to_deltas(ev ? ev : "", frame, &transport->ast, deltas, 4);
      if (count < 0)
         rc = -1;
      for (int i = 0; !rc && i < count; i++)
      {
         if (chat_accept_delta(transport, &deltas[i]))
            rc = -1;
      }
   }
   else if (transport->wire == AIMEE_WIRE_RESPONSES)
   {
      rc = aimee_responses_stream_feed(transport->rst, transport->event, frame,
                                       chat_responses_delta, transport);
      if (rc && !transport->fail_reason[0])
      {
         snprintf(transport->fail_reason, sizeof transport->fail_reason, "feed:%s",
                  aimee_responses_stream_fail_reason(transport->rst));
         transport->fail_frame_len = transport->data_len;
      }
      const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(frame, "type"));
      const char *ev = transport->event[0] ? transport->event : type;
      if (!rc && ev && (!strcmp(ev, "response.completed") || !strcmp(ev, "response.incomplete")))
         transport->terminal = 1;
   }
   if (rc)
   {
      const char *ev =
          transport->event[0]
              ? transport->event
              : (frame ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(frame, "type"))
                       : NULL);
      if (ev && !transport->last_event[0])
         snprintf(transport->last_event, sizeof transport->last_event, "%s", ev);
      transport->failed = 1;
   }
   cJSON_Delete(frame);
   free(transport->data);
   transport->data = NULL;
   transport->data_len = 0;
   transport->data_cap = 0;
   transport->event[0] = 0;
   return rc ? -1 : 0;
}

static int chat_line(const char *text, size_t length, void *context)
{
   chat_transport_t *transport = context;
   if (transport->wire != AIMEE_WIRE_OPENAI_CHAT)
   {
      if (!length)
         return chat_flush_event(transport);
      if (length >= 6 && strncmp(text, "event:", 6) == 0)
      {
         transport->saw_sse = 1;
         size_t offset = length > 6 && text[6] == ' ' ? 7 : 6;
         if (length - offset >= sizeof transport->event || transport->event[0])
         {
            if (!transport->fail_reason[0])
               snprintf(transport->fail_reason, sizeof transport->fail_reason, "%s",
                        transport->event[0] ? "dup_event_header" : "event_too_long");
            return -1;
         }
         memcpy(transport->event, text + offset, length - offset);
         transport->event[length - offset] = 0;
      }
      else if (length >= 5 && strncmp(text, "data:", 5) == 0)
      {
         transport->saw_sse = 1;
         size_t offset = length > 5 && text[5] == ' ' ? 6 : 5;
         if (sse_data_append(&transport->data, &transport->data_len, &transport->data_cap,
                             text + offset, length - offset))
         {
            if (!transport->fail_reason[0])
               snprintf(transport->fail_reason, sizeof transport->fail_reason, "data_append");
            return -1;
         }
         return 0;
      }
      return 0;
   }
   if (length < 5 || strncmp(text, "data:", 5) != 0)
      return 0;
   transport->saw_sse = 1;
   const char *p = text + 5;
   size_t n = length - 5;
   if (n > 0 && *p == ' ')
   {
      p++;
      n--;
   }
   if (n == 0)
      return 0;
   if (n == 6 && memcmp(p, "[DONE]", 6) == 0)
   {
      if (!transport->ost.stopped)
      {
         aimee_delta_t terminal;
         int k = openai_stream_finish(&transport->ost, &terminal, 1);
         if (k < 0)
         {
            transport->failed = 1;
            return -1;
         }
         if (k > 0 && chat_accept_delta(transport, &terminal))
            return -1;
      }
      return 0;
   }
   cJSON *frame = aimee_ir_json_parse_frame(p, n);
   if (!frame)
   {
      transport->failed = 1;
      return -1;
   }
   aimee_delta_t deltas[3 * AIMEE_STREAM_MAX_TOOLS + 8];
   int count = openai_chunk_to_deltas(frame, &transport->ost, deltas,
                                      (int)(sizeof deltas / sizeof deltas[0]));
   if (count < 0)
   {
      cJSON_Delete(frame);
      transport->failed = 1;
      return -1;
   }
   for (int i = 0; i < count; i++)
   {
      if (chat_accept_delta(transport, &deltas[i]))
      {
         cJSON_Delete(frame);
         return -1;
      }
   }
   cJSON_Delete(frame);
   return 0;
}

static int chat_chunk(const char *data, size_t length, void *context)
{
   chat_transport_t *transport = context;
   if (length > RESPONSE_FRAME_LIMIT || transport->bytes > RESPONSE_FRAME_LIMIT - length)
   {
      transport->failed = 1;
      return -1;
   }
   transport->bytes += length;
   if (!transport->saw_sse)
   {
      if (transport->raw_len + length + 1 > transport->raw_cap)
      {
         size_t ncap = transport->raw_cap ? transport->raw_cap * 2 : 4096;
         while (ncap < transport->raw_len + length + 1)
            ncap *= 2;
         char *grown = realloc(transport->raw, ncap);
         if (!grown)
         {
            transport->failed = 1;
            return -1;
         }
         transport->raw = grown;
         transport->raw_cap = ncap;
      }
      memcpy(transport->raw + transport->raw_len, data, length);
      transport->raw_len += length;
      transport->raw[transport->raw_len] = 0;
   }
   int rc = sse_parser_feed(&transport->parser, data, length, chat_line, transport);
   if (transport->saw_sse && transport->raw)
   {
      free(transport->raw);
      transport->raw = NULL;
      transport->raw_len = transport->raw_cap = 0;
   }
   if (rc)
      transport->failed = 1;
   return rc;
}

int server_chat_stream_post(server_chat_stream_t *stream, aimee_wire_t wire, const char *url,
                            const char *auth, const void *body, size_t length, const char *headers,
                            const char *provider, const char *model, int timeout_ms,
                            aimee_response_t *response)
{
   if (!stream || !stream->emit || !response || stream->used)
      return -1;
   stream->used = 1;
   chat_transport_t transport;
   memset(&transport, 0, sizeof transport);
   transport.client = stream;
   transport.wire = wire;
   openai_stream_state_init(&transport.ost);
   anthropic_backend_stream_state_init(&transport.ast);
   if (wire == AIMEE_WIRE_RESPONSES)
   {
      transport.rst = aimee_responses_stream_new();
      if (!transport.rst)
         return -1;
   }
   sse_parser_init(&transport.parser);
   wire_fence_route_t route = wire == AIMEE_WIRE_ANTHROPIC   ? WIRE_FENCE_ANTHROPIC_MESSAGES
                              : wire == AIMEE_WIRE_RESPONSES ? WIRE_FENCE_OPENAI_RESPONSES
                                                             : WIRE_FENCE_OPENAI_CHAT;
   int status = wire_fence_post_stream(url, auth, body, length, chat_chunk, &transport, timeout_ms,
                                       headers, provider, model, route);
   if (status <= 0)
   {
      aimee_log(LOG_WARN, "chat_stream",
                "wire_fence_post_stream failed: status=%d wire=%d provider=%s model=%s bytes=%zu "
                "saw_sse=%d failed=%d role_sent=%d",
                status, (int)wire, provider ? provider : "?", model ? model : "?", transport.bytes,
                transport.saw_sse, transport.failed, stream->role_sent);
   }
   if (status == 200 && !transport.saw_sse && !transport.failed && transport.raw &&
       transport.raw_len > 0)
   {
      stream->used = 0;
      stream->fallback_body = transport.raw;
      transport.raw = NULL;
      sse_parser_free(&transport.parser);
      free(transport.data);
      aimee_responses_stream_free(transport.rst);
      aimee_ir_response_builder_free(&transport.assembled);
      return 200;
   }
   if (wire == AIMEE_WIRE_OPENAI_CHAT)
   {
      if (status == 200 && !transport.failed && !transport.ost.stopped)
      {
         aimee_delta_t terminal;
         int k = openai_stream_finish(&transport.ost, &terminal, 1);
         if (k < 0 || (k > 0 && chat_accept_delta(&transport, &terminal)))
            transport.failed = 1;
      }
      if (status == 200 && (transport.failed || !transport.assembled.complete))
      {
         aimee_log(LOG_WARN, "chat_stream",
                   "openai_chat stream degraded to -1: provider=%s model=%s bytes=%zu saw_sse=%d "
                   "failed=%d stopped=%d complete=%d role_sent=%d buf_len=%zu",
                   provider ? provider : "?", model ? model : "?", transport.bytes,
                   transport.saw_sse, transport.failed, transport.ost.stopped,
                   transport.assembled.complete, stream->role_sent, transport.parser.buf_len);
         status = -1;
      }
      if (status == 200)
      {
         *response = transport.assembled.response;
         memset(&transport.assembled.response, 0, sizeof transport.assembled.response);
      }
   }
   else if (wire == AIMEE_WIRE_ANTHROPIC)
   {
      if (status == 200 && (transport.failed || transport.parser.buf_len || transport.data_len ||
                            !transport.ast.terminal_emitted || !transport.assembled.complete))
      {
         aimee_log(LOG_WARN, "chat_stream",
                   "anthropic stream degraded to -1: provider=%s model=%s bytes=%zu saw_sse=%d "
                   "failed=%d buf_len=%zu data_len=%zu terminal=%d complete=%d role_sent=%d",
                   provider ? provider : "?", model ? model : "?", transport.bytes,
                   transport.saw_sse, transport.failed, transport.parser.buf_len,
                   transport.data_len, transport.ast.terminal_emitted, transport.assembled.complete,
                   stream->role_sent);
         status = -1;
      }
      if (status == 200)
      {
         *response = transport.assembled.response;
         memset(&transport.assembled.response, 0, sizeof transport.assembled.response);
      }
   }
   else if (wire == AIMEE_WIRE_RESPONSES)
   {
      if (status == 200 &&
          (transport.failed || transport.parser.buf_len || transport.data_len ||
           transport.event[0] || aimee_responses_stream_take(transport.rst, response)))
      {
         const char *reason = transport.fail_reason[0]   ? transport.fail_reason
                              : transport.parser.buf_len ? "eof_partial_line"
                              : transport.data_len       ? "eof_unflushed_data"
                              : transport.event[0]       ? "eof_dangling_event"
                                                         : "take_incomplete";
         aimee_log(LOG_WARN, "chat_stream",
                   "responses stream degraded to -1: provider=%s model=%s bytes=%zu saw_sse=%d "
                   "failed=%d buf_len=%zu data_len=%zu event=%s role_sent=%d reason=%s "
                   "frame_len=%zu",
                   provider ? provider : "?", model ? model : "?", transport.bytes,
                   transport.saw_sse, transport.failed, transport.parser.buf_len,
                   transport.data_len, transport.event[0] ? transport.event : transport.last_event,
                   stream->role_sent, reason, transport.fail_frame_len);
         status = -1;
      }
   }
   else
      status = -1;
   if (status != 200 && !stream->role_sent)
   {
      stream->used = 0;
      free(stream->fallback_body);
      stream->fallback_body = NULL;
      if (transport.raw && transport.raw_len > 0)
      {
         stream->fallback_body = transport.raw;
         transport.raw = NULL;
      }
   }
   sse_parser_free(&transport.parser);
   free(transport.raw);
   free(transport.data);
   aimee_responses_stream_free(transport.rst);
   aimee_ir_response_builder_free(&transport.assembled);
   return status;
}
