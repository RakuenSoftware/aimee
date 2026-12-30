/* anthropic_gemini_stream.h: Live Anthropic Messages SSE adapter for
 * gemini_headless / agy turns (thinking, server_tool_use + *_tool_result, text).
 * Included by src/server/providers/anthropic_http.c. */
#ifndef AIMEE_ANTHROPIC_GEMINI_STREAM_H
#define AIMEE_ANTHROPIC_GEMINI_STREAM_H

#include "gemini_headless.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
   int active_tool_step;
   char active_tool_id[96];
   char active_tool_name[32];
   char active_result_type[40];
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

static void gemini_sse_map_server_tool(const char *tool_name, const char **out_name,
                                       const char **out_result_type)
{
   if (tool_name && (strcmp(tool_name, "web_search") == 0 || strcmp(tool_name, "search_web") == 0))
   {
      *out_name = "web_search";
      *out_result_type = "web_search_tool_result";
      return;
   }
   if (tool_name &&
       (strcmp(tool_name, "web_fetch") == 0 || strcmp(tool_name, "read_url_content") == 0))
   {
      *out_name = "web_fetch";
      *out_result_type = "web_fetch_tool_result";
      return;
   }
   *out_name = "code_execution";
   *out_result_type = "code_execution_tool_result";
}

static void gemini_sse_format_tool_id(const char *call_id, int idx, char *out, size_t cap)
{
   char clean[48];
   size_t n = 0;
   if (call_id)
   {
      for (const char *p = call_id; *p && n + 1 < sizeof clean; p++)
      {
         unsigned char c = (unsigned char)*p;
         clean[n++] = (isalnum(c) || c == '_' || c == '-') ? (char)c : '_';
      }
   }
   clean[n] = '\0';
   snprintf(out, cap, "srvtoolu_%s_%d", clean[0] ? clean : "call", idx);
}

static void gemini_sse_emit_server_tool_use_locked(gemini_sse_ctx_t *gs, const char *tool_id,
                                                   const char *an_tool_name,
                                                   const gemini_headless_tool_event_t *ev)
{
   int idx = gs->block_index++;
   cJSON *start = cJSON_CreateObject();
   cJSON *cb = start ? cJSON_AddObjectToObject(start, "content_block") : NULL;
   if (start && cb)
   {
      cJSON_AddStringToObject(start, "type", "content_block_start");
      cJSON_AddNumberToObject(start, "index", idx);
      cJSON_AddStringToObject(cb, "type", "server_tool_use");
      cJSON_AddStringToObject(cb, "id", tool_id);
      cJSON_AddStringToObject(cb, "name", an_tool_name);
      cJSON_AddObjectToObject(cb, "input");
      (void)messages_emit_json(gs->emit, gs->emit_ctx, "content_block_start", start);
   }
   else
      cJSON_Delete(start);

   cJSON *input =
       (ev->arguments_json && ev->arguments_json[0]) ? cJSON_Parse(ev->arguments_json) : NULL;
   if (!cJSON_IsObject(input))
   {
      cJSON_Delete(input);
      input = cJSON_CreateObject();
   }
   if (input)
   {
      if (strcmp(an_tool_name, "code_execution") == 0)
      {
         if (!cJSON_GetObjectItemCaseSensitive(input, "tool") && ev->tool_name)
            cJSON_AddStringToObject(input, "tool", ev->tool_name);
         if (!cJSON_GetObjectItemCaseSensitive(input, "server") && ev->server_label)
            cJSON_AddStringToObject(input, "server", ev->server_label);
         if (!cJSON_GetObjectItemCaseSensitive(input, "code"))
         {
            const char *cmd =
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, "command"));
            if (!cmd)
               cmd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, "CommandLine"));
            if (!cmd)
               cmd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, "cmd"));
            if (cmd && cmd[0])
               cJSON_AddStringToObject(input, "code", cmd);
         }
      }
      char *partial = cJSON_PrintUnformatted(input);
      cJSON_Delete(input);
      if (partial)
      {
         cJSON *delta_ev = cJSON_CreateObject();
         cJSON *delta = delta_ev ? cJSON_AddObjectToObject(delta_ev, "delta") : NULL;
         if (delta_ev && delta)
         {
            cJSON_AddStringToObject(delta_ev, "type", "content_block_delta");
            cJSON_AddNumberToObject(delta_ev, "index", idx);
            cJSON_AddStringToObject(delta, "type", "input_json_delta");
            cJSON_AddStringToObject(delta, "partial_json", partial);
            (void)messages_emit_json(gs->emit, gs->emit_ctx, "content_block_delta", delta_ev);
         }
         else
            cJSON_Delete(delta_ev);
         free(partial);
      }
   }

   cJSON *stop = cJSON_CreateObject();
   if (stop)
   {
      cJSON_AddStringToObject(stop, "type", "content_block_stop");
      cJSON_AddNumberToObject(stop, "index", idx);
      (void)messages_emit_json(gs->emit, gs->emit_ctx, "content_block_stop", stop);
   }
}

static void gemini_sse_on_tool(const gemini_headless_tool_event_t *ev, void *vctx)
{
   gemini_sse_ctx_t *gs = (gemini_sse_ctx_t *)vctx;
   if (!gs || !ev || !ev->tool_name || !ev->tool_name[0])
      return;
   pthread_mutex_lock(&gs->mu);
   gemini_sse_close_block_locked(gs);

   const char *an_name = NULL, *an_res_type = NULL;
   gemini_sse_map_server_tool(ev->tool_name, &an_name, &an_res_type);

   if (!ev->is_done)
   {
      gemini_sse_format_tool_id(ev->call_id, gs->block_index, gs->active_tool_id,
                                sizeof gs->active_tool_id);
      gs->active_tool_step = ev->step_index;
      snprintf(gs->active_tool_name, sizeof gs->active_tool_name, "%s", an_name);
      snprintf(gs->active_result_type, sizeof gs->active_result_type, "%s", an_res_type);
      gemini_sse_emit_server_tool_use_locked(gs, gs->active_tool_id, an_name, ev);
      pthread_mutex_unlock(&gs->mu);
      return;
   }

   char tool_id[96];
   const char *res_type = an_res_type;
   if (gs->active_tool_id[0] && (ev->step_index < 0 || gs->active_tool_step == ev->step_index))
   {
      snprintf(tool_id, sizeof tool_id, "%s", gs->active_tool_id);
      if (gs->active_result_type[0])
         res_type = gs->active_result_type;
      gs->active_tool_id[0] = '\0';
      gs->active_tool_step = -1;
   }
   else
   {
      gemini_sse_format_tool_id(ev->call_id, gs->block_index, tool_id, sizeof tool_id);
      gemini_sse_emit_server_tool_use_locked(gs, tool_id, an_name, ev);
   }

   int idx = gs->block_index++;
   cJSON *start = cJSON_CreateObject();
   cJSON *cb = start ? cJSON_AddObjectToObject(start, "content_block") : NULL;
   cJSON *content = cb ? cJSON_AddObjectToObject(cb, "content") : NULL;
   if (start && cb && content)
   {
      cJSON_AddStringToObject(start, "type", "content_block_start");
      cJSON_AddNumberToObject(start, "index", idx);
      cJSON_AddStringToObject(cb, "type", res_type);
      cJSON_AddStringToObject(cb, "tool_use_id", tool_id);
      if (ev->is_error)
      {
         char err_type[64];
         snprintf(err_type, sizeof err_type, "%s_error", res_type);
         cJSON_AddStringToObject(content, "type", err_type);
         cJSON_AddStringToObject(content, "error_code", "execution_error");
         cJSON_AddStringToObject(content, "message",
                                 (ev->error && ev->error[0]) ? ev->error : "tool execution failed");
         if (ev->output && ev->output[0])
            cJSON_AddStringToObject(content, "stdout", ev->output);
      }
      else if (strcmp(res_type, "code_execution_tool_result") == 0)
      {
         cJSON_AddStringToObject(content, "type", "code_execution_result");
         cJSON_AddNumberToObject(content, "return_code", 0);
         cJSON_AddStringToObject(content, "stdout", ev->output ? ev->output : "");
         cJSON_AddStringToObject(content, "stderr", "");
      }
      else
      {
         cJSON_AddStringToObject(content, "type", "text");
         cJSON_AddStringToObject(content, "text", ev->output ? ev->output : "");
      }
      (void)messages_emit_json(gs->emit, gs->emit_ctx, "content_block_start", start);
   }
   else
      cJSON_Delete(start);

   cJSON *stop = cJSON_CreateObject();
   if (stop)
   {
      cJSON_AddStringToObject(stop, "type", "content_block_stop");
      cJSON_AddNumberToObject(stop, "index", idx);
      (void)messages_emit_json(gs->emit, gs->emit_ctx, "content_block_stop", stop);
   }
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

#endif /* AIMEE_ANTHROPIC_GEMINI_STREAM_H */
