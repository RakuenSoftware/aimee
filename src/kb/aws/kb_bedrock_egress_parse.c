/* kb_bedrock_egress_parse.c: Bedrock Converse strict JSON validator, non-stream
 * response parser, and AWS EventStream frame decoder. */
#include "../kb_bedrock_egress.h"
#include "kb_bedrock_egress_internal.h"

#include "cJSON.h"

#include <limits.h>
#include <math.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(AIMEE_STREAM_MAX_TOOLS == 64, "Bedrock stream index cap drift");
_Static_assert(AWS_ES_MAX_MESSAGE == KB_BEDROCK_BODY_MAX, "eventstream cap drift");

struct kb_bedrock_stream
{
   unsigned char *buffer;
   size_t length, offset, capacity;
   kb_bedrock_stream_callback_t callback;
   void *context;
   converse_stream_state_t ir;
   unsigned char open[64], used[64], kind[64];
   int message_started, message_stopped, metadata, busy, finished, poisoned;
   kb_bedrock_result_t fatal;
};

void kb_bedrock_response_init(aimee_response_t *r)
{
   if (r)
      memset(r, 0, sizeof(*r));
}

static int json_boundary(const cJSON *j, unsigned depth, size_t *nodes)
{
   if (!j || depth > KB_JSON_DEPTH_MAX || ++*nodes > KB_JSON_NODE_MAX)
      return -1;
   if ((cJSON_IsString(j) && !kb_bedrock_ascii_safe(j->valuestring, 1024U * 1024U + 1U, 1)) ||
       (j->string && !kb_bedrock_ascii_safe(j->string, 1024U * 1024U + 1U, 1)))
      return -1;
   if (cJSON_IsObject(j))
   {
      if (!kb_bedrock_json_children_fit(j, KB_JSON_NODE_MAX - *nodes))
         return -1;
      int unique = kb_bedrock_json_unique_keys(j);
      if (unique != 0)
         return unique;
   }
   for (const cJSON *c = j->child; c; c = c->next)
   {
      int boundary = json_boundary(c, depth + 1, nodes);
      if (boundary != 0)
         return boundary;
   }
   return 0;
}

static int nonnegative_long(const cJSON *o, const char *key)
{
   cJSON *v = cJSON_GetObjectItemCaseSensitive((cJSON *)o, key);
   return cJSON_IsNumber(v) && isfinite(v->valuedouble) && v->valuedouble >= 0 &&
          v->valuedouble <= 9007199254740991.0 && v->valuedouble <= LONG_MAX &&
          floor(v->valuedouble) == v->valuedouble;
}

static int optional_nonnegative_long(const cJSON *o, const char *key)
{
   return !cJSON_GetObjectItemCaseSensitive((cJSON *)o, key) || nonnegative_long(o, key);
}

static int nonempty_string(const cJSON *v)
{
   return cJSON_IsString(v) && v->valuestring && v->valuestring[0] != '\0';
}

static int converse_response_strict(cJSON *j)
{
   cJSON *output = cJSON_GetObjectItemCaseSensitive(j, "output");
   cJSON *message = output ? cJSON_GetObjectItemCaseSensitive(output, "message") : NULL;
   cJSON *role = message ? cJSON_GetObjectItemCaseSensitive(message, "role") : NULL;
   cJSON *content = message ? cJSON_GetObjectItemCaseSensitive(message, "content") : NULL;
   cJSON *stop = cJSON_GetObjectItemCaseSensitive(j, "stopReason");
   cJSON *usage = cJSON_GetObjectItemCaseSensitive(j, "usage");
   if (!cJSON_IsObject(output) || !cJSON_IsObject(message) || !cJSON_IsString(role) ||
       strcmp(role->valuestring, "assistant") != 0 || !cJSON_IsArray(content) ||
       cJSON_GetArraySize(content) == 0 || !nonempty_string(stop) || !cJSON_IsObject(usage) ||
       !nonnegative_long(usage, "inputTokens") || !nonnegative_long(usage, "outputTokens") ||
       !optional_nonnegative_long(usage, "cacheReadInputTokens") ||
       !optional_nonnegative_long(usage, "cacheWriteInputTokens"))
      return 0;
   cJSON *el = NULL;
   cJSON_ArrayForEach(el, content)
   {
      if (!cJSON_IsObject(el))
         return 0;
      int variants = !!cJSON_GetObjectItemCaseSensitive(el, "text") +
                     !!cJSON_GetObjectItemCaseSensitive(el, "toolUse") +
                     !!cJSON_GetObjectItemCaseSensitive(el, "reasoningContent");
      if (variants != 1 || cJSON_GetArraySize(el) != 1)
         return 0;
      cJSON *text = cJSON_GetObjectItemCaseSensitive(el, "text");
      cJSON *tool = cJSON_GetObjectItemCaseSensitive(el, "toolUse");
      cJSON *reasoning = cJSON_GetObjectItemCaseSensitive(el, "reasoningContent");
      if (text && !nonempty_string(text))
         return 0;
      if (tool)
      {
         cJSON *id = cJSON_GetObjectItemCaseSensitive(tool, "toolUseId");
         cJSON *name = cJSON_GetObjectItemCaseSensitive(tool, "name");
         cJSON *input = cJSON_GetObjectItemCaseSensitive(tool, "input");
         if (!cJSON_IsObject(tool) || !nonempty_string(id) || !nonempty_string(name) ||
             !cJSON_IsObject(input) || cJSON_GetArraySize(tool) != 3)
            return 0;
      }
      if (reasoning)
      {
         cJSON *rt = cJSON_GetObjectItemCaseSensitive(reasoning, "reasoningText");
         cJSON *text_value = rt ? cJSON_GetObjectItemCaseSensitive(rt, "text") : NULL;
         cJSON *sig = rt ? cJSON_GetObjectItemCaseSensitive(rt, "signature") : NULL;
         if (!cJSON_IsObject(reasoning) || !cJSON_IsObject(rt) || !nonempty_string(text_value) ||
             (sig && !cJSON_IsString(sig)) || cJSON_GetArraySize(reasoning) != 1 ||
             cJSON_GetArraySize(rt) != (sig ? 2 : 1))
            return 0;
      }
   }
   return 1;
}

typedef struct
{
   const unsigned char *p, *end;
   size_t nodes;
} json_syntax_t;

static void json_syntax_ws(json_syntax_t *s)
{
   while (s->p < s->end && (*s->p == ' ' || *s->p == '\t' || *s->p == '\r' || *s->p == '\n'))
      s->p++;
}

static int json_syntax_utf8(json_syntax_t *s, unsigned char lead)
{
   size_t need;
   unsigned char second_min = 0x80, second_max = 0xbf;
   if (lead >= 0xc2 && lead <= 0xdf)
      need = 1;
   else if (lead >= 0xe0 && lead <= 0xef)
   {
      need = 2;
      if (lead == 0xe0)
         second_min = 0xa0;
      else if (lead == 0xed)
         second_max = 0x9f; /* exclude UTF-8 encoded surrogate code points */
   }
   else if (lead >= 0xf0 && lead <= 0xf4)
   {
      need = 3;
      if (lead == 0xf0)
         second_min = 0x90;
      else if (lead == 0xf4)
         second_max = 0x8f; /* cap at U+10FFFF */
   }
   else
      return 0;
   if ((size_t)(s->end - s->p) < need || s->p[0] < second_min || s->p[0] > second_max)
      return 0;
   for (size_t i = 1; i < need; i++)
      if (s->p[i] < 0x80 || s->p[i] > 0xbf)
         return 0;
   s->p += need;
   return 1;
}

static int json_syntax_string(json_syntax_t *s)
{
   if (s->p == s->end || *s->p++ != '"')
      return 0;
   while (s->p < s->end)
   {
      unsigned char c = *s->p++;
      if (c == '"')
         return 1;
      if (c < 0x20)
         return 0;
      if (c >= 0x80)
      {
         if (!json_syntax_utf8(s, c))
            return 0;
         continue;
      }
      if (c != '\\')
         continue;
      if (s->p == s->end)
         return 0;
      c = *s->p++;
      if (strchr("\"\\/bfnrt", c))
         continue;
      if (c != 'u' || (size_t)(s->end - s->p) < 4)
         return 0;
      unsigned codepoint = 0;
      for (int i = 0; i < 4; i++)
      {
         c = *s->p++;
         if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return 0;
         codepoint = (codepoint << 4) |
                     (unsigned)(c <= '9' ? c - '0' : (c <= 'F' ? c - 'A' + 10 : c - 'a' + 10));
      }
      if (codepoint >= 0xdc00 && codepoint <= 0xdfff)
         return 0;
      if (codepoint >= 0xd800 && codepoint <= 0xdbff)
      {
         if ((size_t)(s->end - s->p) < 6 || s->p[0] != '\\' || s->p[1] != 'u')
            return 0;
         s->p += 2;
         unsigned low = 0;
         for (int i = 0; i < 4; i++)
         {
            c = *s->p++;
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
               return 0;
            low = (low << 4) |
                  (unsigned)(c <= '9' ? c - '0' : (c <= 'F' ? c - 'A' + 10 : c - 'a' + 10));
         }
         if (low < 0xdc00 || low > 0xdfff)
            return 0;
      }
   }
   return 0;
}

static int json_syntax_value(json_syntax_t *s, unsigned depth);

static int json_syntax_number(json_syntax_t *s)
{
   const unsigned char *p = s->p;
   if (p < s->end && *p == '-')
      p++;
   if (p == s->end)
      return 0;
   if (*p == '0')
      p++;
   else
   {
      if (*p < '1' || *p > '9')
         return 0;
      while (p < s->end && *p >= '0' && *p <= '9')
         p++;
   }
   if (p < s->end && *p == '.')
   {
      p++;
      if (p == s->end || *p < '0' || *p > '9')
         return 0;
      while (p < s->end && *p >= '0' && *p <= '9')
         p++;
   }
   if (p < s->end && (*p == 'e' || *p == 'E'))
   {
      p++;
      if (p < s->end && (*p == '+' || *p == '-'))
         p++;
      if (p == s->end || *p < '0' || *p > '9')
         return 0;
      while (p < s->end && *p >= '0' && *p <= '9')
         p++;
   }
   s->p = p;
   return 1;
}

static int json_syntax_value(json_syntax_t *s, unsigned depth)
{
   if (depth > KB_JSON_DEPTH_MAX)
      return 0;
   json_syntax_ws(s);
   if (s->p == s->end || ++s->nodes > KB_JSON_NODE_MAX)
      return 0;
   if (*s->p == '"')
      return json_syntax_string(s);
   if (*s->p == '-' || (*s->p >= '0' && *s->p <= '9'))
      return json_syntax_number(s);
   static const char *const literal[] = {"true", "false", "null"};
   for (size_t i = 0; i < sizeof(literal) / sizeof(literal[0]); i++)
   {
      size_t n = strlen(literal[i]);
      if ((size_t)(s->end - s->p) >= n && memcmp(s->p, literal[i], n) == 0)
      {
         s->p += n;
         return 1;
      }
   }
   unsigned char close;
   if (*s->p == '{')
      close = '}';
   else if (*s->p == '[')
      close = ']';
   else
      return 0;
   int object = close == '}';
   s->p++;
   json_syntax_ws(s);
   if (s->p < s->end && *s->p == close)
   {
      s->p++;
      return 1;
   }
   for (;;)
   {
      if (object)
      {
         if (!json_syntax_string(s))
            return 0;
         json_syntax_ws(s);
         if (s->p == s->end || *s->p++ != ':')
            return 0;
      }
      if (!json_syntax_value(s, depth + 1))
         return 0;
      json_syntax_ws(s);
      if (s->p == s->end)
         return 0;
      if (*s->p == close)
      {
         s->p++;
         return 1;
      }
      if (*s->p++ != ',')
         return 0;
      json_syntax_ws(s);
   }
}

static int json_syntax_exact(const unsigned char *body, size_t len)
{
   json_syntax_t syntax = {.p = body, .end = body + len};
   if (!json_syntax_value(&syntax, 1))
      return 0;
   json_syntax_ws(&syntax);
   return syntax.p == syntax.end;
}

static cJSON *parse_json_exact(const unsigned char *body, size_t len, size_t cap, int *oom)
{
   if (oom)
      *oom = 0;
   int nul_escape = 0;
   for (size_t i = 0; body && i + 6 <= len; i++)
      if (memcmp(body + i, "\\u0000", 6) == 0)
      {
         size_t preceding = 0;
         for (size_t j = i; j > 0 && body[j - 1] == '\\'; j--)
            preceding++;
         if ((preceding & 1U) == 0)
            nul_escape = 1;
      }
   if (!body || !len || len > cap || memchr(body, 0, len) || nul_escape ||
       !json_syntax_exact(body, len))
      return NULL;
   char *copy = malloc(len + 1);
   if (!copy)
   {
      if (oom)
         *oom = 1;
      return NULL;
   }
   memcpy(copy, body, len);
   copy[len] = 0;
   const char *end = NULL;
   cJSON *j = cJSON_ParseWithLengthOpts(copy, len + 1, &end, 0);
   if (!j && oom)
      *oom = 1; /* Syntax was already proven; parser failure is allocation/internal. */
   if (j)
   {
      while (end < copy + len && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n'))
         end++;
      size_t nodes = 0;
      int boundary = end == copy + len ? json_boundary(j, 1, &nodes) : -1;
      if (boundary != 0)
      {
         cJSON_Delete(j);
         j = NULL;
         if (boundary == -2 && oom)
            *oom = 1;
      }
   }
   OPENSSL_cleanse(copy, len + 1);
   free(copy);
   return j;
}

kb_bedrock_result_t kb_bedrock_nonstream_parse(const unsigned char *body, size_t len,
                                               aimee_response_t *out)
{
   if (!out)
      return KB_BEDROCK_INVALID_ARGUMENT;
   int oom = 0;
   cJSON *j = parse_json_exact(body, len, KB_BEDROCK_BODY_MAX, &oom);
   if (!j || !converse_response_strict(j))
   {
      cJSON_Delete(j);
      aimee_response_free(out);
      memset(out, 0, sizeof(*out));
      return oom ? KB_BEDROCK_INTERNAL_ERROR
                 : (len > KB_BEDROCK_BODY_MAX ? KB_BEDROCK_TOO_LARGE
                                              : KB_BEDROCK_MALFORMED_RESPONSE);
   }
   aimee_response_t tmp;
   memset(&tmp, 0, sizeof(tmp));
   char err[64];
   if (bedrock_converse_parse(j, &tmp, err, sizeof(err)) != 0 || !tmp.role || !tmp.raw ||
       !tmp.raw_stop_reason)
   {
      cJSON_Delete(j);
      aimee_response_free(&tmp);
      aimee_response_free(out);
      memset(out, 0, sizeof(*out));
      return KB_BEDROCK_INTERNAL_ERROR;
   }
   cJSON_Delete(j);
   aimee_response_free(out);
   *out = tmp;
   return KB_BEDROCK_OK;
}

static int view_eq(aws_es_view_t v, const char *s)
{
   return v.len == strlen(s) && memcmp(v.ptr, s, v.len) == 0;
}

static int header_count(const aws_es_message_t *m, const char *name)
{
   int n = 0;
   for (size_t i = 0; i < m->n_headers; i++)
      if (view_eq(m->headers[i].name, name))
         n++;
   return n;
}

static int view_copy(aws_es_view_t v, char *out, size_t cap)
{
   if (!v.ptr || !v.len || v.len >= cap)
      return -1;
   for (size_t i = 0; i < v.len; i++)
      if (v.ptr[i] < 0x20 || v.ptr[i] == 0x7f)
         return -1;
   memcpy(out, v.ptr, v.len);
   out[v.len] = 0;
   return 0;
}

static int known_exception(const char *type)
{
   return strcmp(type, "internalServerException") == 0 ||
          strcmp(type, "modelStreamErrorException") == 0 ||
          strcmp(type, "validationException") == 0 || strcmp(type, "throttlingException") == 0 ||
          strcmp(type, "serviceUnavailableException") == 0;
}

static kb_bedrock_result_t stream_poison(kb_bedrock_stream_t *s, kb_bedrock_result_t r)
{
   s->poisoned = 1;
   s->fatal = r;
   return r;
}

static kb_bedrock_result_t emit_delta(kb_bedrock_stream_t *s, const aimee_delta_t *d)
{
   if (s->callback && s->callback(d, s->context) != 0)
      return KB_BEDROCK_CALLBACK_ABORT;
   return KB_BEDROCK_OK;
}

static int strict_index(cJSON *payload, int *idx)
{
   cJSON *v = payload ? cJSON_GetObjectItemCaseSensitive(payload, "contentBlockIndex") : NULL;
   if (!cJSON_IsNumber(v) || !isfinite(v->valuedouble) || floor(v->valuedouble) != v->valuedouble ||
       v->valuedouble < 0 || v->valuedouble >= 64)
      return -1;
   *idx = (int)v->valuedouble;
   return 0;
}

static kb_bedrock_result_t process_event(kb_bedrock_stream_t *s, const char *event, cJSON *j)
{
   int idx = -1;
   /* Metadata is terminal, and after messageStop only metadata may follow.  Keep
    * this guard ahead of the individual known-event branches so content events
    * cannot accidentally reopen a stopped turn. */
   if (s->metadata || (s->message_stopped && strcmp(event, "metadata") != 0))
      return KB_BEDROCK_MALFORMED_STREAM;
   int known = strcmp(event, "messageStart") == 0 || strcmp(event, "contentBlockStart") == 0 ||
               strcmp(event, "contentBlockDelta") == 0 || strcmp(event, "contentBlockStop") == 0 ||
               strcmp(event, "messageStop") == 0 || strcmp(event, "metadata") == 0;
   /* Converse may add event types.  Valid JSON for an unknown, non-terminal
    * event is deliberately ignored instead of imposing today's lifecycle on it. */
   if (!known)
      return KB_BEDROCK_OK;
   if (strcmp(event, "messageStart") == 0)
   {
      if (s->message_started || s->message_stopped)
         return KB_BEDROCK_MALFORMED_STREAM;
      s->message_started = 1;
   }
   else if (!s->message_started)
      return KB_BEDROCK_MALFORMED_STREAM;
   if (strcmp(event, "contentBlockStart") == 0)
   {
      cJSON *start = cJSON_GetObjectItemCaseSensitive(j, "start");
      cJSON *tu = start ? cJSON_GetObjectItemCaseSensitive(start, "toolUse") : NULL;
      cJSON *id = tu ? cJSON_GetObjectItemCaseSensitive(tu, "toolUseId") : NULL;
      cJSON *name = tu ? cJSON_GetObjectItemCaseSensitive(tu, "name") : NULL;
      if (strict_index(j, &idx) || s->used[idx] || !cJSON_IsObject(start) ||
          cJSON_GetArraySize(start) != 1 || !cJSON_IsObject(tu) || cJSON_GetArraySize(tu) != 2 ||
          !nonempty_string(id) || !nonempty_string(name))
         return KB_BEDROCK_MALFORMED_STREAM;
      s->used[idx] = s->open[idx] = 1;
      s->kind[idx] = AIMEE_BLK_TOOL_USE;
   }
   else if (strcmp(event, "contentBlockDelta") == 0)
   {
      cJSON *delta = cJSON_GetObjectItemCaseSensitive(j, "delta");
      if (strict_index(j, &idx) || !cJSON_IsObject(delta))
         return KB_BEDROCK_MALFORMED_STREAM;
      cJSON *text_value = cJSON_GetObjectItemCaseSensitive(delta, "text");
      int text = nonempty_string(text_value);
      cJSON *tool_delta = cJSON_GetObjectItemCaseSensitive(delta, "toolUse");
      cJSON *reason_delta = cJSON_GetObjectItemCaseSensitive(delta, "reasoningContent");
      int tool = cJSON_IsObject(tool_delta);
      int reason = cJSON_IsObject(reason_delta);
      if (text + tool + reason != 1 || cJSON_GetArraySize(delta) != 1)
         return KB_BEDROCK_MALFORMED_STREAM;
      if ((tool && (cJSON_GetArraySize(tool_delta) != 1 ||
                    !cJSON_IsString(cJSON_GetObjectItemCaseSensitive(tool_delta, "input")))) ||
          (reason && (cJSON_GetArraySize(reason_delta) != 1 ||
                      !nonempty_string(cJSON_GetObjectItemCaseSensitive(reason_delta, "text")))))
         return KB_BEDROCK_MALFORMED_STREAM;
      int kind = text ? AIMEE_BLK_TEXT : (tool ? AIMEE_BLK_TOOL_USE : AIMEE_BLK_THINKING);
      if (!s->open[idx])
      {
         if (tool || s->used[idx])
            return KB_BEDROCK_MALFORMED_STREAM;
         s->used[idx] = s->open[idx] = 1;
         s->kind[idx] = (unsigned char)kind;
      }
      else if (s->kind[idx] != kind)
         return KB_BEDROCK_MALFORMED_STREAM;
   }
   else if (strcmp(event, "contentBlockStop") == 0)
   {
      if (strict_index(j, &idx) || !s->open[idx])
         return KB_BEDROCK_MALFORMED_STREAM;
      s->open[idx] = 0;
   }
   else if (strcmp(event, "messageStop") == 0)
   {
      if (s->message_stopped)
         return KB_BEDROCK_MALFORMED_STREAM;
      int have_block = 0;
      for (int i = 0; i < 64; i++)
      {
         if (s->open[i])
            return KB_BEDROCK_MALFORMED_STREAM;
         have_block |= s->used[i];
      }
      if (!have_block || !nonempty_string(cJSON_GetObjectItemCaseSensitive(j, "stopReason")))
         return KB_BEDROCK_MALFORMED_STREAM;
      s->message_stopped = 1;
   }
   else if (strcmp(event, "metadata") == 0)
   {
      if (!s->message_stopped || s->metadata)
         return KB_BEDROCK_MALFORMED_STREAM;
      cJSON *usage = cJSON_GetObjectItemCaseSensitive(j, "usage");
      if (!cJSON_IsObject(usage) || !nonnegative_long(usage, "inputTokens") ||
          !nonnegative_long(usage, "outputTokens") ||
          !optional_nonnegative_long(usage, "cacheReadInputTokens") ||
          !optional_nonnegative_long(usage, "cacheWriteInputTokens"))
         return KB_BEDROCK_MALFORMED_STREAM;
      s->metadata = 1;
   }
   aimee_delta_t d[2];
   int n = bedrock_converse_stream_to_deltas(event, j, &s->ir, d, 2);
   if (n < 0)
      return KB_BEDROCK_MALFORMED_STREAM;
   for (int i = 0; i < n; i++)
   {
      kb_bedrock_result_t r = emit_delta(s, &d[i]);
      if (r != KB_BEDROCK_OK)
         return r;
   }
   return KB_BEDROCK_OK;
}

static kb_bedrock_result_t process_frame(kb_bedrock_stream_t *s, const aws_es_message_t *m)
{
   if (m->headers_truncated || header_count(m, ":message-type") != 1 || !m->message_type ||
       m->message_type->value_type != AWS_ES_HDR_STRING)
      return KB_BEDROCK_MALFORMED_STREAM;
   /* Metadata is terminal for every frame class.  After messageStop, only the
    * metadata event may follow; errors and exceptions cannot reopen the turn. */
   if (s->metadata || (s->message_stopped && m->msg_type != AWS_ES_MSG_EVENT))
      return KB_BEDROCK_MALFORMED_STREAM;
   if (m->msg_type == AWS_ES_MSG_ERROR)
   {
      if (header_count(m, ":error-code") != 1 || header_count(m, ":error-message") != 1 ||
          header_count(m, ":event-type") || header_count(m, ":exception-type") ||
          header_count(m, ":content-type") || m->payload.len || m->content_type || m->event_type ||
          m->exception_type || !view_eq(m->message_type->value, "error"))
         return KB_BEDROCK_MALFORMED_STREAM;
      char code[128], message[128];
      if (!m->error_code || m->error_code->value_type != AWS_ES_HDR_STRING ||
          view_copy(m->error_code->value, code, sizeof(code)) || !m->error_message ||
          m->error_message->value_type != AWS_ES_HDR_STRING ||
          view_copy(m->error_message->value, message, sizeof(message)))
         return KB_BEDROCK_MALFORMED_STREAM;
      aimee_delta_t d = {.type = AIMEE_DELTA_ERROR, .error_message = message};
      kb_bedrock_result_t r = emit_delta(s, &d);
      return r == KB_BEDROCK_OK ? KB_BEDROCK_PROVIDER_ERROR : r;
   }
   if ((m->msg_type != AWS_ES_MSG_EVENT && m->msg_type != AWS_ES_MSG_EXCEPTION) ||
       header_count(m, ":content-type") != 1 || !m->content_type ||
       m->content_type->value_type != AWS_ES_HDR_STRING ||
       !view_eq(m->content_type->value, "application/json") ||
       m->payload.len > KB_BEDROCK_EVENT_JSON_MAX)
      return KB_BEDROCK_MALFORMED_STREAM;
   if (m->msg_type == AWS_ES_MSG_EVENT)
   {
      if (!view_eq(m->message_type->value, "event") || header_count(m, ":exception-type") ||
          header_count(m, ":error-code") || header_count(m, ":error-message"))
         return KB_BEDROCK_MALFORMED_STREAM;
   }
   else if (!view_eq(m->message_type->value, "exception") || header_count(m, ":event-type") ||
            header_count(m, ":error-code") || header_count(m, ":error-message"))
      return KB_BEDROCK_MALFORMED_STREAM;
   const aws_es_header_t *type =
       m->msg_type == AWS_ES_MSG_EVENT ? m->event_type : m->exception_type;
   const char *header_name = m->msg_type == AWS_ES_MSG_EVENT ? ":event-type" : ":exception-type";
   if (!type || type->value_type != AWS_ES_HDR_STRING || header_count(m, header_name) != 1)
      return KB_BEDROCK_MALFORMED_STREAM;
   char event[128];
   if (view_copy(type->value, event, sizeof(event)))
      return KB_BEDROCK_MALFORMED_STREAM;
   if (m->msg_type == AWS_ES_MSG_EXCEPTION && !known_exception(event))
      return KB_BEDROCK_MALFORMED_STREAM;
   int oom = 0;
   cJSON *j = parse_json_exact(m->payload.ptr, m->payload.len, KB_BEDROCK_EVENT_JSON_MAX, &oom);
   if (!j || !cJSON_IsObject(j))
   {
      cJSON_Delete(j);
      return oom ? KB_BEDROCK_INTERNAL_ERROR : KB_BEDROCK_MALFORMED_STREAM;
   }
   kb_bedrock_result_t r;
   if (m->msg_type == AWS_ES_MSG_EXCEPTION)
   {
      const char *message = NULL;
      cJSON *mv = cJSON_GetObjectItemCaseSensitive(j, "message");
      if (!cJSON_IsString(mv))
         r = KB_BEDROCK_MALFORMED_STREAM;
      else
      {
         message = mv->valuestring;
         aimee_delta_t d = {.type = AIMEE_DELTA_ERROR, .error_message = message};
         r = emit_delta(s, &d);
         if (r == KB_BEDROCK_OK)
            r = KB_BEDROCK_PROVIDER_ERROR;
      }
   }
   else
      r = process_event(s, event, j);
   cJSON_Delete(j);
   return r;
}

kb_bedrock_result_t kb_bedrock_stream_init(kb_bedrock_stream_t **out,
                                           kb_bedrock_stream_callback_t cb, void *ctx)
{
   if (!out || *out)
      return KB_BEDROCK_INVALID_ARGUMENT;
   kb_bedrock_stream_t *s = calloc(1, sizeof(*s));
   if (!s)
      return KB_BEDROCK_INTERNAL_ERROR;
   s->buffer = malloc(AWS_ES_MAX_MESSAGE);
   if (!s->buffer)
   {
      free(s);
      return KB_BEDROCK_INTERNAL_ERROR;
   }
   s->capacity = AWS_ES_MAX_MESSAGE;
   s->callback = cb;
   s->context = ctx;
   converse_stream_state_init(&s->ir);
   *out = s;
   return KB_BEDROCK_OK;
}

kb_bedrock_result_t kb_bedrock_stream_feed(kb_bedrock_stream_t *s, const unsigned char *bytes,
                                           size_t length)
{
   if (!s || (!bytes && length))
      return KB_BEDROCK_INVALID_ARGUMENT;
   if (s->busy)
      return KB_BEDROCK_BUSY;
   if (s->poisoned)
      return KB_BEDROCK_POISONED;
   if (s->finished)
      return KB_BEDROCK_INVALID_ARGUMENT;
   s->busy = 1;
   while (length || s->offset < s->length)
   {
      if (s->offset == s->length)
         s->offset = s->length = 0;
      if (length && s->length < s->capacity)
      {
         size_t take = s->capacity - s->length;
         if (take > length)
            take = length;
         memcpy(s->buffer + s->length, bytes, take);
         s->length += take;
         bytes += take;
         length -= take;
      }
      aws_es_message_t m;
      size_t consumed = 0;
      aws_es_status_t es =
          aws_es_decode(s->buffer + s->offset, s->length - s->offset, &m, &consumed);
      if (es == AWS_ES_OK)
      {
         kb_bedrock_result_t r = process_frame(s, &m);
         s->offset += consumed;
         if (r != KB_BEDROCK_OK)
         {
            s->busy = 0;
            return stream_poison(s, r);
         }
         continue;
      }
      if (es == AWS_ES_ERROR || s->length - s->offset == s->capacity)
      {
         s->busy = 0;
         return stream_poison(s, KB_BEDROCK_MALFORMED_STREAM);
      }
      if (s->offset && length)
      {
         memmove(s->buffer, s->buffer + s->offset, s->length - s->offset);
         s->length -= s->offset;
         s->offset = 0;
         continue;
      }
      break;
   }
   s->busy = 0;
   return KB_BEDROCK_OK;
}

kb_bedrock_result_t kb_bedrock_stream_finish(kb_bedrock_stream_t *s)
{
   if (!s)
      return KB_BEDROCK_INVALID_ARGUMENT;
   if (s->busy)
      return KB_BEDROCK_BUSY;
   if (s->poisoned)
      return KB_BEDROCK_POISONED;
   if (s->finished)
      return KB_BEDROCK_INVALID_ARGUMENT;
   if (s->offset != s->length || !s->message_started || !s->message_stopped || !s->metadata)
      return stream_poison(s, KB_BEDROCK_INCOMPLETE_STREAM);
   OPENSSL_cleanse(s->buffer, s->capacity);
   s->length = s->offset = 0;
   s->finished = 1;
   return KB_BEDROCK_OK;
}

kb_bedrock_result_t kb_bedrock_stream_clear(kb_bedrock_stream_t **sp)
{
   if (!sp || !*sp)
      return KB_BEDROCK_INVALID_ARGUMENT;
   kb_bedrock_stream_t *s = *sp;
   if (s->busy)
      return KB_BEDROCK_BUSY;
   OPENSSL_cleanse(s->buffer, s->capacity);
   free(s->buffer);
   OPENSSL_cleanse(s, sizeof(*s));
   free(s);
   *sp = NULL;
   return KB_BEDROCK_OK;
}
