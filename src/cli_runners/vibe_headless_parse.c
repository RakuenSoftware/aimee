/* vibe_headless_parse.c: JSONL streaming entry + export.json parser for
 * `vibe -p --output streaming --output-dir <dir>`. */
#include "vibe_headless.h"

#include "cJSON.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define VIBE_MAX_RESPONSE_BYTES   (4u * 1024u * 1024u)
#define VIBE_MAX_EXPORT_BYTES     (2u * 1024u * 1024u)
#define VIBE_TOOL_OUT_PREVIEW_CAP 1536u
#define VIBE_TOOL_ARG_STR_CAP     512u

int vibe_headless_append_text(vibe_headless_state_t *st, const char *text)
{
   if (!st || !text || !text[0])
      return 0;
   size_t add = strlen(text);
   if (add > VIBE_MAX_RESPONSE_BYTES || st->response_len > VIBE_MAX_RESPONSE_BYTES - add)
      return -1;
   size_t sep = (st->response_len > 0 && st->response[st->response_len - 1] != '\n') ? 1u : 0u;
   size_t need = st->response_len + sep + add + 1u;
   if (need > st->response_cap)
   {
      size_t cap = st->response_cap ? st->response_cap : 4096u;
      while (cap < need)
         cap *= 2u;
      if (cap > VIBE_MAX_RESPONSE_BYTES + 1u)
         cap = VIBE_MAX_RESPONSE_BYTES + 1u;
      char *tmp = realloc(st->response, cap);
      if (!tmp)
         return -1;
      st->response = tmp;
      st->response_cap = cap;
   }
   if (sep)
      st->response[st->response_len++] = '\n';
   memcpy(st->response + st->response_len, text, add);
   st->response_len += add;
   st->response[st->response_len] = '\0';
   if (st->on_text)
   {
      if (st->progress_text_emitted || sep)
      {
         st->on_text("\n", st->stream_ctx);
         st->progress_text_emitted = 0;
      }
      st->on_text(text, st->stream_ctx);
   }
   return 0;
}

void vibe_headless_state_free(vibe_headless_state_t *st)
{
   if (!st)
      return;
   free(st->response);
   st->response = NULL;
   st->response_len = 0;
   st->response_cap = 0;
}

static int vibe_json_int(const cJSON *obj, const char *key)
{
   const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
   return cJSON_IsNumber(v) ? (int)v->valuedouble : 0;
}

static void vibe_copy_preview(const char *src, char *dst, size_t cap)
{
   if (!dst || cap == 0)
      return;
   dst[0] = '\0';
   if (!src || !src[0])
      return;
   size_t n = strlen(src);
   if (n >= cap)
   {
      size_t keep = cap > 4 ? cap - 4 : 0;
      if (keep > 0)
         memcpy(dst, src, keep);
      memcpy(dst + keep, "...", 4);
   }
   else
   {
      memcpy(dst, src, n + 1);
   }
}

static void vibe_emit_effect(const cJSON *root, vibe_headless_state_t *st)
{
   st->tool_calls++;
   st->step_counter++;
   int step_idx = st->step_counter;

   const cJSON *detail = cJSON_GetObjectItemCaseSensitive(root, "detail");
   const cJSON *state = cJSON_GetObjectItemCaseSensitive(root, "state");
   const char *call_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "id"));
   const char *tname =
       cJSON_IsObject(detail)
           ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(detail, "toolName"))
           : NULL;
   if (!tname || !tname[0])
      tname = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "title"));
   if (!tname || !tname[0])
      tname = "tool";

   char args_preview[VIBE_TOOL_ARG_STR_CAP] = "{}";
   if (cJSON_IsObject(detail))
   {
      const cJSON *args = cJSON_GetObjectItemCaseSensitive(detail, "arguments");
      const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(detail, "command");
      if (cJSON_IsString(args) && args->valuestring[0])
         vibe_copy_preview(args->valuestring, args_preview, sizeof(args_preview));
      else if (cJSON_IsObject(args) || cJSON_IsArray(args))
      {
         char *printed = cJSON_PrintUnformatted(args);
         if (printed)
         {
            vibe_copy_preview(printed, args_preview, sizeof(args_preview));
            free(printed);
         }
      }
      else if (cJSON_IsString(cmd) && cmd->valuestring[0])
         snprintf(args_preview, sizeof(args_preview), "{\"command\":\"%.460s\"}", cmd->valuestring);
   }

   int is_error = 0;
   char out_preview[VIBE_TOOL_OUT_PREVIEW_CAP] = "";
   char err_preview[512] = "";
   if (cJSON_IsObject(state))
   {
      const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(state, "status"));
      if (status && (strcasecmp(status, "failed") == 0 || strcasecmp(status, "error") == 0 ||
                     strcasecmp(status, "cancelled") == 0))
         is_error = 1;
      const cJSON *err = cJSON_GetObjectItemCaseSensitive(state, "error");
      if (cJSON_IsObject(err))
      {
         const char *emsg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(err, "message"));
         if (emsg && emsg[0])
         {
            is_error = 1;
            vibe_copy_preview(emsg, err_preview, sizeof(err_preview));
         }
      }
      else if (cJSON_IsString(err) && err->valuestring[0])
      {
         is_error = 1;
         vibe_copy_preview(err->valuestring, err_preview, sizeof(err_preview));
      }
      const cJSON *output = cJSON_GetObjectItemCaseSensitive(state, "output");
      if (cJSON_IsString(output) && output->valuestring[0])
         vibe_copy_preview(output->valuestring, out_preview, sizeof(out_preview));
      else if (cJSON_IsObject(output) || cJSON_IsArray(output))
      {
         char *printed = cJSON_PrintUnformatted(output);
         if (printed)
         {
            vibe_copy_preview(printed, out_preview, sizeof(out_preview));
            free(printed);
         }
      }
   }

   if (st->on_tool)
   {
      gemini_headless_tool_event_t start_ev = {.step_index = step_idx,
                                               .is_done = 0,
                                               .is_error = 0,
                                               .call_id = call_id ? call_id : "",
                                               .server_label = "vibe",
                                               .tool_name = tname,
                                               .arguments_json = args_preview};
      st->on_tool(&start_ev, st->stream_ctx);

      gemini_headless_tool_event_t done_ev = {.step_index = step_idx,
                                              .is_done = 1,
                                              .is_error = is_error,
                                              .call_id = call_id ? call_id : "",
                                              .server_label = "vibe",
                                              .tool_name = tname,
                                              .arguments_json = args_preview,
                                              .output = out_preview[0] ? out_preview : NULL,
                                              .error = err_preview[0] ? err_preview : NULL};
      st->on_tool(&done_ev, st->stream_ctx);
   }
   else if (st->emit_progress_text && st->on_text)
   {
      char line[256];
      snprintf(line, sizeof(line), "%s> %s%s\n", st->progress_text_emitted ? "" : "\n", tname,
               is_error ? " (failed)" : "");
      st->on_text(line, st->stream_ctx);
      st->progress_text_emitted = 1;
   }
}

static int vibe_extract_message_content(const cJSON *content, vibe_headless_state_t *st)
{
   if (cJSON_IsString(content) && content->valuestring[0])
      return vibe_headless_append_text(st, content->valuestring);
   if (cJSON_IsArray(content))
   {
      const cJSON *blk = NULL;
      cJSON_ArrayForEach(blk, content)
      {
         if (!cJSON_IsObject(blk))
            continue;
         const char *btype = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(blk, "type"));
         if (btype && strcmp(btype, "thinking") == 0)
         {
            const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(blk, "text"));
            if (!t)
               t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(blk, "thinking"));
            if (t && t[0] && st->on_thinking)
               st->on_thinking(t, st->stream_ctx);
            continue;
         }
         if (!btype || strcmp(btype, "text") == 0)
         {
            const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(blk, "text"));
            if (t && t[0] && vibe_headless_append_text(st, t) != 0)
               return -1;
         }
      }
   }
   return 0;
}

int vibe_headless_parse_line(const char *line, vibe_headless_state_t *st)
{
   if (!line || !st)
      return -1;
   while (*line == ' ' || *line == '\t' || *line == '\r' || *line == '\n')
      line++;
   if (!*line)
      return 0;
   if (*line != '{')
      return -1;

   cJSON *root = cJSON_Parse(line);
   if (!cJSON_IsObject(root))
   {
      cJSON_Delete(root);
      return -1;
   }

   /* Capture sessionId / session_id from any entry. */
   const char *sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "sessionId"));
   if (!sid || !sid[0])
      sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "session_id"));
   if (sid && sid[0] && !st->session_id[0])
      snprintf(st->session_id, sizeof(st->session_id), "%s", sid);

   const char *etype = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "type"));
   const char *role = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "role"));

   /* Skip discarded draft entries emitted during retries/rebuilds. */
   const cJSON *discarded = cJSON_GetObjectItemCaseSensitive(root, "discarded");
   if (cJSON_IsTrue(discarded))
   {
      cJSON_Delete(root);
      return 0;
   }

   if (etype && strcmp(etype, "reasoning") == 0)
   {
      const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "text"));
      if (text && text[0] && st->on_thinking)
         st->on_thinking(text, st->stream_ctx);
      cJSON_Delete(root);
      return 0;
   }

   if (etype && strcmp(etype, "effect") == 0)
   {
      vibe_emit_effect(root, st);
      cJSON_Delete(root);
      return 0;
   }

   if ((etype && strcmp(etype, "message") == 0) || (!etype && role && role[0]))
   {
      if (role && strcmp(role, "assistant") == 0)
      {
         const char *rc =
             cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "reasoning_content"));
         if (rc && rc[0] && st->on_thinking)
            st->on_thinking(rc, st->stream_ctx);
         const cJSON *content = cJSON_GetObjectItemCaseSensitive(root, "content");
         if (vibe_extract_message_content(content, st) != 0)
         {
            cJSON_Delete(root);
            return -1;
         }
      }
      cJSON_Delete(root);
      return 0;
   }

   if (etype && strcmp(etype, "error") == 0)
   {
      const char *msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "message"));
      if (!msg)
         msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "error"));
      if (msg && msg[0])
         snprintf(st->error, sizeof(st->error), "%s", msg);
      st->saw_result = 1;
      st->result_ok = 0;
      cJSON_Delete(root);
      return 0;
   }

   cJSON_Delete(root);
   return 0;
}

int vibe_headless_parse_export(const char *export_path, vibe_headless_state_t *st)
{
   if (!export_path || !export_path[0] || !st)
      return -1;
   int fd = open(export_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
   if (fd < 0)
      return -1;
   char *buf = malloc(VIBE_MAX_EXPORT_BYTES + 1u);
   if (!buf)
   {
      close(fd);
      return -1;
   }
   size_t used = 0;
   ssize_t n;
   while (used < VIBE_MAX_EXPORT_BYTES &&
          (n = read(fd, buf + used, VIBE_MAX_EXPORT_BYTES - used)) > 0)
      used += (size_t)n;
   close(fd);
   if (n < 0 || used == 0)
   {
      free(buf);
      return -1;
   }
   buf[used] = '\0';

   cJSON *root = cJSON_Parse(buf);
   free(buf);
   if (!cJSON_IsObject(root))
   {
      cJSON_Delete(root);
      return -1;
   }

   const char *sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "session_id"));
   if (sid && sid[0])
      snprintf(st->session_id, sizeof(st->session_id), "%s", sid);

   const char *outcome = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "outcome"));
   if (outcome && outcome[0])
   {
      st->saw_result = 1;
      st->result_ok = (strcasecmp(outcome, "finished") == 0) ? 1 : 0;
   }

   const cJSON *err = cJSON_GetObjectItemCaseSensitive(root, "error");
   if (cJSON_IsObject(err))
   {
      const char *emsg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(err, "message"));
      if (emsg && emsg[0] && !st->error[0])
         snprintf(st->error, sizeof(st->error), "%s", emsg);
   }

   const cJSON *usage = cJSON_GetObjectItemCaseSensitive(root, "usage");
   if (cJSON_IsObject(usage))
   {
      int in_tok = vibe_json_int(usage, "input_tokens");
      int out_tok = vibe_json_int(usage, "output_tokens");
      int cached = vibe_json_int(usage, "cached_input_tokens");
      if (in_tok > 0)
         st->prompt_tokens = in_tok;
      if (out_tok > 0)
         st->completion_tokens = out_tok;
      if (cached > 0)
         st->cached_tokens = cached;
   }

   const cJSON *cfg = cJSON_GetObjectItemCaseSensitive(root, "config");
   if (cJSON_IsObject(cfg) && !st->model[0])
   {
      const char *m = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "active_model"));
      if (m && m[0])
         snprintf(st->model, sizeof(st->model), "%s", m);
   }

   cJSON_Delete(root);
   return 0;
}
