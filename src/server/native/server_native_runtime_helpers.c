#include "../server_native_runtime_helpers.h"
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int server_native_budget_check(int configured_budget_tokens, int slot0_persona_tokens,
                               int slot1_tools_tokens, int slot2_memory_tokens,
                               int extra_native_tokens, int *remaining_out)
{
   if (remaining_out)
      *remaining_out = 0;
   if (slot0_persona_tokens < 0 || slot1_tools_tokens < 0 || slot2_memory_tokens < 0 ||
       extra_native_tokens < 0)
      return 0;
   long long limit = configured_budget_tokens > 0 ? (long long)configured_budget_tokens
                                                  : (long long)AIMEE_NATIVE_DEFAULT_BUDGET_TOKENS;
   long long total = (long long)slot0_persona_tokens + (long long)slot1_tools_tokens +
                     (long long)slot2_memory_tokens + (long long)extra_native_tokens;
   if (total > limit)
      return 0;
   if (remaining_out)
      *remaining_out = (int)(limit - total);
   return 1;
}

static int is_noisy_key(const char *k)
{
   if (!k || !k[0])
      return 1;
   static const char *const NOISY[] = {
       "request_id", "trace_id",   "provenance", "audit_id",   "created_at",
       "updated_at", "embedding",  "vector",     "raw_bytes",  "latency_ms",
       "elapsed_ms", "debug_info", "wire_hash",  "receipt_id", NULL,
   };
   for (int i = 0; NOISY[i]; i++)
   {
      if (strcmp(k, NOISY[i]) == 0)
         return 1;
   }
   return 0;
}

static cJSON *prune_value(const cJSON *v)
{
   if (!v || cJSON_IsNull(v))
      return NULL;
   if (cJSON_IsString(v))
   {
      if (!v->valuestring || !v->valuestring[0])
         return NULL;
      return cJSON_CreateString(v->valuestring);
   }
   if (cJSON_IsBool(v))
      return cJSON_CreateBool(cJSON_IsTrue(v));
   if (cJSON_IsNumber(v))
      return cJSON_CreateNumber(v->valuedouble);
   if (cJSON_IsArray(v))
   {
      cJSON *arr = cJSON_CreateArray();
      if (!arr)
         return NULL;
      const cJSON *el = NULL;
      cJSON_ArrayForEach(el, v)
      {
         cJSON *p = prune_value(el);
         if (p)
            cJSON_AddItemToArray(arr, p);
      }
      if (cJSON_GetArraySize(arr) == 0)
      {
         cJSON_Delete(arr);
         return NULL;
      }
      return arr;
   }
   if (cJSON_IsObject(v))
   {
      cJSON *obj = cJSON_CreateObject();
      if (!obj)
         return NULL;
      const cJSON *child = NULL;
      cJSON_ArrayForEach(child, v)
      {
         if (!child->string || is_noisy_key(child->string))
            continue;
         cJSON *p = prune_value(child);
         if (p)
            cJSON_AddItemToObject(obj, child->string, p);
      }
      if (obj->child == NULL)
      {
         cJSON_Delete(obj);
         return NULL;
      }
      return obj;
   }
   return NULL;
}

static size_t trim_utf8(const char *s, size_t max_bytes)
{
   size_t end = max_bytes;
   while (end > 0 && ((unsigned char)s[end] & 0xC0u) == 0x80u)
      end--;
   return end;
}

cJSON *server_native_shape_tool_output(const cJSON *raw_result, int max_tokens, int *truncated_out)
{
   if (truncated_out)
      *truncated_out = 0;
   if (max_tokens <= 0)
      max_tokens = AIMEE_NATIVE_RESULT_DEFAULT_MAX_TOKENS;

   cJSON *pruned = prune_value(raw_result);
   if (!pruned)
      pruned = cJSON_CreateObject();
   if (!pruned)
      return NULL;

   char *wire = cJSON_PrintUnformatted(pruned);
   if (!wire)
      return pruned;

   size_t max_bytes = (size_t)max_tokens * 4u;
   size_t len = strlen(wire);
   if (len <= max_bytes)
   {
      free(wire);
      return pruned;
   }

   /* Exceeded max_tokens: if top-level array, drop tail items until it fits;
    * otherwise wrap a UTF-8-safe truncated excerpt. */
   if (cJSON_IsArray(pruned))
   {
      while (cJSON_GetArraySize(pruned) > 1)
      {
         cJSON_DeleteItemFromArray(pruned, cJSON_GetArraySize(pruned) - 1);
         free(wire);
         wire = cJSON_PrintUnformatted(pruned);
         if (!wire || strlen(wire) <= max_bytes)
         {
            free(wire);
            if (truncated_out)
               *truncated_out = 1;
            return pruned;
         }
      }
   }

   size_t keep = max_bytes > 48u ? max_bytes - 48u : max_bytes;
   if (keep > len)
      keep = len;
   keep = trim_utf8(wire, keep);
   char *excerpt = malloc(keep + 1);
   if (!excerpt)
   {
      free(wire);
      return pruned;
   }
   memcpy(excerpt, wire, keep);
   excerpt[keep] = '\0';
   free(wire);
   cJSON_Delete(pruned);

   cJSON *wrapped = cJSON_CreateObject();
   if (!wrapped)
   {
      free(excerpt);
      return NULL;
   }
   cJSON_AddBoolToObject(wrapped, "truncated", 1);
   cJSON_AddStringToObject(wrapped, "excerpt", excerpt);
   free(excerpt);
   if (truncated_out)
      *truncated_out = 1;
   return wrapped;
}

static int edit_distance_small(const char *a, const char *b)
{
   size_t la = strlen(a);
   size_t lb = strlen(b);
   if (la > 32 || lb > 32)
      return 99;
   int prev[33], cur[33];
   for (size_t j = 0; j <= lb; j++)
      prev[j] = (int)j;
   for (size_t i = 1; i <= la; i++)
   {
      cur[0] = (int)i;
      for (size_t j = 1; j <= lb; j++)
      {
         int cost = (tolower((unsigned char)a[i - 1]) == tolower((unsigned char)b[j - 1])) ? 0 : 1;
         int del = prev[j] + 1;
         int ins = cur[j - 1] + 1;
         int sub = prev[j - 1] + cost;
         int best = del < ins ? del : ins;
         cur[j] = sub < best ? sub : best;
      }
      memcpy(prev, cur, (lb + 1) * sizeof(int));
   }
   return prev[lb];
}

cJSON *server_native_format_cli_error(const char *group, const char *verb, const char *err_msg,
                                      const cJSON *tools_commands)
{
   cJSON *out = cJSON_CreateObject();
   if (!out)
      return NULL;
   cJSON_AddStringToObject(out, "error", (err_msg && err_msg[0]) ? err_msg : "command failed");

   if (!cJSON_IsArray(tools_commands) || !group || !group[0])
      return out;

   const char *v = verb ? verb : "";
   const cJSON *exact = NULL;
   const cJSON *best_match = NULL;
   int best_dist = 3; /* suggest only when edit distance <= 2 */

   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, tools_commands)
   {
      const cJSON *eg = cJSON_GetObjectItemCaseSensitive(item, "group");
      const cJSON *ev = cJSON_GetObjectItemCaseSensitive(item, "verb");
      if (!cJSON_IsString(eg) || !eg->valuestring)
         continue;
      const char *ev_s = (cJSON_IsString(ev) && ev->valuestring) ? ev->valuestring : "";

      if (strcmp(eg->valuestring, group) == 0 && strcmp(ev_s, v) == 0)
      {
         exact = item;
         break;
      }
      if (strcmp(eg->valuestring, group) == 0 && v[0] && ev_s[0])
      {
         int d = edit_distance_small(v, ev_s);
         if (d < best_dist)
         {
            best_dist = d;
            best_match = item;
         }
      }
      else if (!v[0])
      {
         int d = edit_distance_small(group, eg->valuestring);
         if (d < best_dist)
         {
            best_dist = d;
            best_match = item;
         }
      }
   }

   const cJSON *hint = exact ? exact : best_match;
   if (hint)
   {
      const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(hint, "cmd");
      const cJSON *usage = cJSON_GetObjectItemCaseSensitive(hint, "usage");
      if (exact && cJSON_IsString(cmd))
      {
         char line[256];
         if (cJSON_IsString(usage) && usage->valuestring[0])
            snprintf(line, sizeof(line), "%s %s", cmd->valuestring, usage->valuestring);
         else
            snprintf(line, sizeof(line), "%s", cmd->valuestring);
         cJSON_AddStringToObject(out, "usage", line);
      }
      else if (best_match && cJSON_IsString(cmd))
      {
         cJSON_AddStringToObject(out, "did_you_mean", cmd->valuestring);
         if (cJSON_IsString(usage) && usage->valuestring[0])
         {
            char line[256];
            snprintf(line, sizeof(line), "%s %s", cmd->valuestring, usage->valuestring);
            cJSON_AddStringToObject(out, "usage", line);
         }
      }
   }
   return out;
}

static int hint_exists(const cJSON *arr, const char *val)
{
   const cJSON *it = NULL;
   cJSON_ArrayForEach(it, arr)
   {
      const cJSON *v = cJSON_GetObjectItemCaseSensitive(it, "value");
      if (cJSON_IsString(v) && v->valuestring && strcmp(v->valuestring, val) == 0)
         return 1;
   }
   return 0;
}

static void push_hint(cJSON *arr, int max_hints, const char *kind, const char *val)
{
   if (!arr || !val || !val[0] || cJSON_GetArraySize(arr) >= max_hints)
      return;
   if (hint_exists(arr, val))
      return;
   cJSON *obj = cJSON_CreateObject();
   if (!obj)
      return;
   cJSON_AddStringToObject(obj, "kind", kind);
   cJSON_AddStringToObject(obj, "value", val);
   cJSON_AddItemToArray(arr, obj);
}

static int looks_like_path(const char *tok)
{
   size_t len = strlen(tok);
   if (len < 3 || len > 128)
      return 0;
   if (strncmp(tok, "http://", 7) == 0 || strncmp(tok, "https://", 8) == 0 ||
       strncmp(tok, "//", 2) == 0 || strstr(tok, "://") != NULL)
      return 0;
   const char *dot = strrchr(tok, '.');
   const char *slash = strchr(tok, '/');
   if (slash && dot && dot > slash && dot[1] != '\0' && isalpha((unsigned char)dot[1]))
      return 1;
   if (dot && dot > tok && dot[1] != '\0')
   {
      static const char *const EXTS[] = {".c",  ".h",  ".go",   ".py",   ".rs",   ".ts", ".js",
                                         ".md", ".sh", ".json", ".yaml", ".toml", NULL};
      for (int i = 0; EXTS[i]; i++)
      {
         if (strcmp(dot, EXTS[i]) == 0)
            return 1;
      }
   }
   return 0;
}

static int looks_like_symbol(const char *tok)
{
   size_t len = strlen(tok);
   if (len < 4 || len > 96)
      return 0;
   if (!(isalpha((unsigned char)tok[0]) || tok[0] == '_'))
      return 0;
   int has_underscore = 0;
   int upper_count = 0;
   int has_lower = 0;
   for (size_t i = 0; i < len; i++)
   {
      unsigned char c = (unsigned char)tok[i];
      if (!(isalnum(c) || c == '_'))
         return 0;
      if (c == '_')
         has_underscore = 1;
      if (isupper(c))
         upper_count++;
      if (islower(c))
         has_lower = 1;
   }
   /* snake_case or multi-hump CamelCase identifier (excludes plain Capitalized prose words) */
   return (has_underscore && has_lower) || (upper_count >= 2 && has_lower);
}

cJSON *server_native_extract_prefetch_hints(const char *prompt, int max_hints)
{
   cJSON *arr = cJSON_CreateArray();
   if (!arr || !prompt || !prompt[0] || max_hints <= 0)
      return arr;

   /* Pass 1: Backticked spans have highest precision. */
   const char *p = prompt;
   while (*p && cJSON_GetArraySize(arr) < max_hints)
   {
      const char *bt = strchr(p, '`');
      if (!bt)
         break;
      const char *end = strchr(bt + 1, '`');
      if (!end)
         break;
      size_t n = (size_t)(end - (bt + 1));
      if (n > 0 && n < 128)
      {
         char tok[128];
         memcpy(tok, bt + 1, n);
         tok[n] = '\0';
         if (looks_like_path(tok))
            push_hint(arr, max_hints, "path", tok);
         else if (looks_like_symbol(tok))
            push_hint(arr, max_hints, "symbol", tok);
      }
      p = end + 1;
   }

   /* Pass 2: Whitespace/punctuation-delimited paths and code identifiers. */
   p = prompt;
   while (*p && cJSON_GetArraySize(arr) < max_hints)
   {
      while (*p && (isspace((unsigned char)*p) || strchr("()[]{}\"'`.,;!?", *p)))
         p++;
      if (!*p)
         break;
      const char *s = p;
      while (*p && !isspace((unsigned char)*p) && !strchr("()[]{}\"'`,;!?", *p))
         p++;
      size_t n = (size_t)(p - s);
      while (n > 0 && (s[n - 1] == '.' || s[n - 1] == ':'))
         n--;
      if (n > 0 && n < 128)
      {
         char tok[128];
         memcpy(tok, s, n);
         tok[n] = '\0';
         if (looks_like_path(tok))
            push_hint(arr, max_hints, "path", tok);
         else if (looks_like_symbol(tok))
            push_hint(arr, max_hints, "symbol", tok);
      }
   }

   return arr;
}

cJSON *server_native_loop_check(const cJSON *prior_calls, const char *cmd, const char *args_json,
                                int max_hops)
{
   cJSON *out = cJSON_CreateObject();
   if (!out)
      return NULL;
   if (max_hops <= 0)
      max_hops = 3;

   int used = cJSON_IsArray(prior_calls) ? cJSON_GetArraySize(prior_calls) : 0;
   if (used >= max_hops)
   {
      cJSON_AddBoolToObject(out, "allow", 0);
      cJSON_AddStringToObject(out, "reason", "max_hops_reached");
      cJSON_AddStringToObject(out, "redirect",
                              "hop limit reached; synthesize the answer from gathered evidence");
      return out;
   }

   const char *c_str = cmd ? cmd : "";
   const char *a_str = args_json ? args_json : "";
   if (cJSON_IsArray(prior_calls))
   {
      const cJSON *it = NULL;
      cJSON_ArrayForEach(it, prior_calls)
      {
         const cJSON *pc = cJSON_GetObjectItemCaseSensitive(it, "cmd");
         const cJSON *pa = cJSON_GetObjectItemCaseSensitive(it, "args");
         const char *pc_s = (cJSON_IsString(pc) && pc->valuestring) ? pc->valuestring : "";
         const char *pa_s = (cJSON_IsString(pa) && pa->valuestring) ? pa->valuestring : "";
         if (strcmp(pc_s, c_str) == 0 && strcmp(pa_s, a_str) == 0)
         {
            cJSON_AddBoolToObject(out, "allow", 0);
            cJSON_AddStringToObject(out, "reason", "duplicate_call");
            cJSON_AddStringToObject(
                out, "redirect",
                "identical call already ran this turn; broaden query or answer directly");
            return out;
         }
      }
   }

   cJSON_AddBoolToObject(out, "allow", 1);
   return out;
}

int server_native_primitive_preflight(const cJSON *req_body, server_native_primitive_ctx_t *ctx_out,
                                      char *err_buf, size_t err_cap)
{
   memset(ctx_out, 0, sizeof(*ctx_out));
   ctx_out->native_budget_tokens = AIMEE_NATIVE_DEFAULT_BUDGET_TOKENS;
   ctx_out->limit_tokens = 1024;
   int prefetch_enabled = 1;

   const cJSON *jnb = cJSON_GetObjectItemCaseSensitive(req_body, "native_budget_tokens");
   const cJSON *js0 = cJSON_GetObjectItemCaseSensitive(req_body, "slot0_tokens");
   const cJSON *js1 = cJSON_GetObjectItemCaseSensitive(req_body, "slot1_tokens");
   const cJSON *jl = cJSON_GetObjectItemCaseSensitive(req_body, "limit_tokens");
   const cJSON *jpf = cJSON_GetObjectItemCaseSensitive(req_body, "prefetch");
   if (jnb)
   {
      if (!cJSON_IsNumber(jnb) || jnb->valuedouble < 512.0 || jnb->valuedouble > 262144.0)
      {
         snprintf(err_buf, err_cap, "invalid native_budget_tokens");
         return -1;
      }
      ctx_out->native_budget_tokens = (int)jnb->valuedouble;
   }
   if (js0)
   {
      if (!cJSON_IsNumber(js0) || js0->valuedouble < 0.0)
      {
         snprintf(err_buf, err_cap, "invalid slot0_tokens");
         return -1;
      }
      ctx_out->slot0_tokens = (int)js0->valuedouble;
   }
   if (js1)
   {
      if (!cJSON_IsNumber(js1) || js1->valuedouble < 0.0)
      {
         snprintf(err_buf, err_cap, "invalid slot1_tokens");
         return -1;
      }
      ctx_out->slot1_tokens = (int)js1->valuedouble;
   }
   if (cJSON_IsNumber(jl) && jl->valuedouble >= 1.0 && jl->valuedouble <= 32768.0)
      ctx_out->limit_tokens = (int)jl->valuedouble;
   if (jpf && cJSON_IsBool(jpf))
      prefetch_enabled = cJSON_IsTrue(jpf) ? 1 : 0;

   if (!server_native_budget_check(ctx_out->native_budget_tokens, ctx_out->slot0_tokens,
                                   ctx_out->slot1_tokens, ctx_out->limit_tokens, 0,
                                   &ctx_out->remaining_tokens))
   {
      snprintf(err_buf, err_cap,
               "combined aimee-native slots exceed configured native_budget_tokens");
      return -1;
   }

   const cJSON *jh = cJSON_GetObjectItemCaseSensitive(req_body, "task_hint");
   if (!cJSON_IsString(jh) || !jh->valuestring[0])
      jh = cJSON_GetObjectItemCaseSensitive(req_body, "query");
   if (prefetch_enabled && cJSON_IsString(jh) && jh->valuestring && jh->valuestring[0])
      ctx_out->prefetch_hints = server_native_extract_prefetch_hints(jh->valuestring, 4);
   return 0;
}

void server_native_primitive_enrich_response(server_native_primitive_ctx_t *ctx, int http_status,
                                             char *resp, int cap)
{
   if (http_status == 200)
   {
      cJSON *out = cJSON_Parse(resp);
      if (cJSON_IsObject(out))
      {
         cJSON *nb = cJSON_AddObjectToObject(out, "native_budget");
         if (nb)
         {
            cJSON_AddNumberToObject(nb, "configured_tokens", ctx->native_budget_tokens);
            cJSON_AddNumberToObject(nb, "slot0_tokens", ctx->slot0_tokens);
            cJSON_AddNumberToObject(nb, "slot1_tokens", ctx->slot1_tokens);
            cJSON_AddNumberToObject(nb, "slot2_budget_tokens", ctx->limit_tokens);
            cJSON_AddNumberToObject(nb, "remaining_tokens", ctx->remaining_tokens);
         }
         if (ctx->prefetch_hints && cJSON_GetArraySize(ctx->prefetch_hints) > 0)
         {
            cJSON_AddItemToObject(out, "prefetch_hints", ctx->prefetch_hints);
            ctx->prefetch_hints = NULL;
         }
         char *enriched = cJSON_PrintUnformatted(out);
         if (enriched && (int)strlen(enriched) < cap)
            snprintf(resp, (size_t)cap, "%s", enriched);
         free(enriched);
      }
      cJSON_Delete(out);
   }
   cJSON_Delete(ctx->prefetch_hints);
   ctx->prefetch_hints = NULL;
}
