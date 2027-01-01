/* learning_approach_memory.c: approach-level negative knowledge (S3).
 *
 * See docs/proposals/pending/recursive-self-improvement-closing-the-loops.md */

#include <aimee/learning/approach_memory.h>
#include <aimee/learning/module_api.h>
#include "../../lib/hash_fnv1a.h"
#include "cJSON.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static learning_approach_provider_fn g_approach_provider;

void learning_approach_register_provider(learning_approach_provider_fn fn)
{
   g_approach_provider = fn;
}

static cJSON *learning_approach_call_module(cJSON *req)
{
   if (!g_approach_provider || !req)
      return NULL;
   cJSON_AddNumberToObject(req, "version", 1);
   char *req_str = cJSON_PrintUnformatted(req);
   if (!req_str)
      return NULL;
   char *resp_str = NULL;
   int rc = g_approach_provider(req_str, &resp_str);
   free(req_str);
   if (rc != 0 || !resp_str)
   {
      free(resp_str);
      return NULL;
   }
   cJSON *resp = cJSON_Parse(resp_str);
   free(resp_str);
   if (!resp || !cJSON_IsObject(resp))
   {
      cJSON_Delete(resp);
      return NULL;
   }
   cJSON *ver = cJSON_GetObjectItemCaseSensitive(resp, "version");
   if (!cJSON_IsNumber(ver) || (int)ver->valuedouble != 1)
   {
      cJSON_Delete(resp);
      return NULL;
   }
   return resp;
}

/* Tokens shorter than this carry no topic information and inflate overlap
 * between unrelated goals ("a", "to", "of"). Three, not four: "TLS", "git",
 * "npm", and "SQL" are exactly the specific words a goal turns on. */
#define APPROACH_MIN_TOKEN_LEN 3

/* Function words that survive the length floor and would otherwise inflate
 * every comparison, since almost any two goals share them.
 *
 * The memory module has a curated list of these already
 * (memory_is_stopword_token), but declares it in a PRIVATE header — reaching
 * for it here would cross a module boundary to save duplicating a few strings.
 * This is that list narrowed to the entries the length floor does not already
 * remove. If the two ever need to agree, the fix is to promote memory's to a
 * public contract, not to widen this one.
 *
 * `token` is not NUL-terminated at the call site, so the length is passed. */
static int approach_is_stopword(const char *token, size_t len)
{
   static const char *const words[] = {
       "and",   "are",  "also", "but",   "did",  "for",  "from", "had",  "has",  "have",
       "her",   "him",  "his",  "its",   "just", "like", "not",  "our",  "than", "that",
       "the",   "them", "then", "there", "they", "this", "was",  "were", "what", "when",
       "where", "who",  "why",  "how",   "with", "yes",  "your", NULL};
   for (int i = 0; words[i]; i++)
      if (strlen(words[i]) == len && strncmp(token, words[i], len) == 0)
         return 1;
   return 0;
}

/* Walk `tokens` (space-separated) one token at a time. Returns the token
 * start, sets *len, and advances *cursor; returns NULL at the end. */
static const char *token_next(const char **cursor, size_t *len)
{
   const char *p = *cursor;
   while (*p == ' ')
      p++;
   if (!*p)
      return NULL;
   const char *start = p;
   while (*p && *p != ' ')
      p++;
   *len = (size_t)(p - start);
   *cursor = p;
   return start;
}

static int token_set_has(const char *tokens, const char *needle, size_t needle_len)
{
   const char *cursor = tokens;
   size_t len = 0;
   for (const char *t = token_next(&cursor, &len); t; t = token_next(&cursor, &len))
      if (len == needle_len && strncmp(t, needle, len) == 0)
         return 1;
   return 0;
}

void learning_approach_tokens(const char *text, char *out, size_t out_len)
{
   if (!out || out_len == 0)
      return;
   out[0] = '\0';
   if (!text || !text[0])
      return;

   if (g_approach_provider)
   {
      cJSON *req = cJSON_CreateObject();
      if (req)
      {
         cJSON_AddStringToObject(req, "op", "tokens");
         cJSON_AddStringToObject(req, "text", text);
         cJSON_AddNumberToObject(req, "out_len", (double)out_len);
         cJSON *resp = learning_approach_call_module(req);
         cJSON_Delete(req);
         if (resp)
         {
            cJSON *toks = cJSON_GetObjectItemCaseSensitive(resp, "tokens");
            if (cJSON_IsString(toks) && toks->valuestring)
            {
               snprintf(out, out_len, "%s", toks->valuestring);
               cJSON_Delete(resp);
               return;
            }
            cJSON_Delete(resp);
         }
      }
   }

   size_t o = 0;
   char token[64];
   size_t t = 0;
   for (const char *p = text;; p++)
   {
      unsigned char c = (unsigned char)*p;
      if (isalnum(c))
      {
         if (t + 1 < sizeof(token))
            token[t++] = (char)tolower(c);
         if (*p)
            continue;
      }
      if (t >= APPROACH_MIN_TOKEN_LEN && !approach_is_stopword(token, t))
      {
         token[t] = '\0';
         /* Drop duplicates so a repeated word cannot dominate the overlap. */
         if (!token_set_has(out, token, t) && o + t + 2 < out_len)
         {
            if (o > 0)
               out[o++] = ' ';
            memcpy(out + o, token, t);
            o += t;
            out[o] = '\0';
         }
      }
      t = 0;
      if (!*p)
         break;
   }
}

/* FNV-1a over the normalised token set, in two seeded passes so the signature
 * fills 32 hex characters. */
static uint64_t fnv1a(uint64_t basis, const char *s)
{
   return aimee_fnv1a_64_str_update(basis, s);
}

int learning_approach_signature(const char *text, char *out, size_t out_len)
{
   if (!out || out_len < APPROACH_MEM_SIGNATURE_LEN)
      return -1;
   if (g_approach_provider)
   {
      cJSON *req = cJSON_CreateObject();
      if (req)
      {
         cJSON_AddStringToObject(req, "op", "signature");
         cJSON_AddStringToObject(req, "text", text ? text : "");
         cJSON *resp = learning_approach_call_module(req);
         cJSON_Delete(req);
         if (resp)
         {
            cJSON *sig = cJSON_GetObjectItemCaseSensitive(resp, "signature");
            if (cJSON_IsString(sig) && sig->valuestring &&
                strlen(sig->valuestring) == APPROACH_MEM_SIGNATURE_LEN - 1)
            {
               snprintf(out, out_len, "%s", sig->valuestring);
               cJSON_Delete(resp);
               return 0;
            }
            cJSON_Delete(resp);
         }
      }
   }
   char tokens[APPROACH_MEM_TOKENS_LEN];
   learning_approach_tokens(text, tokens, sizeof(tokens));
   uint64_t a = fnv1a(AIMEE_FNV1A_64_LEGACY_OFFSET, tokens);
   uint64_t b = fnv1a(0x9e3779b97f4a7c15ULL, tokens);
   snprintf(out, out_len, "%016llx%016llx", (unsigned long long)a, (unsigned long long)b);
   return 0;
}

double learning_approach_overlap(const char *tokens_a, const char *tokens_b)
{
   if (!tokens_a || !tokens_b || !tokens_a[0] || !tokens_b[0])
      return 0.0;

   if (g_approach_provider)
   {
      cJSON *req = cJSON_CreateObject();
      if (req)
      {
         cJSON_AddStringToObject(req, "op", "overlap");
         cJSON_AddStringToObject(req, "tokens_a", tokens_a);
         cJSON_AddStringToObject(req, "tokens_b", tokens_b);
         cJSON *resp = learning_approach_call_module(req);
         cJSON_Delete(req);
         if (resp)
         {
            cJSON *ov = cJSON_GetObjectItemCaseSensitive(resp, "overlap");
            if (cJSON_IsNumber(ov))
            {
               double val = ov->valuedouble;
               cJSON_Delete(resp);
               return val;
            }
            cJSON_Delete(resp);
         }
      }
   }

   int in_a = 0, in_both = 0;
   const char *cursor = tokens_a;
   size_t len = 0;
   for (const char *t = token_next(&cursor, &len); t; t = token_next(&cursor, &len))
   {
      in_a++;
      if (token_set_has(tokens_b, t, len))
         in_both++;
   }
   int in_b = 0;
   cursor = tokens_b;
   for (const char *t = token_next(&cursor, &len); t; t = token_next(&cursor, &len))
      in_b++;

   int uni = in_a + in_b - in_both;
   if (uni <= 0)
      return 0.0;
   return (double)in_both / (double)uni;
}
