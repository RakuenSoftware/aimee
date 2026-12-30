/* aimee_frontend_anthropic.c -- Anthropic Messages API (/v1/messages) <-> IR.
 * Parse only in this slice; render lands with the response path. See aimee_frontend.h. */
#include <aimee/translation/aimee_frontend.h>
#include "tool_result_ir.h"
#include <aimee/translation/aimee_backend.h>

#include "cJSON.h"
#include "anthropic_refusal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "translation_util.h"

/* Cache mode and lifetime enter IR explicitly; the original block retains
 * native extensions for verified same-protocol replay. */
static char *parse_cache_control(const cJSON *block)
{
   const cJSON *cc = cJSON_GetObjectItemCaseSensitive((cJSON *)block, "cache_control");
   if (!cc || !cJSON_IsObject(cc))
      return NULL;
   const char *t = ostr(cc, "type");
   return dupstr(t ? t : "");
}

int anthropic_ir_parse_tool(const cJSON *t, aimee_tool_t *out)
{
   if (!cJSON_IsObject(t) || !out)
      return -1;
   out->name = dupstr(ostr(t, "name"));
   out->description = dupstr(ostr(t, "description"));
   out->cache_control = parse_cache_control(t);
   out->cache_ttl = dupstr(ostr(cJSON_GetObjectItemCaseSensitive(t, "cache_control"), "ttl"));
   out->raw = cJSON_Duplicate(t, 1);
   const cJSON *schema = cJSON_GetObjectItemCaseSensitive((cJSON *)t, "input_schema");
   out->schema = schema ? cJSON_Duplicate(schema, 1) : NULL;
   const char *native_type = ostr(t, "type");
   if (native_type && strcmp(native_type, "custom"))
   {
      out->kind = AIMEE_TOOL_HOSTED;
      out->provider_wire = AIMEE_WIRE_ANTHROPIC;
      out->native_type = dupstr(native_type);
      out->native_options = cJSON_Duplicate(t, 1);
      if (!out->native_type || !out->native_options)
         return -1;
      const char *fields[] = {"type", "name", "description", "input_schema", "cache_control"};
      for (size_t j = 0; j < sizeof fields / sizeof fields[0]; j++)
         cJSON_DeleteItemFromObjectCaseSensitive(out->native_options, fields[j]);
   }
   const cJSON *strict = cJSON_GetObjectItemCaseSensitive(t, "strict");
   const cJSON *defer = cJSON_GetObjectItemCaseSensitive(t, "defer_loading");
   if ((strict && !cJSON_IsBool(strict)) || (defer && !cJSON_IsBool(defer)))
   {
      return -1;
   }
   out->strict = !strict                ? AIMEE_STRICT_UNSET
                 : cJSON_IsTrue(strict) ? AIMEE_STRICT_TRUE
                                        : AIMEE_STRICT_FALSE;
   out->has_defer_loading = defer != NULL;
   out->defer_loading = cJSON_IsTrue(defer);
   if (!out->raw || (schema && !out->schema))
      return -1;
   return aimee_ir_tool_valid(out) ? 0 : -1;
}

static int parse_content(const cJSON *content, aimee_block_t **out, int *n);

static int anthropic_array_has_media(const cJSON *arr)
{
   if (!arr || !cJSON_IsArray(arr))
      return 0;
   const cJSON *it = NULL;
   cJSON_ArrayForEach(it, arr)
   {
      const char *t = ostr(it, "type");
      if (t && (strcmp(t, "image") == 0 || strcmp(t, "document") == 0))
         return 1;
   }
   return 0;
}

/* Parse one Anthropic content block into `b`. */
void anthropic_ir_parse_block(const cJSON *el, aimee_block_t *b)
{
   memset(b, 0, sizeof *b);
   b->raw = cJSON_Duplicate(el, 1);
   b->cache_control = parse_cache_control(el);
   b->cache_ttl = dupstr(ostr(cJSON_GetObjectItemCaseSensitive(el, "cache_control"), "ttl"));
   const char *type = ostr(el, "type");
   if (!type)
   {
      b->type = AIMEE_BLK_UNKNOWN;
      return;
   }
   if (strcmp(type, "text") == 0)
   {
      b->type = AIMEE_BLK_TEXT;
      b->text = dupstr(ostr(el, "text"));
   }
   else if (strcmp(type, "thinking") == 0)
   {
      b->type = AIMEE_BLK_THINKING;
      b->text = dupstr(ostr(el, "thinking"));
      b->thinking_signature = dupstr(ostr(el, "signature"));
   }
   else if (strcmp(type, "redacted_thinking") == 0)
   {
      b->type = AIMEE_BLK_THINKING;
      b->thinking_redacted = dupstr(ostr(el, "data"));
   }
   else if (strcmp(type, "tool_use") == 0)
   {
      b->type = AIMEE_BLK_TOOL_USE;
      b->tool_id = dupstr(ostr(el, "id"));
      b->tool_name = dupstr(ostr(el, "name"));
      const cJSON *input = cJSON_GetObjectItemCaseSensitive((cJSON *)el, "input");
      b->tool_input = input ? cJSON_Duplicate(input, 1) : NULL; /* OPAQUE: verbatim */
   }
   else if (strcmp(type, "tool_result") == 0)
   {
      b->type = AIMEE_BLK_TOOL_RESULT;
      b->tool_id = dupstr(ostr(el, "tool_use_id"));
      const cJSON *iserr = cJSON_GetObjectItemCaseSensitive((cJSON *)el, "is_error");
      b->tool_is_error = (iserr && cJSON_IsTrue(iserr)) ? 1 : 0;
      const cJSON *content = cJSON_GetObjectItemCaseSensitive((cJSON *)el, "content");
      if (anthropic_array_has_media(content))
      {
         aimee_block_t *children = NULL;
         int n_children = 0;
         if (parse_content(content, &children, &n_children) == 0 && n_children > 0)
         {
            b->tool_result = tool_result_ir_encode(children, n_children);
            for (int k = 0; k < n_children; k++)
               aimee_block_free_contents(&children[k]);
            free(children);
         }
         else
            b->tool_result = content ? cJSON_Duplicate(content, 1) : NULL;
      }
      else
         b->tool_result = content ? cJSON_Duplicate(content, 1) : NULL;
   }
   else if (strcmp(type, "image") == 0 || strcmp(type, "document") == 0)
   {
      b->type = (strcmp(type, "image") == 0) ? AIMEE_BLK_IMAGE : AIMEE_BLK_DOCUMENT;
      const cJSON *src = cJSON_GetObjectItemCaseSensitive((cJSON *)el, "source");
      if (src && cJSON_IsObject(src))
      {
         b->media_type = dupstr(ostr(src, "media_type"));
         /* base64 payload OR a url, whichever the source carries */
         const char *data = ostr(src, "data");
         b->media_ref = dupstr(data ? data : ostr(src, "url"));
      }
   }
   else if (strcmp(type, "server_tool_use") == 0)
   {
      /* Provider-executed server tool call replayed by an Anthropic client on
       * subsequent turns. Admit as assistant text summary (with raw retained)
       * so multi-turn IR admission succeeds cleanly across every backend. */
      const char *name = ostr(el, "name");
      const cJSON *input = cJSON_GetObjectItemCaseSensitive((cJSON *)el, "input");
      const char *sub_tool = cJSON_IsObject(input) ? ostr(input, "tool") : NULL;
      char summary[256];
      snprintf(summary, sizeof summary, "[server_tool_use %s%s%s]", name && name[0] ? name : "tool",
               sub_tool && sub_tool[0] ? "/" : "", sub_tool && sub_tool[0] ? sub_tool : "");
      b->type = AIMEE_BLK_TEXT;
      b->text = dupstr(summary);
   }
   else if (strcmp(type, "code_execution_tool_result") == 0 ||
            strcmp(type, "web_search_tool_result") == 0 ||
            strcmp(type, "web_fetch_tool_result") == 0)
   {
      const cJSON *content = cJSON_GetObjectItemCaseSensitive((cJSON *)el, "content");
      const char *snippet = NULL;
      if (cJSON_IsObject(content))
      {
         snippet = ostr(content, "message");
         if (!snippet || !snippet[0])
            snippet = ostr(content, "stdout");
         if (!snippet || !snippet[0])
            snippet = ostr(content, "text");
      }
      char summary[384];
      snprintf(summary, sizeof summary, "[%s]%s%.*s", type, (snippet && snippet[0]) ? ": " : "",
               256, snippet ? snippet : "");
      b->type = AIMEE_BLK_TEXT;
      b->text = dupstr(summary);
   }
   else
   {
      b->type = AIMEE_BLK_UNKNOWN;
   }
}

/* Parse a `content` value (string shorthand OR block array) into a block array. */
static int parse_content(const cJSON *content, aimee_block_t **out, int *n)
{
   *out = NULL;
   *n = 0;
   if (!content)
      return 0;
   if (cJSON_IsString(content))
   {
      aimee_block_t *b = calloc(1, sizeof(aimee_block_t));
      if (!b)
         return -1;
      b->type = AIMEE_BLK_TEXT;
      b->text = dupstr(content->valuestring);
      *out = b;
      *n = 1;
      return 0;
   }
   if (!cJSON_IsArray(content))
      return 0;
   int cnt = cJSON_GetArraySize((cJSON *)content);
   if (cnt <= 0)
      return 0;
   aimee_block_t *arr = calloc((size_t)cnt, sizeof(aimee_block_t));
   if (!arr)
      return -1;
   int i = 0;
   const cJSON *el = NULL;
   cJSON_ArrayForEach(el, content)
   {
      anthropic_ir_parse_block(el, &arr[i++]);
   }
   *out = arr;
   *n = cnt;
   return 0;
}

int anthropic_frontend_parse(const cJSON *req, aimee_request_t *out, char *err, size_t errn)
{
   if (out)
      memset(out, 0, sizeof *out);
   if (!req || !cJSON_IsObject(req) || !out)
   {
      if (err && errn)
         snprintf(err, errn, "anthropic_frontend_parse: null/non-object request");
      return -1;
   }
   out->frontend = AIMEE_WIRE_ANTHROPIC;
   out->raw = cJSON_Duplicate(req, 1); /* whole-request sidecar for same-protocol replay */
   out->model = dupstr(ostr(req, "model"));

   const cJSON *mt = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "max_tokens");
   if (mt && cJSON_IsNumber(mt))
   {
      out->max_tokens = mt->valueint;
      out->has_max_tokens = 1;
   }
   const cJSON *temp = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "temperature");
   if (temp && cJSON_IsNumber(temp))
   {
      out->temperature = temp->valuedouble;
      out->has_temperature = 1;
   }
   const cJSON *top_p = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "top_p");
   if (top_p && cJSON_IsNumber(top_p))
   {
      out->top_p = top_p->valuedouble;
      out->has_top_p = 1;
   }
   const cJSON *top_k = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "top_k");
   if (top_k && cJSON_IsNumber(top_k))
   {
      out->top_k = top_k->valueint;
      out->has_top_k = 1;
   }
   const cJSON *meta = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "metadata");
   if (meta && !cJSON_IsNull(meta))
      out->metadata = cJSON_Duplicate(meta, 1);
   const cJSON *stier = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "service_tier");
   if (stier && cJSON_IsString(stier) && stier->valuestring)
      out->service_tier = strdup(stier->valuestring);
   const cJSON *think = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "thinking");
   if (think && !cJSON_IsNull(think))
      out->thinking = cJSON_Duplicate(think, 1);
   const cJSON *stream = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "stream");
   out->stream = (stream && cJSON_IsTrue(stream)) ? 1 : 0;

   /* system: string -> one text block; array -> blocks */
   const cJSON *sys = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "system");
   out->system_scalar = cJSON_IsString(sys);
   if (parse_content(sys, &out->system, &out->n_system) != 0)
      goto oom;

   /* messages */
   const cJSON *msgs = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "messages");
   if (msgs && cJSON_IsArray(msgs))
   {
      int mc = cJSON_GetArraySize((cJSON *)msgs);
      if (mc > 0)
      {
         out->messages = calloc((size_t)mc, sizeof(aimee_message_t));
         if (!out->messages)
            goto oom;
         out->n_messages = mc;
         int i = 0;
         const cJSON *m = NULL;
         cJSON_ArrayForEach(m, msgs)
         {
            out->messages[i].role = dupstr(ostr(m, "role"));
            out->messages[i].content_scalar =
                cJSON_IsString(cJSON_GetObjectItemCaseSensitive(m, "content"));
            out->messages[i].raw = cJSON_Duplicate(m, 1);
            const cJSON *content = cJSON_GetObjectItemCaseSensitive((cJSON *)m, "content");
            if (parse_content(content, &out->messages[i].blocks, &out->messages[i].n_blocks) != 0)
               goto oom;
            i++;
         }
      }
   }

   /* tools */
   const cJSON *tools = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "tools");
   if (tools && cJSON_IsArray(tools))
   {
      int tc = cJSON_GetArraySize((cJSON *)tools);
      if (tc > 0)
      {
         out->tools = calloc((size_t)tc, sizeof(aimee_tool_t));
         if (!out->tools)
            goto oom;
         out->n_tools = tc;
         int i = 0;
         const cJSON *t = NULL;
         cJSON_ArrayForEach(t, tools)
         {
            if (anthropic_ir_parse_tool(t, &out->tools[i]) != 0)
            {
               if (err && errn)
                  snprintf(err, errn, "invalid Anthropic tool definition");
               aimee_request_free(out);
               return -1;
            }
            i++;
         }
      }
   }

   /* tool_choice: {type:auto|any|tool|none, name?, disable_parallel_tool_use?} */
   const cJSON *tc = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "tool_choice");
   if (tc && !cJSON_IsNull(tc))
   {
      const char *type = cJSON_IsObject(tc) ? ostr(tc, "type") : NULL;
      if (type && strcmp(type, "auto") == 0)
         out->tool_choice = AIMEE_TOOL_CHOICE_AUTO;
      else if (type && strcmp(type, "any") == 0)
         out->tool_choice = AIMEE_TOOL_CHOICE_ANY;
      else if (type && strcmp(type, "none") == 0)
         out->tool_choice = AIMEE_TOOL_CHOICE_NONE;
      else if (type && strcmp(type, "tool") == 0 && ostr(tc, "name") && ostr(tc, "name")[0])
      {
         out->tool_choice = AIMEE_TOOL_CHOICE_TOOL;
         out->tool_choice_name = dupstr(ostr(tc, "name"));
         if (!out->tool_choice_name)
            goto oom;
      }
      else
      {
         if (err && errn)
            snprintf(err, errn, "anthropic_frontend_parse: unsupported tool_choice");
         aimee_request_free(out);
         return -1;
      }
      const cJSON *dp = cJSON_GetObjectItemCaseSensitive((cJSON *)tc, "disable_parallel_tool_use");
      if (cJSON_IsBool(dp))
      {
         out->has_parallel_tool_calls = 1;
         out->parallel_tool_calls = !cJSON_IsTrue(dp);
      }
   }

   const cJSON *effort = cJSON_GetObjectItemCaseSensitive(
       cJSON_GetObjectItemCaseSensitive(req, "output_config"), "effort");
   if (effort && (!cJSON_IsString(effort) ||
                  aimee_ir_effort_parse(effort->valuestring, &out->reasoning_effort)))
   {
      aimee_request_free(out);
      return -1;
   }
   const cJSON *format = cJSON_GetObjectItemCaseSensitive(
       cJSON_GetObjectItemCaseSensitive(req, "output_config"), "format");
   if (format && !cJSON_IsNull(format))
   {
      const char *type = ostr(format, "type");
      const cJSON *schema = cJSON_GetObjectItemCaseSensitive(format, "schema");
      if (!type || strcmp(type, "json_schema") || !cJSON_IsObject(schema))
      {
         if (err && errn)
            snprintf(err, errn, "invalid or unsupported Anthropic output format");
         aimee_request_free(out);
         return -1;
      }
      out->output_format.kind = AIMEE_OUTPUT_JSON_SCHEMA;
      out->output_format.strict = AIMEE_STRICT_TRUE;
      out->output_format.schema = cJSON_Duplicate(schema, 1);
      if (!out->output_format.schema)
         goto oom;
   }

   /* stop_sequences */
   const cJSON *stop = cJSON_GetObjectItemCaseSensitive((cJSON *)req, "stop_sequences");
   if (stop && cJSON_IsArray(stop))
   {
      int sc = cJSON_GetArraySize((cJSON *)stop);
      if (sc > 0)
      {
         out->stop_sequences = calloc((size_t)sc, sizeof(char *));
         if (!out->stop_sequences)
            goto oom;
         int i = 0;
         const cJSON *s = NULL;
         cJSON_ArrayForEach(s, stop)
         {
            if (cJSON_IsString(s))
               out->stop_sequences[out->n_stop++] = dupstr(s->valuestring);
            (void)i;
         }
      }
   }
   if (aimee_anthropic_bind_request(req, out))
   {
      aimee_request_free(out);
      if (err && errn)
         snprintf(err, errn, "cannot bind native thinking replay prefix");
      return -1;
   }
   return 0;

oom:
   if (err && errn)
      snprintf(err, errn, "anthropic_frontend_parse: out of memory");
   aimee_request_free(out);
   return -1;
}

/* canonical stop_reason -> Anthropic vocabulary */
static const char *anthropic_stop(const aimee_response_t *r)
{
   switch (r->stop_reason)
   {
   case AIMEE_STOP_END_TURN:
      return "end_turn";
   case AIMEE_STOP_TOOL_USE:
      return "tool_use";
   case AIMEE_STOP_MAX_TOKENS:
      return "max_tokens";
   case AIMEE_STOP_STOP_SEQUENCE:
      return "stop_sequence";
   case AIMEE_STOP_CONTENT_FILTER:
      return "refusal";
   default:
      /* preserve a provider-specific value if the canonical enum was UNKNOWN */
      return r->raw_stop_reason ? r->raw_stop_reason : "end_turn";
   }
}

cJSON *anthropic_frontend_render(const aimee_response_t *r)
{
   if (!r)
      return NULL;
   if (r->refusal && (r->stop_reason != AIMEE_STOP_CONTENT_FILTER || r->error_message ||
                      !aimee_refusal_details_valid(r->refusal)))
      return NULL;
   if (r->error_message)
   {
      cJSON *failure = cJSON_CreateObject();
      cJSON *error = cJSON_AddObjectToObject(failure, "error");
      if (!failure || !error || !cJSON_AddStringToObject(error, "type", "upstream_error") ||
          !cJSON_AddStringToObject(error, "message", r->error_message))
      {
         cJSON_Delete(failure);
         return NULL;
      }
      return failure;
   }
   /* This wire requires numeric totals; unknown usage cannot become zero. */
   if (r->usage_unobserved)
      return NULL;
   cJSON *out = cJSON_CreateObject();
   cJSON_AddStringToObject(out, "id", r->id ? r->id : "");
   cJSON_AddStringToObject(out, "type", "message");
   cJSON_AddStringToObject(out, "role", r->role ? r->role : "assistant");
   if (r->model)
      cJSON_AddStringToObject(out, "model", r->model);
   cJSON *content = cJSON_AddArrayToObject(out, "content");
   for (int i = 0; i < r->n_content; i++)
   {
      const aimee_block_t *b = &r->content[i];
      if (!anthropic_ir_block_replayable(b))
         continue;
      cJSON *el = anthropic_ir_render_block(b);
      if (!el || !cJSON_AddItemToArray(content, el))
      {
         cJSON_Delete(el);
         cJSON_Delete(out);
         return NULL;
      }
   }
   cJSON_AddStringToObject(out, "stop_reason", anthropic_stop(r));
   if (r->refusal)
   {
      cJSON *details = anthropic_refusal_json(r->refusal);
      if (!details || !cJSON_AddItemToObject(out, "stop_details", details))
      {
         cJSON_Delete(details);
         cJSON_Delete(out);
         return NULL;
      }
   }

   cJSON_AddNullToObject(out, "stop_sequence");
   cJSON *usage = cJSON_AddObjectToObject(out, "usage");
   cJSON_AddNumberToObject(usage, "input_tokens", (double)r->usage_in);
   cJSON_AddNumberToObject(usage, "output_tokens", (double)r->usage_out);
   if (r->usage_cache_read)
      cJSON_AddNumberToObject(usage, "cache_read_input_tokens", (double)r->usage_cache_read);
   if (r->usage_cache_write)
      cJSON_AddNumberToObject(usage, "cache_creation_input_tokens", (double)r->usage_cache_write);
   return out;
}
