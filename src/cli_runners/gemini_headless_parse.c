/* gemini_headless_parse.c: stream-json JSONL parser and tool progress projection
 * for `agy --output-format stream-json`. Split from gemini_headless.c so frame
 * parsing and usage/tool projection stay isolated from subprocess lifecycle. */
#include "gemini_headless.h"

#include "cJSON.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define GEMINI_MAX_RESPONSE_BYTES   (4u * 1024u * 1024u)
#define GEMINI_TOOL_OUT_PREVIEW_CAP 1536u
#define GEMINI_TOOL_ARG_STR_CAP     512u

int gemini_headless_append_text(gemini_headless_state_t *st, const char *text)
{
   if (!st || !text || !text[0])
      return 0;
   size_t add = strlen(text);
   if (add > GEMINI_MAX_RESPONSE_BYTES || st->response_len > GEMINI_MAX_RESPONSE_BYTES - add)
      return -1;
   size_t need = st->response_len + add + 1;
   if (need > st->response_cap)
   {
      size_t cap = st->response_cap ? st->response_cap : 4096;
      while (cap < need)
         cap *= 2;
      if (cap > GEMINI_MAX_RESPONSE_BYTES + 1)
         cap = GEMINI_MAX_RESPONSE_BYTES + 1;
      char *tmp = realloc(st->response, cap);
      if (!tmp)
         return -1;
      st->response = tmp;
      st->response_cap = cap;
   }
   memcpy(st->response + st->response_len, text, add);
   st->response_len += add;
   st->response[st->response_len] = '\0';
   if (st->on_text)
   {
      if (st->progress_text_emitted)
      {
         st->on_text("\n", st->stream_ctx);
         st->progress_text_emitted = 0;
      }
      st->on_text(text, st->stream_ctx);
   }
   return 0;
}

void gemini_headless_state_free(gemini_headless_state_t *st)
{
   if (!st)
      return;
   free(st->response);
   st->response = NULL;
   st->response_len = 0;
   st->response_cap = 0;
}

static int json_int_field(const cJSON *obj, const char *key)
{
   const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
   return cJSON_IsNumber(v) ? (int)v->valuedouble : 0;
}

static int gemini_status_is_ok(const char *status)
{
   if (!status || !status[0])
      return 1;
   return strcasecmp(status, "success") == 0 || strcasecmp(status, "ok") == 0 ||
          strcasecmp(status, "completed") == 0;
}

static void gemini_extract_usage(const cJSON *obj, gemini_headless_state_t *st)
{
   if (!cJSON_IsObject(obj) || !st)
      return;
   int in_tok = json_int_field(obj, "input_tokens");
   if (in_tok <= 0)
      in_tok = json_int_field(obj, "prompt_tokens");
   int out_tok = json_int_field(obj, "output_tokens");
   if (out_tok <= 0)
      out_tok = json_int_field(obj, "completion_tokens");
   int cache_read = json_int_field(obj, "cache_read_tokens");
   int cached = cache_read;
   if (cached <= 0)
      cached = json_int_field(obj, "cached_tokens");
   if (cached <= 0)
      cached = json_int_field(obj, "cached");
   if (cached <= 0)
      cached = json_int_field(obj, "cache_read_input_tokens");
   int total_tok = json_int_field(obj, "total_tokens");
   /* agy reports `input_tokens` excluding `cache_read_tokens` (total_tokens ==
    * input_tokens + output_tokens). Canonical IR / OpenAI Chat expect
    * prompt_tokens to include cached input tokens. */
   if (in_tok > 0 && cache_read > 0 && (total_tok <= 0 || total_tok < in_tok + cache_read))
      in_tok += cache_read;
   if (in_tok > 0)
      st->prompt_tokens = in_tok;
   if (out_tok > 0)
      st->completion_tokens = out_tok;
   if (cached > 0)
      st->cached_tokens = cached;
}

/* Extract per-step usage from `agy` `step_update` frames. Unlike `result.usage`
 * (which accumulates lifetime tokens across all resumed turns and tool steps,
 * quickly inflating to millions and triggering client auto-compaction on every
 * turn), the latest `step_update.usage` reflects the true current context window
 * occupancy for this turn, while output tokens are deduplicated per step_index
 * so repeated `step_update` frames for the same step never multiply output_tokens. */
static void gemini_extract_step_usage(const cJSON *obj, int step_idx, gemini_headless_state_t *st)
{
   if (!cJSON_IsObject(obj) || !st)
      return;
   int in_tok = json_int_field(obj, "input_tokens");
   if (in_tok <= 0)
      in_tok = json_int_field(obj, "prompt_tokens");
   int out_tok = json_int_field(obj, "output_tokens");
   if (out_tok <= 0)
      out_tok = json_int_field(obj, "completion_tokens");
   int cache_read = json_int_field(obj, "cache_read_tokens");
   int cached = cache_read;
   if (cached <= 0)
      cached = json_int_field(obj, "cached_tokens");
   if (cached <= 0)
      cached = json_int_field(obj, "cached");
   if (cached <= 0)
      cached = json_int_field(obj, "cache_read_input_tokens");
   if (in_tok <= 0 && out_tok <= 0 && cached <= 0)
      return;
   int total_tok = json_int_field(obj, "total_tokens");
   if (cache_read > 0 && (total_tok <= 0 || total_tok < in_tok + cache_read))
      in_tok += cache_read;
   if (!st->saw_step_usage)
   {
      st->completion_tokens = 0;
      st->last_usage_step_plus1 = 0;
      st->last_step_out_tokens = 0;
   }
   st->saw_step_usage = 1;
   if (in_tok > 0)
      st->prompt_tokens = in_tok;
   st->cached_tokens = cached > 0 ? cached : 0;
   if (out_tok > 0)
   {
      if (step_idx >= 0 && st->last_usage_step_plus1 == step_idx + 1)
      {
         if (out_tok > st->last_step_out_tokens)
         {
            st->completion_tokens += (out_tok - st->last_step_out_tokens);
            st->last_step_out_tokens = out_tok;
         }
      }
      else
      {
         if (step_idx >= 0)
         {
            st->last_usage_step_plus1 = step_idx + 1;
            st->last_step_out_tokens = out_tok;
         }
         st->completion_tokens += out_tok;
      }
   }
}

static const char *gemini_pick_str(const cJSON *obj, const char *const *keys)
{
   if (!cJSON_IsObject(obj))
      return NULL;
   for (size_t i = 0; keys[i]; i++)
   {
      const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, keys[i]));
      if (v && v[0])
         return v;
   }
   return NULL;
}

static void gemini_clean_detail(const char *src, char *out, size_t cap)
{
   size_t n = 0;
   if (src)
   {
      while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n')
         src++;
      for (; *src && n + 4 < cap; src++)
      {
         char c = (*src == '\n' || *src == '\r' || *src == '\t' || *src == '`') ? ' ' : *src;
         if (c == ' ' && n > 0 && out[n - 1] == ' ')
            continue;
         out[n++] = c;
      }
      while (n > 0 && out[n - 1] == ' ')
         n--;
      if (*src)
      {
         out[n++] = '.';
         out[n++] = '.';
         out[n++] = '.';
      }
   }
   out[n] = '\0';
}

static void gemini_emit_progress_line(gemini_headless_state_t *st, const char *tname,
                                      const char *detail, const char *status_note)
{
   char line[256];
   if (st->emit_progress_text && st->on_text)
   {
      if (!st->progress_text_emitted && st->response_len > 0 &&
          st->response[st->response_len - 1] != '\n')
         st->on_text("\n", st->stream_ctx);
      if (status_note && status_note[0])
         snprintf(line, sizeof(line), "> `%s`: %s\n", tname, status_note);
      else if (detail && detail[0])
         snprintf(line, sizeof(line), "> `%s`: `%s`\n", tname, detail);
      else
         snprintf(line, sizeof(line), "> `%s`\n", tname);
      st->on_text(line, st->stream_ctx);
      st->progress_text_emitted = 1;
      return;
   }
   if (!st->on_thinking)
      return;
   if (status_note && status_note[0])
      snprintf(line, sizeof(line), "[%s] %s\n", tname, status_note);
   else if (detail && detail[0])
      snprintf(line, sizeof(line), "[%s] %s\n", tname, detail);
   else
      snprintf(line, sizeof(line), "[%s]\n", tname);
   st->on_thinking(line, st->stream_ctx);
}

static int gemini_tool_output_failed(const char *err, const char *out, int *exit_rc_out)
{
   if (exit_rc_out)
      *exit_rc_out = 0;
   if (err && err[0])
      return 1;
   if (!out)
      return 0;
   const char *p = NULL;
   if (strncmp(out, "exit_code: ", 11) == 0)
      p = out + 11;
   else if (strncmp(out, "Command exited with code ", 25) == 0)
      p = out + 25;
   if (p && (isdigit((unsigned char)*p) || *p == '-'))
   {
      int rc = atoi(p);
      if (exit_rc_out)
         *exit_rc_out = rc;
      return rc != 0 ? 1 : 0;
   }
   const char *f = strstr(out, " failed:");
   if (f && (f - out) < 32)
      return 1;
   return 0;
}

/* Compact oversized string values in tool arguments before projecting server-tool
 * events to OpenCode/Responses UI history (agy already ran the tool with full args). */
static char *gemini_compact_args_json(const cJSON *args)
{
   if (!cJSON_IsObject(args))
      return strdup("{}");
   cJSON *copy = cJSON_CreateObject();
   if (!copy)
      return strdup("{}");
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, args)
   {
      if (!item->string)
         continue;
      if (cJSON_IsString(item) && item->valuestring &&
          strlen(item->valuestring) > GEMINI_TOOL_ARG_STR_CAP)
      {
         size_t full_len = strlen(item->valuestring);
         char preview[GEMINI_TOOL_ARG_STR_CAP + 48];
         memcpy(preview, item->valuestring, GEMINI_TOOL_ARG_STR_CAP);
         snprintf(preview + GEMINI_TOOL_ARG_STR_CAP, 48, "... [%zu bytes]", full_len);
         cJSON_AddStringToObject(copy, item->string, preview);
      }
      else
      {
         cJSON *dup = cJSON_Duplicate(item, 1);
         if (dup)
            cJSON_AddItemToObject(copy, item->string, dup);
      }
   }
   char *out = cJSON_PrintUnformatted(copy);
   cJSON_Delete(copy);
   return out;
}

static void gemini_handle_step_tool(const cJSON *su, const cJSON *tc, const char *step_type,
                                    gemini_headless_state_t *st)
{
   const cJSON *ti = cJSON_GetObjectItemCaseSensitive(su, "tool_info");
   const char *tname = cJSON_IsObject(ti)
                           ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ti, "name"))
                           : NULL;
   if ((!tname || !tname[0]) && cJSON_IsObject(tc))
      tname = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tc, "name"));
   if ((!tname || !tname[0]) && cJSON_IsObject(tc))
      tname = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tc, "tool_name"));
   if (!tname || !tname[0])
      tname = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "tool_name"));
   if (!tname || !tname[0])
      tname = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "name"));
   if (!tname || !tname[0])
      tname = step_type;
   if (!tname || !tname[0])
      return;

   const cJSON *params =
       cJSON_IsObject(ti) ? cJSON_GetObjectItemCaseSensitive(ti, "parameters") : NULL;
   if (!cJSON_IsObject(params) && cJSON_IsObject(tc))
      params = cJSON_GetObjectItemCaseSensitive(tc, "arguments");
   const cJSON *args = params;
   const char *server_label = "antigravity";
   if (strcmp(tname, "call_mcp_tool") == 0 && cJSON_IsObject(params))
   {
      const char *mcp_srv =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "ServerName"));
      if (mcp_srv && mcp_srv[0])
         server_label = mcp_srv;
      const char *mcp_tool =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "ToolName"));
      if (mcp_tool && mcp_tool[0])
         tname = mcp_tool;
      const cJSON *mcp_args = cJSON_GetObjectItemCaseSensitive(params, "Arguments");
      if (!cJSON_IsObject(mcp_args))
         mcp_args = cJSON_GetObjectItemCaseSensitive(params, "arguments");
      if (cJSON_IsObject(mcp_args))
         args = mcp_args;
   }

   const cJSON *jidx = cJSON_GetObjectItemCaseSensitive(su, "step_index");
   int step_idx = cJSON_IsNumber(jidx) ? (int)jidx->valuedouble : -1;
   const char *state = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "state"));
   int is_done = (state && strcasecmp(state, "DONE") == 0);
   int already_started = (step_idx >= 0 && st->last_tool_step_plus1 == step_idx + 1);
   int already_done = (step_idx >= 0 && st->last_tool_done_step_plus1 == step_idx + 1);

   if (st->on_tool)
   {
      if (!is_done && already_started)
         return;
      if (is_done && already_done)
         return;
      char call_id[64];
      if (step_idx >= 0)
         snprintf(call_id, sizeof(call_id), "agy_step_%d", step_idx);
      else
         snprintf(call_id, sizeof(call_id), "agy_call_%d", st->tool_calls + 1);
      char *args_json = gemini_compact_args_json(args);
      if (!args_json)
         return;
      if (!already_started)
      {
         st->tool_calls++;
         if (step_idx >= 0)
            st->last_tool_step_plus1 = step_idx + 1;
         gemini_headless_tool_event_t start_ev = {.step_index = step_idx,
                                                  .is_done = 0,
                                                  .is_error = 0,
                                                  .duration_seconds = 0.0,
                                                  .call_id = call_id,
                                                  .server_label = server_label,
                                                  .tool_name = tname,
                                                  .arguments_json = args_json,
                                                  .output = NULL,
                                                  .error = NULL};
         st->on_tool(&start_ev, st->stream_ctx);
      }
      if (is_done)
      {
         if (step_idx >= 0)
            st->last_tool_done_step_plus1 = step_idx + 1;
         const cJSON *jdur = cJSON_GetObjectItemCaseSensitive(su, "duration_seconds");
         double dur = cJSON_IsNumber(jdur) ? jdur->valuedouble : 0.0;
         const char *raw_out =
             cJSON_IsObject(ti)
                 ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ti, "output"))
                 : NULL;
         const char *err = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "error"));
         int exit_rc = 0;
         int failed = gemini_tool_output_failed(err, raw_out, &exit_rc);
         char err_buf[160] = "";
         const char *err_str = NULL;
         if (failed)
         {
            if (err && err[0])
               err_str = err;
            else if (exit_rc != 0)
            {
               snprintf(err_buf, sizeof(err_buf), "%s exited with code %d", tname, exit_rc);
               err_str = err_buf;
            }
            else
               err_str = "tool execution failed";
         }
         char *trunc_out = NULL;
         const char *out_str = raw_out;
         if (raw_out && strlen(raw_out) > GEMINI_TOOL_OUT_PREVIEW_CAP)
         {
            size_t full_len = strlen(raw_out);
            trunc_out = malloc(GEMINI_TOOL_OUT_PREVIEW_CAP + 48u);
            if (trunc_out)
            {
               memcpy(trunc_out, raw_out, GEMINI_TOOL_OUT_PREVIEW_CAP);
               snprintf(trunc_out + GEMINI_TOOL_OUT_PREVIEW_CAP, 48u, "\n...[truncated %zu bytes]",
                        full_len - GEMINI_TOOL_OUT_PREVIEW_CAP);
               out_str = trunc_out;
            }
         }
         gemini_headless_tool_event_t done_ev = {.step_index = step_idx,
                                                 .is_done = 1,
                                                 .is_error = failed,
                                                 .duration_seconds = dur,
                                                 .call_id = call_id,
                                                 .server_label = server_label,
                                                 .tool_name = tname,
                                                 .arguments_json = args_json,
                                                 .output = out_str,
                                                 .error = err_str};
         st->on_tool(&done_ev, st->stream_ctx);
         free(trunc_out);
      }
      free(args_json);
      return;
   }

   if (is_done && already_started)
   {
      if (already_done)
         return;
      if (step_idx >= 0)
         st->last_tool_done_step_plus1 = step_idx + 1;
      const cJSON *jdur = cJSON_GetObjectItemCaseSensitive(su, "duration_seconds");
      double dur = cJSON_IsNumber(jdur) ? jdur->valuedouble : 0.0;
      const char *out = cJSON_IsObject(ti)
                            ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ti, "output"))
                            : NULL;
      const char *err = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "error"));
      int exit_rc = 0;
      int failed = gemini_tool_output_failed(err, out, &exit_rc);
      if (failed || dur >= 5.0)
      {
         char note[96];
         if (failed && exit_rc != 0 && dur > 0.05)
            snprintf(note, sizeof(note), "failed (exit %d, %.1fs)", exit_rc, dur);
         else if (failed && exit_rc != 0)
            snprintf(note, sizeof(note), "failed (exit %d)", exit_rc);
         else if (failed && dur > 0.05)
            snprintf(note, sizeof(note), "failed (%.1fs)", dur);
         else if (failed)
            snprintf(note, sizeof(note), "failed");
         else
            snprintf(note, sizeof(note), "done (%.1fs)", dur);
         gemini_emit_progress_line(st, tname, NULL, note);
      }
      return;
   }
   if (!is_done && already_started)
      return;

   st->tool_calls++;
   if (step_idx >= 0)
      st->last_tool_step_plus1 = step_idx + 1;
   static const char *const detail_keys[] = {
       "toolSummary", "command",      "CommandLine",   "cmd",   "path",        "Path",
       "file_path",   "AbsolutePath", "DirectoryPath", "query", "Query",       "pattern",
       "Pattern",     "url",          "Url",           "title", "Description", NULL};
   const char *raw_detail = gemini_pick_str(args, detail_keys);
   char clean[112];
   gemini_clean_detail(raw_detail, clean, sizeof(clean));
   gemini_emit_progress_line(st, tname, clean, NULL);
}

int gemini_headless_parse_line(const char *line, gemini_headless_state_t *st)
{
   if (!line || !st)
      return -1;
   while (*line == ' ' || *line == '\t' || *line == '\r' || *line == '\n')
      line++;
   if (!*line)
      return 0;
   cJSON *ev = cJSON_Parse(line);
   if (!ev || !cJSON_IsObject(ev))
   {
      cJSON_Delete(ev);
      return -1;
   }
   /* `agy -p --output-format stream-json` uses "event" ("init", "step_update",
    * "result", "error"); also accept "type" for compatibility. */
   const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "event"));
   if (!kind)
      kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "type"));
   if (!kind)
   {
      cJSON_Delete(ev);
      return 0;
   }
   if (strcmp(kind, "init") == 0)
   {
      st->saw_init = 1;
      const char *sid =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "conversation_id"));
      if (!sid || !sid[0])
         sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "session_id"));
      const char *model = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "model"));
      if (sid && sid[0])
         snprintf(st->session_id, sizeof(st->session_id), "%s", sid);
      if (model && model[0])
         snprintf(st->model, sizeof(st->model), "%s", model);
   }
   else if (strcmp(kind, "step_update") == 0)
   {
      const cJSON *su = cJSON_GetObjectItemCaseSensitive(ev, "step_update");
      if (!cJSON_IsObject(su))
         su = ev;
      const char *delta = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "text_delta"));
      if (delta && delta[0])
      {
         if (gemini_headless_append_text(st, delta) != 0)
         {
            cJSON_Delete(ev);
            return -1;
         }
      }
      const char *thought =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "thought_delta"));
      if (!thought || !thought[0])
         thought = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "thinking_delta"));
      if (thought && thought[0] && st->on_thinking)
         st->on_thinking(thought, st->stream_ctx);
      const char *step_type =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "step_type"));
      const cJSON *tc = cJSON_GetObjectItemCaseSensitive(su, "tool_call");
      const cJSON *ti = cJSON_GetObjectItemCaseSensitive(su, "tool_info");
      if (tc != NULL || cJSON_IsObject(ti) ||
          (step_type &&
           (strstr(step_type, "tool") || strstr(step_type, "command") || strstr(step_type, "mcp"))))
         gemini_handle_step_tool(su, tc, step_type, st);
      const cJSON *jidx = cJSON_GetObjectItemCaseSensitive(su, "step_index");
      int step_idx = cJSON_IsNumber(jidx) ? (int)jidx->valuedouble : -1;
      gemini_extract_step_usage(cJSON_GetObjectItemCaseSensitive(su, "usage"), step_idx, st);
      gemini_extract_step_usage(cJSON_GetObjectItemCaseSensitive(su, "stats"), step_idx, st);
   }
   else if (strcmp(kind, "message") == 0 || strcmp(kind, "assistant") == 0)
   {
      const char *role = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "role"));
      const char *content = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "content"));
      if ((!role || strcmp(role, "assistant") == 0) && content && content[0])
      {
         if (gemini_headless_append_text(st, content) != 0)
         {
            cJSON_Delete(ev);
            return -1;
         }
      }
      else
      {
         const cJSON *msg = cJSON_GetObjectItemCaseSensitive(ev, "message");
         const cJSON *blocks =
             cJSON_IsObject(msg) ? cJSON_GetObjectItemCaseSensitive(msg, "content") : NULL;
         if (cJSON_IsArray(blocks))
         {
            const cJSON *blk = NULL;
            cJSON_ArrayForEach(blk, blocks)
            {
               const char *btype =
                   cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(blk, "type"));
               const char *btext =
                   cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(blk, "text"));
               if (btype && strcmp(btype, "text") == 0 && btext && btext[0])
               {
                  if (gemini_headless_append_text(st, btext) != 0)
                  {
                     cJSON_Delete(ev);
                     return -1;
                  }
               }
            }
         }
      }
   }
   else if (strcmp(kind, "tool_use") == 0)
      st->tool_calls++;
   else if (strcmp(kind, "error") == 0)
   {
      const char *msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "message"));
      if (!msg)
      {
         const cJSON *eo = cJSON_GetObjectItemCaseSensitive(ev, "error");
         msg = cJSON_IsString(eo)
                   ? eo->valuestring
                   : cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(eo, "message"));
      }
      if (msg && msg[0])
         snprintf(st->error, sizeof(st->error), "%s", msg);
   }
   else if (strcmp(kind, "result") == 0)
   {
      st->saw_result = 1;
      const cJSON *res = cJSON_GetObjectItemCaseSensitive(ev, "result");
      if (!cJSON_IsObject(res))
         res = ev;
      if (!st->session_id[0])
      {
         const char *sid =
             cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "conversation_id"));
         if (!sid || !sid[0])
            sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "session_id"));
         if (!sid || !sid[0])
            sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "conversation_id"));
         if (!sid || !sid[0])
            sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "session_id"));
         if (sid && sid[0])
            snprintf(st->session_id, sizeof(st->session_id), "%s", sid);
      }
      if (!st->model[0])
      {
         const char *model = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "model"));
         if (!model || !model[0])
            model = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "model"));
         if (model && model[0])
            snprintf(st->model, sizeof(st->model), "%s", model);
      }
      const cJSON *is_err = cJSON_GetObjectItemCaseSensitive(res, "is_error");
      if (!is_err)
         is_err = cJSON_GetObjectItemCaseSensitive(ev, "is_error");
      const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "status"));
      if (!status || !status[0])
         status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "status"));
      st->result_ok = (!cJSON_IsTrue(is_err) && gemini_status_is_ok(status)) ? 1 : 0;
      if (!st->result_ok)
      {
         const cJSON *eo = cJSON_GetObjectItemCaseSensitive(res, "error");
         if (!eo)
            eo = cJSON_GetObjectItemCaseSensitive(ev, "error");
         const char *msg =
             cJSON_IsString(eo)
                 ? eo->valuestring
                 : cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(eo, "message"));
         if (!msg || !msg[0])
            msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "message"));
         if (!msg || !msg[0])
            msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "message"));
         if (msg && msg[0])
            snprintf(st->error, sizeof(st->error), "%s", msg);
      }
      else if (!st->response || !st->response[0])
      {
         const char *final_text =
             cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "response"));
         if (!final_text || !final_text[0])
            final_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "result"));
         if (!final_text || !final_text[0])
            final_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "text"));
         if (!final_text || !final_text[0])
            final_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "text"));
         if (!final_text || !final_text[0])
            final_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "content"));
         if (!final_text || !final_text[0])
            final_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "content"));
         if (!final_text || !final_text[0])
            final_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "output"));
         if (!final_text || !final_text[0])
            final_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "output"));
         if (!final_text || !final_text[0])
            final_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "message"));
         if (!final_text || !final_text[0])
            final_text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "message"));
         if (final_text && final_text[0] && gemini_headless_append_text(st, final_text) != 0)
         {
            cJSON_Delete(ev);
            return -1;
         }
         if (!st->response || !st->response[0])
         {
            const cJSON *msg = cJSON_GetObjectItemCaseSensitive(res, "message");
            if (!cJSON_IsObject(msg))
               msg = cJSON_GetObjectItemCaseSensitive(ev, "message");
            const cJSON *blocks =
                cJSON_IsObject(msg) ? cJSON_GetObjectItemCaseSensitive(msg, "content") : NULL;
            if (cJSON_IsArray(blocks))
            {
               const cJSON *blk = NULL;
               cJSON_ArrayForEach(blk, blocks)
               {
                  const char *btype =
                      cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(blk, "type"));
                  const char *btext =
                      cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(blk, "text"));
                  if ((!btype || strcmp(btype, "text") == 0) && btext && btext[0] &&
                      gemini_headless_append_text(st, btext) != 0)
                  {
                     cJSON_Delete(ev);
                     return -1;
                  }
               }
            }
         }
      }
      if (!st->saw_step_usage)
      {
         gemini_extract_usage(cJSON_GetObjectItemCaseSensitive(res, "usage"), st);
         gemini_extract_usage(cJSON_GetObjectItemCaseSensitive(res, "stats"), st);
         if (res != ev)
         {
            gemini_extract_usage(cJSON_GetObjectItemCaseSensitive(ev, "usage"), st);
            gemini_extract_usage(cJSON_GetObjectItemCaseSensitive(ev, "stats"), st);
         }
      }
   }
   cJSON_Delete(ev);
   return 0;
}
