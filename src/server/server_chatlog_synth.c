#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "server_chatlog_synth.h"

#include "agent_exec.h"
#include "aimee_home.h"
#include "aimee_sha256.h"
#include "config_database.h"
#include "log.h"
#include "memory_authority.h"
#include "request_context.h"
#include "server.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Whole-session transcript ceiling: ~175k tokens, leaving generous room for
 * the synthesis system prompt + reasoning + 8k JSON output inside a 256k slot. */
#define CHATLOG_SYNTH_MAX_TRANSCRIPT_BYTES (700 * 1024)
/* Live sessions are synthesized only after 30 minutes of inactivity (completed). */
#define CHATLOG_SYNTH_IDLE_SECS 1800
/* Worker poll cadence when idle (seconds). */
#define CHATLOG_SYNTH_POLL_SECS 15
/* Per-turn generous timeout for a full 256k whole-session synthesis call. */
#define CHATLOG_SYNTH_HTTP_TIMEOUT_MS (10 * 60 * 1000)
/* Cap extracted memories per session so output stays crisp and high-signal. */
#define CHATLOG_SYNTH_MAX_ITEMS 40

extern int config_synth_chat_endpoint_current(char *out, size_t out_len) __attribute__((weak));
extern cJSON *memory_store_command(const cJSON *req, memory_authority_t authority)
    __attribute__((weak));
extern cJSON *memory_list_command(const cJSON *req) __attribute__((weak));
extern cJSON *memory_user_typed_command(const char *operation, const cJSON *req)
    __attribute__((weak));
extern int agent_http_post(const char *url, const char *auth_header, const char *body,
                           char **response_buf, int timeout_ms, const char *extra_headers)
    __attribute__((weak));
extern const char *server_request_account(void) __attribute__((weak));
extern const char *request_context_principal(void) __attribute__((weak));
extern void request_context_set(const request_context_t *ctx) __attribute__((weak));
extern void request_context_clear(void) __attribute__((weak));

static pthread_mutex_t g_synth_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_synth_cv = PTHREAD_COND_INITIALIZER;
static pthread_t g_synth_thread;
static int g_synth_started = 0;
static int g_synth_stop = 0;
static int g_synth_running_job = 0;
static long g_synth_completed_jobs = 0;
static long g_synth_stored_memories = 0;
static long g_synth_reinforced_memories = 0;

/* Existing L3 context ceiling injected into the whole-session prompt (~8k tokens). */
#define CHATLOG_SYNTH_EXISTING_MAX_BYTES (32 * 1024)

static const char *const CHATLOG_SYNTH_SYSTEM_PROMPT =
    "You are Aimee's long-term memory synthesizer. You are given a COMPLETE conversation "
    "transcript (user turns and final assistant replies; tool dumps were already removed), "
    "and optionally an [Existing L3 Memories] list of memories already stored for this user. "
    "Distill ONLY durable, reusable long-term knowledge that will matter in future sessions.\n\n"
    "Extract items into these kinds:\n"
    "- \"fact\": concrete verified architecture, hosts, ports, file paths, versions, or "
    "system invariants (write as crisp declarative statements naming exact entities so an "
    "ontology/typed-fact extractor can derive clean subject-relation-object triples).\n"
    "- \"preference\": explicit user preferences, workflow rules, or constraints (e.g. "
    "\"Never disable sleep on .252\", \"Hold PR #3197 until explicitly approved\").\n"
    "- \"decision\": architectural or design choices made during the session and their rationale.\n"
    "- \"procedure\": verified multi-step runbooks, deploy commands, or debugging workflows.\n"
    "- \"rule\": soft/advisory engineering guardrails learned from real failures.\n\n"
    "DEDUPLICATION & REINFORCEMENT (CRITICAL):\n"
    "- NEVER create a duplicate memory under a new key when an item in [Existing L3 Memories] "
    "already covers the same fact, preference, decision, procedure, or rule.\n"
    "- If this conversation reaffirms, relies on, or confirms an existing memory without needing "
    "a rewrite, add its EXACT existing key to \"reinforce\" (do NOT re-emit it in \"memories\").\n"
    "- If this conversation updates, refines, or corrects an existing memory, emit it in "
    "\"memories\" with the EXACT SAME key so it updates in place.\n\n"
    "STRICT EXCLUSIONS:\n"
    "- Discard ephemeral task progress, one-off typos, intermediate debugging dead-ends, "
    "and status updates.\n"
    "- NEVER output secrets, API keys, passwords, bearer tokens, or OAuth credentials.\n"
    "- Every item must be self-contained, concise (1-3 sentences), and grounded strictly in "
    "the transcript. Do not invent facts.\n\n"
    "Respond with ONLY a single JSON object (no markdown fences, no commentary) of shape:\n"
    "{\"memories\":[{\"kind\":\"fact|preference|decision|procedure|rule\","
    "\"key\":\"short_snake_case_topic_key\","
    "\"content\":\"Self-contained declarative statement naming concrete entities.\","
    "\"scope\":\"user|project\","
    "\"confidence\":0.85}],\"reinforce\":[\"existing_key_confirmed_in_session\"]}\n"
    "If nothing is new or reinforced, return {\"memories\":[],\"reinforce\":[]}.";

int server_chatlog_synth_is_noise(const char *text)
{
   if (!text)
      return 1;
   while (*text && isspace((unsigned char)*text))
      text++;
   if (!text[0])
      return 1;
   if (text[0] == '/')
      return 1;
   static const char *const prefixes[] = {
       "<task-notification>",
       "<system-reminder>",
       "<command-message>",
       "<command-name>",
       "<local-command-",
       "Goal check-in:",
       "Stop hook feedback:",
       "Base directory for this skill:",
       "This session is being continued from a previous conversation",
   };
   for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
   {
      if (strncmp(text, prefixes[i], strlen(prefixes[i])) == 0)
         return 1;
   }
   if (strstr(text, "<memory_data") != NULL || strstr(text, "<approved_procedures") != NULL)
      return 1;
   return 0;
}

static void sanitize_id_for_filename(const char *in, char *out, size_t cap)
{
   if (!out || cap == 0)
      return;
   size_t j = 0;
   if (in)
   {
      for (size_t i = 0; in[i] && j + 1 < cap; i++)
      {
         unsigned char c = (unsigned char)in[i];
         if (isalnum(c) || c == '-' || c == '_')
            out[j++] = (char)c;
         else if (j > 0 && out[j - 1] != '_')
            out[j++] = '_';
      }
   }
   if (j == 0 && cap > 1)
   {
      snprintf(out, cap, "session");
      return;
   }
   out[j] = '\0';
}

static int ensure_dir(const char *path)
{
   struct stat st;
   if (stat(path, &st) == 0)
      return S_ISDIR(st.st_mode) ? 0 : -1;
   return mkdir(path, 0700) == 0 || errno == EEXIST ? 0 : -1;
}

static int chatlogs_dir(char *out, size_t cap, int queue_sub)
{
   const char *home = aimee_home();
   if (!home || !home[0])
      home = "/tmp";
   char base[1024];
   if (snprintf(base, sizeof(base), "%s/chatlogs", home) >= (int)sizeof(base))
      return -1;
   if (ensure_dir(base) != 0)
      return -1;
   if (queue_sub)
   {
      if (snprintf(out, cap, "%s/queue", base) >= (int)cap)
         return -1;
      return ensure_dir(out);
   }
   if (snprintf(out, cap, "%s", base) >= (int)cap)
      return -1;
   return 0;
}

static void sha256_hex_string(const char *data, size_t len, char out[65])
{
   aimee_sha256_hex(data, len, out);
}

/* Append to a growable heap string buffer. */
typedef struct
{
   char *buf;
   size_t len;
   size_t cap;
   size_t max_bytes;
} synth_buf_t;

static int synth_buf_append(synth_buf_t *b, const char *s, size_t n)
{
   if (!b || !s || n == 0)
      return 0;
   if (b->max_bytes > 0 && b->len >= b->max_bytes)
      return 0;
   if (b->max_bytes > 0 && n > b->max_bytes - b->len)
      n = b->max_bytes - b->len;
   if (b->len + n + 1 > b->cap)
   {
      size_t ncap = b->cap ? b->cap * 2 : 8192;
      while (ncap < b->len + n + 1)
         ncap *= 2;
      char *nb = realloc(b->buf, ncap);
      if (!nb)
         return -1;
      b->buf = nb;
      b->cap = ncap;
   }
   memcpy(b->buf + b->len, s, n);
   b->len += n;
   b->buf[b->len] = '\0';
   return 0;
}

static int synth_buf_append_str(synth_buf_t *b, const char *s)
{
   return s ? synth_buf_append(b, s, strlen(s)) : 0;
}

char *server_chatlog_synth_render_turns(const cJSON *turns, const char *project, size_t max_bytes,
                                        int *turns_kept_out)
{
   if (turns_kept_out)
      *turns_kept_out = 0;
   if (!cJSON_IsArray(turns))
      return NULL;
   synth_buf_t b = {0};
   b.max_bytes = max_bytes > 0 ? max_bytes : CHATLOG_SYNTH_MAX_TRANSCRIPT_BYTES;
   if (project && project[0])
   {
      synth_buf_append_str(&b, "[Project: ");
      synth_buf_append_str(&b, project);
      synth_buf_append_str(&b, "]\n\n");
   }
   int kept = 0;
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, turns)
   {
      if (!cJSON_IsObject(item))
         continue;
      const char *u = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "user"));
      const char *a = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "assistant"));
      const cJSON *acts = cJSON_GetObjectItemCaseSensitive(item, "actions");
      int is_milestone = (u && strcmp(u, "[autonomous milestone]") == 0 && a && a[0] &&
                          !server_chatlog_synth_is_noise(a));
      if (!is_milestone && server_chatlog_synth_is_noise(u))
         continue;
      if (b.max_bytes > 0 && b.len >= b.max_bytes)
         break;
      if (is_milestone)
      {
         synth_buf_append_str(&b, "[Autonomous Milestone]\n");
      }
      else
      {
         synth_buf_append_str(&b, "User: ");
         synth_buf_append_str(&b, u);
         synth_buf_append_str(&b, "\n");
      }
      if (cJSON_IsArray(acts) && cJSON_GetArraySize(acts) > 0)
      {
         synth_buf_append_str(&b, "[Actions: ");
         int first = 1;
         const cJSON *act = NULL;
         cJSON_ArrayForEach(act, acts)
         {
            const char *s = cJSON_GetStringValue(act);
            if (!s || !s[0])
               continue;
            if (!first)
               synth_buf_append_str(&b, "; ");
            synth_buf_append_str(&b, s);
            first = 0;
         }
         synth_buf_append_str(&b, "]\n");
      }
      if (a && a[0] && !server_chatlog_synth_is_noise(a))
      {
         synth_buf_append_str(&b, "Assistant: ");
         synth_buf_append_str(&b, a);
         synth_buf_append_str(&b, "\n");
      }
      synth_buf_append_str(&b, "\n");
      kept++;
   }
   if (turns_kept_out)
      *turns_kept_out = kept;
   if (kept == 0)
   {
      free(b.buf);
      return NULL;
   }
   return b.buf;
}

static int valid_memory_kind(const char *kind)
{
   if (!kind)
      return 0;
   return strcmp(kind, "fact") == 0 || strcmp(kind, "preference") == 0 ||
          strcmp(kind, "decision") == 0 || strcmp(kind, "procedure") == 0 ||
          strcmp(kind, "rule") == 0;
}

static void sanitize_key(const char *in, char *out, size_t cap)
{
   size_t j = 0;
   if (in)
   {
      for (size_t i = 0; in[i] && j + 1 < cap; i++)
      {
         unsigned char c = (unsigned char)in[i];
         if (isalnum(c))
            out[j++] = (char)tolower(c);
         else if ((c == '_' || c == '-' || c == ':' || c == '.' || isspace(c)) && j > 0 &&
                  out[j - 1] != '_')
            out[j++] = '_';
      }
   }
   while (j > 0 && out[j - 1] == '_')
      j--;
   out[j] = '\0';
}

static int parse_synth_response(const char *llm_content, cJSON **memories_out,
                                cJSON **reinforce_out)
{
   if (memories_out)
      *memories_out = NULL;
   if (reinforce_out)
      *reinforce_out = NULL;
   if (!llm_content || !llm_content[0])
      return -1;
   const char *p = llm_content;
   /* Strip leading <think>...</think> reasoning block if a reasoning model emits one. */
   const char *think_end = strstr(p, "</think>");
   if (think_end)
      p = think_end + 8;
   /* Locate the outermost JSON object. */
   const char *start = strchr(p, '{');
   const char *end = strrchr(p, '}');
   if (!start || !end || end <= start)
      return -1;
   size_t jlen = (size_t)(end - start + 1);
   char *slice = malloc(jlen + 1);
   if (!slice)
      return -1;
   memcpy(slice, start, jlen);
   slice[jlen] = '\0';

   cJSON *doc = cJSON_Parse(slice);
   free(slice);
   if (!cJSON_IsObject(doc))
   {
      cJSON_Delete(doc);
      return -1;
   }
   const cJSON *mems = cJSON_GetObjectItemCaseSensitive(doc, "memories");
   const cJSON *reinf = cJSON_GetObjectItemCaseSensitive(doc, "reinforce");
   if (!cJSON_IsArray(mems) && !cJSON_IsArray(reinf))
   {
      cJSON_Delete(doc);
      return -1;
   }
   cJSON *out = cJSON_CreateArray();
   if (!out)
   {
      cJSON_Delete(doc);
      return -1;
   }
   int count = 0;
   const cJSON *m = NULL;
   if (cJSON_IsArray(mems))
   {
      cJSON_ArrayForEach(m, mems)
      {
         if (count >= CHATLOG_SYNTH_MAX_ITEMS)
            break;
         if (!cJSON_IsObject(m))
            continue;
         const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "kind"));
         const char *raw_key = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "key"));
         const char *content = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "content"));
         const char *scope = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "scope"));
         const cJSON *jconf = cJSON_GetObjectItemCaseSensitive(m, "confidence");
         if (!valid_memory_kind(kind) || !content || strlen(content) < 12)
            continue;
         char key[96] = "";
         sanitize_key(raw_key && raw_key[0] ? raw_key : content, key, sizeof(key));
         if (!key[0])
            continue;
         double conf = cJSON_IsNumber(jconf) ? jconf->valuedouble : 0.80;
         if (conf < 0.50)
            conf = 0.50;
         if (conf > 0.95)
            conf = 0.95;
         cJSON *clean = cJSON_CreateObject();
         if (!clean)
            continue;
         cJSON_AddStringToObject(clean, "kind", kind);
         cJSON_AddStringToObject(clean, "key", key);
         cJSON_AddStringToObject(clean, "content", content);
         cJSON_AddStringToObject(clean, "scope",
                                 (scope && strcmp(scope, "project") == 0) ? "project" : "user");
         cJSON_AddNumberToObject(clean, "confidence", conf);
         cJSON_AddItemToArray(out, clean);
         count++;
      }
   }
   cJSON *rout = NULL;
   if (reinforce_out)
   {
      rout = cJSON_CreateArray();
      if (rout && cJSON_IsArray(reinf))
      {
         int rcount = 0;
         const cJSON *r = NULL;
         cJSON_ArrayForEach(r, reinf)
         {
            if (rcount >= CHATLOG_SYNTH_MAX_ITEMS)
               break;
            const char *rk = cJSON_GetStringValue(r);
            if (!rk || !rk[0])
               continue;
            char key[96] = "";
            sanitize_key(rk, key, sizeof(key));
            if (!key[0])
               continue;
            cJSON_AddItemToArray(rout, cJSON_CreateString(key));
            rcount++;
         }
      }
   }
   cJSON_Delete(doc);
   if (memories_out)
      *memories_out = out;
   else
      cJSON_Delete(out);
   if (reinforce_out)
      *reinforce_out = rout;
   return 0;
}

cJSON *server_chatlog_synth_parse_output(const char *llm_content)
{
   cJSON *items = NULL;
   if (parse_synth_response(llm_content, &items, NULL) != 0)
      return NULL;
   return items;
}

static int synth_ledger_has(const char *session_id, const char *hash)
{
   char dir[1024];
   if (chatlogs_dir(dir, sizeof(dir), 0) != 0)
      return 0;
   char path[1100];
   snprintf(path, sizeof(path), "%s/.synthesized.tsv", dir);
   FILE *f = fopen(path, "r");
   if (!f)
      return 0;
   char line[512];
   int found = 0;
   while (fgets(line, sizeof(line), f))
   {
      char *tab1 = strchr(line, '\t');
      if (!tab1)
         continue;
      *tab1 = '\0';
      char *h = tab1 + 1;
      char *tab2 = strchr(h, '\t');
      if (tab2)
         *tab2 = '\0';
      size_t hl = strlen(h);
      while (hl > 0 && (h[hl - 1] == '\n' || h[hl - 1] == '\r'))
         h[--hl] = '\0';
      if (strcmp(line, session_id) == 0 && strcmp(h, hash) == 0)
      {
         found = 1;
         break;
      }
   }
   fclose(f);
   return found;
}

static void synth_ledger_record(const char *session_id, const char *hash, int stored)
{
   char dir[1024];
   if (chatlogs_dir(dir, sizeof(dir), 0) != 0)
      return;
   char path[1100];
   snprintf(path, sizeof(path), "%s/.synthesized.tsv", dir);
   FILE *f = fopen(path, "a");
   if (!f)
      return;
   fprintf(f, "%s\t%s\t%ld\t%d\n", session_id, hash, (long)time(NULL), stored);
   fclose(f);
}

static int resolve_synth_endpoint_and_model(char *url_out, size_t url_cap, char *model_out,
                                            size_t model_cap)
{
   char base[512] = "";
   if (config_synth_chat_endpoint_current &&
       config_synth_chat_endpoint_current(base, sizeof(base)) && base[0])
   {
      /* resolved via config_synth_chat_endpoint_current */
   }
   else
   {
      const char *env = getenv("SYNTHESIS_ENDPOINT");
      if (!env || !env[0])
         return 0;
      snprintf(base, sizeof(base), "%s", env);
   }
   size_t blen = strlen(base);
   while (blen > 0 && base[blen - 1] == '/')
      base[--blen] = '\0';
   if (blen >= 3 && strcmp(base + blen - 3, "/v1") == 0)
      snprintf(url_out, url_cap, "%s/chat/completions", base);
   else
      snprintf(url_out, url_cap, "%s/v1/chat/completions", base);

   const char *m = getenv("SYNTHESIS_MODEL");
   if (!m || !m[0])
      m = "qwen4-unbound-iq6r";
   snprintf(model_out, model_cap, "%s", m);
   return 1;
}

/* Execute one whole-session synthesis call against SYNTHESIS_ENDPOINT and store
 * each validated L3 memory into aims-memory under the session owner's identity. */
/* Asymptotic reinforcement toward 0.99: each corroborating hit from a new session
 * raises confidence/importance so a memory hit 100 times clearly outranks a one-off. */
static double reinforce_confidence(double cur)
{
   if (cur < 0.50)
      cur = 0.50;
   if (cur > 0.99)
      cur = 0.99;
   double next = cur + (0.99 - cur) * 0.20;
   return next > 0.99 ? 0.99 : next;
}

static int store_reply_succeeded(const cJSON *reply, const char **err_msg_out)
{
   if (err_msg_out)
      *err_msg_out = NULL;
   if (!reply)
      return 0;
   cJSON *parsed =
       (cJSON_IsRaw(reply) && reply->valuestring) ? cJSON_Parse(reply->valuestring) : NULL;
   const cJSON *obj = parsed ? parsed : reply;
   const char *st = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, "status"));
   const cJSON *jid = cJSON_GetObjectItemCaseSensitive(obj, "id");
   int ok = (st && strcmp(st, "ok") == 0) ||
            (cJSON_IsNumber(jid) && jid->valuedouble > 0 && (!st || strcmp(st, "error") != 0));
   if (!ok && err_msg_out)
   {
      const char *msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, "message"));
      *err_msg_out = msg;
   }
   cJSON_Delete(parsed);
   return ok;
}

/* Fetch existing L3 memories for the active request context so the whole-session
 * synthesizer can deduplicate semantically and reinforce confirmed memories in place. */
static cJSON *fetch_existing_l3_memories(char **prompt_block_out)
{
   if (prompt_block_out)
      *prompt_block_out = NULL;
   if (!memory_list_command)
      return NULL;
   static const char *const kinds[] = {"fact", "decision", "preference", "procedure", "rule"};
   cJSON *by_key = cJSON_CreateObject();
   if (!by_key)
      return NULL;
   synth_buf_t sb = {0};
   sb.max_bytes = CHATLOG_SYNTH_EXISTING_MAX_BYTES;
   int count = 0;

   for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
   {
      cJSON *lreq = cJSON_CreateObject();
      if (!lreq)
         continue;
      cJSON_AddStringToObject(lreq, "store", "user");
      cJSON_AddStringToObject(lreq, "kind", kinds[i]);
      cJSON_AddNumberToObject(lreq, "limit", 50);
      cJSON *lrep = memory_list_command(lreq);
      cJSON_Delete(lreq);
      if (!lrep)
         continue;
      cJSON *parsed =
          (cJSON_IsRaw(lrep) && lrep->valuestring) ? cJSON_Parse(lrep->valuestring) : NULL;
      const cJSON *obj = parsed ? parsed : lrep;
      const cJSON *arr = cJSON_GetObjectItemCaseSensitive(obj, "memories");
      const cJSON *m = NULL;
      if (cJSON_IsArray(arr))
      {
         cJSON_ArrayForEach(m, arr)
         {
            const char *tier = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "tier"));
            const char *key = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "key"));
            const char *content =
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "content"));
            const cJSON *jconf = cJSON_GetObjectItemCaseSensitive(m, "confidence");
            if (!tier || strcmp(tier, "L3") != 0 || !key || !key[0] || !content || !content[0])
               continue;
            if (cJSON_GetObjectItemCaseSensitive(by_key, key) != NULL)
               continue;
            double conf = cJSON_IsNumber(jconf) ? jconf->valuedouble : 0.80;
            cJSON *rec = cJSON_CreateObject();
            if (!rec)
               continue;
            cJSON_AddStringToObject(rec, "kind", kinds[i]);
            cJSON_AddStringToObject(rec, "content", content);
            cJSON_AddNumberToObject(rec, "confidence", conf);
            cJSON_AddItemToObject(by_key, key, rec);

            if (count == 0)
               synth_buf_append_str(&sb, "[Existing L3 Memories]\n");
            char hdr[192];
            snprintf(hdr, sizeof(hdr), "- [%s] %s (conf=%.2f): ", kinds[i], key, conf);
            synth_buf_append_str(&sb, hdr);
            size_t clen = strlen(content);
            if (clen > 240)
               clen = 240;
            synth_buf_append(&sb, content, clen);
            synth_buf_append_str(&sb, "\n");
            count++;
         }
      }
      cJSON_Delete(parsed);
      cJSON_Delete(lrep);
   }

   if (count == 0)
   {
      free(sb.buf);
      cJSON_Delete(by_key);
      return NULL;
   }
   if (prompt_block_out)
      *prompt_block_out = sb.buf;
   else
      free(sb.buf);
   return by_key;
}

static int synthesize_session_transcript(const char *session_id, const char *project,
                                         const char *account, const char *principal,
                                         const char *transcript, int force)
{
   if (!transcript || !transcript[0] || !agent_http_post || !memory_store_command)
      return 0;
   char url[600] = "", model[128] = "";
   if (!resolve_synth_endpoint_and_model(url, sizeof(url), model, sizeof(model)))
      return 0;

   char hash[65];
   sha256_hex_string(transcript, strlen(transcript), hash);
   if (!force && synth_ledger_has(session_id, hash))
      return 0;

   /* Bind the owning user's request context as model_execution=1 so we can both
    * read existing L3 memories for semantic dedup and store/reinforce under that owner. */
   if (request_context_set)
   {
      request_context_t rctx = {0};
      rctx.model_execution = 1;
      if (account && account[0])
         snprintf(rctx.caller_subject, sizeof(rctx.caller_subject), "%s", account);
      if (principal && principal[0])
         snprintf(rctx.principal, sizeof(rctx.principal), "%s", principal);
      else if (account && account[0])
         snprintf(rctx.principal, sizeof(rctx.principal), "%s", account);
      request_context_set(&rctx);
   }

   char *existing_block = NULL;
   cJSON *existing_l3 = fetch_existing_l3_memories(&existing_block);

   char *user_prompt = NULL;
   if (existing_block && existing_block[0])
   {
      synth_buf_t pb = {0};
      pb.max_bytes = CHATLOG_SYNTH_EXISTING_MAX_BYTES + CHATLOG_SYNTH_MAX_TRANSCRIPT_BYTES + 128;
      synth_buf_append_str(&pb, existing_block);
      synth_buf_append_str(&pb, "\n[Conversation Transcript]\n");
      synth_buf_append_str(&pb, transcript);
      user_prompt = pb.buf;
   }
   free(existing_block);

   cJSON *req = cJSON_CreateObject();
   if (!req)
   {
      free(user_prompt);
      cJSON_Delete(existing_l3);
      if (request_context_clear)
         request_context_clear();
      return -1;
   }
   cJSON_AddStringToObject(req, "model", model);
   cJSON_AddNumberToObject(req, "temperature", 0.1);
   cJSON_AddNumberToObject(req, "max_tokens", 8192);
   cJSON *msgs = cJSON_AddArrayToObject(req, "messages");
   cJSON *sys_m = cJSON_CreateObject();
   cJSON_AddStringToObject(sys_m, "role", "system");
   cJSON_AddStringToObject(sys_m, "content", CHATLOG_SYNTH_SYSTEM_PROMPT);
   cJSON_AddItemToArray(msgs, sys_m);
   cJSON *usr_m = cJSON_CreateObject();
   cJSON_AddStringToObject(usr_m, "role", "user");
   cJSON_AddStringToObject(usr_m, "content", user_prompt ? user_prompt : transcript);
   cJSON_AddItemToArray(msgs, usr_m);
   free(user_prompt);

   char *wire = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!wire)
   {
      cJSON_Delete(existing_l3);
      if (request_context_clear)
         request_context_clear();
      return -1;
   }

   LOG_INFO("chatlog.synth", "synthesizing whole session %s (%zu bytes, model=%s)", session_id,
            strlen(transcript), model);
   char *resp_raw = NULL;
   int http_rc = agent_http_post(url, NULL, wire, &resp_raw, CHATLOG_SYNTH_HTTP_TIMEOUT_MS, NULL);
   free(wire);
   if (http_rc < 200 || http_rc >= 300 || !resp_raw)
   {
      LOG_WARN("chatlog.synth", "synthesis request failed for %s (http=%d)", session_id, http_rc);
      free(resp_raw);
      cJSON_Delete(existing_l3);
      if (request_context_clear)
         request_context_clear();
      return -1;
   }

   cJSON *resp = cJSON_Parse(resp_raw);
   free(resp_raw);
   const char *content = NULL;
   if (cJSON_IsObject(resp))
   {
      const cJSON *choices = cJSON_GetObjectItemCaseSensitive(resp, "choices");
      const cJSON *first = cJSON_IsArray(choices) ? cJSON_GetArrayItem(choices, 0) : NULL;
      const cJSON *msg =
          cJSON_IsObject(first) ? cJSON_GetObjectItemCaseSensitive(first, "message") : NULL;
      content = cJSON_IsObject(msg)
                    ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(msg, "content"))
                    : NULL;
   }
   cJSON *items = NULL;
   cJSON *reinforce_keys = NULL;
   int parse_rc = parse_synth_response(content, &items, &reinforce_keys);
   cJSON_Delete(resp);
   if (parse_rc != 0 || !items)
   {
      LOG_WARN("chatlog.synth", "synthesis output unparseable for session %s", session_id);
      cJSON_Delete(items);
      cJSON_Delete(reinforce_keys);
      cJSON_Delete(existing_l3);
      if (request_context_clear)
         request_context_clear();
      return -1;
   }

   int extracted = cJSON_GetArraySize(items);
   int stored = 0;
   int reinforced = 0;
   int logged_err = 0;
   cJSON *updated_keys = cJSON_CreateObject();
   const cJSON *it = NULL;
   cJSON_ArrayForEach(it, items)
   {
      const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "kind"));
      const char *mkey = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "key"));
      const char *mcontent = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "content"));
      const char *mscope = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "scope"));
      const cJSON *mconf = cJSON_GetObjectItemCaseSensitive(it, "confidence");
      if (!kind || !mkey || !mcontent)
         continue;

      double conf = cJSON_IsNumber(mconf) ? mconf->valuedouble : 0.80;
      const cJSON *prev = existing_l3 ? cJSON_GetObjectItemCaseSensitive(existing_l3, mkey) : NULL;
      if (prev)
      {
         const cJSON *pconf = cJSON_GetObjectItemCaseSensitive(prev, "confidence");
         double boosted = reinforce_confidence(cJSON_IsNumber(pconf) ? pconf->valuedouble : 0.80);
         if (boosted > conf)
            conf = boosted;
      }

      char item_hash[65];
      sha256_hex_string(mcontent, strlen(mcontent), item_hash);
      char idemp[96];
      snprintf(idemp, sizeof(idemp), "chatlog-synth:%.16s:%.16s", session_id, item_hash);

      cJSON *store_req = cJSON_CreateObject();
      if (!store_req)
         continue;
      cJSON_AddStringToObject(store_req, "store", "user");
      cJSON_AddStringToObject(store_req, "key", mkey);
      /* Personal user-store is user-scoped and rejects a separate "project" field;
       * preserve project context in content when not already mentioned. */
      if (project && project[0] && mscope && strcmp(mscope, "project") == 0 &&
          !strstr(mcontent, project))
      {
         size_t plen = strlen(project) + strlen(mcontent) + 4;
         char *prefixed = malloc(plen);
         if (prefixed)
         {
            snprintf(prefixed, plen, "[%s] %s", project, mcontent);
            cJSON_AddStringToObject(store_req, "content", prefixed);
            free(prefixed);
         }
         else
         {
            cJSON_AddStringToObject(store_req, "content", mcontent);
         }
      }
      else
      {
         cJSON_AddStringToObject(store_req, "content", mcontent);
      }
      cJSON_AddStringToObject(store_req, "kind", kind);
      cJSON_AddStringToObject(store_req, "tier", "L3");
      cJSON_AddNumberToObject(store_req, "confidence", conf);
      cJSON_AddStringToObject(store_req, "idempotency_key", idemp);
      cJSON_AddStringToObject(store_req, "session_id", session_id);

      cJSON *reply = memory_store_command(store_req, MEMORY_AUTHORITY_MODEL);
      cJSON_Delete(store_req);
      const char *err_msg = NULL;
      if (store_reply_succeeded(reply, &err_msg))
      {
         stored++;
         if (updated_keys)
            cJSON_AddBoolToObject(updated_keys, mkey, 1);
      }
      else if (reply && !logged_err)
      {
         LOG_WARN("chatlog.synth", "memory.store failed for %s (%s): %s", session_id, mkey,
                  err_msg ? err_msg : "unknown");
         logged_err = 1;
      }
      cJSON_Delete(reply);
   }

   /* Reinforce confirmed existing L3 memories in place: same key/kind/content,
    * higher confidence + new corroborating session_id revision, zero duplicates. */
   int reinforce_valid = 0;
   if (existing_l3 && cJSON_IsArray(reinforce_keys))
   {
      const cJSON *rk_item = NULL;
      cJSON_ArrayForEach(rk_item, reinforce_keys)
      {
         const char *rkey = cJSON_GetStringValue(rk_item);
         if (!rkey || !rkey[0])
            continue;
         if (updated_keys && cJSON_GetObjectItemCaseSensitive(updated_keys, rkey) != NULL)
            continue;
         const cJSON *prev = cJSON_GetObjectItemCaseSensitive(existing_l3, rkey);
         if (!prev)
            continue;
         const char *pkind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(prev, "kind"));
         const char *pcontent =
             cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(prev, "content"));
         const cJSON *pconf = cJSON_GetObjectItemCaseSensitive(prev, "confidence");
         if (!pkind || !pcontent)
            continue;
         reinforce_valid++;

         double new_conf = reinforce_confidence(cJSON_IsNumber(pconf) ? pconf->valuedouble : 0.80);
         char idemp[128];
         snprintf(idemp, sizeof(idemp), "chatlog-synth-hit:%.16s:%.64s", session_id, rkey);

         cJSON *hit_req = cJSON_CreateObject();
         if (!hit_req)
            continue;
         cJSON_AddStringToObject(hit_req, "store", "user");
         cJSON_AddStringToObject(hit_req, "key", rkey);
         cJSON_AddStringToObject(hit_req, "content", pcontent);
         cJSON_AddStringToObject(hit_req, "kind", pkind);
         cJSON_AddStringToObject(hit_req, "tier", "L3");
         cJSON_AddNumberToObject(hit_req, "confidence", new_conf);
         cJSON_AddStringToObject(hit_req, "idempotency_key", idemp);
         cJSON_AddStringToObject(hit_req, "session_id", session_id);

         cJSON *reply = memory_store_command(hit_req, MEMORY_AUTHORITY_MODEL);
         cJSON_Delete(hit_req);
         if (store_reply_succeeded(reply, NULL))
         {
            reinforced++;
            if (updated_keys)
               cJSON_AddBoolToObject(updated_keys, rkey, 1);
         }
         cJSON_Delete(reply);
      }
   }

   if (request_context_clear)
      request_context_clear();

   cJSON_Delete(updated_keys);
   cJSON_Delete(existing_l3);
   cJSON_Delete(reinforce_keys);
   cJSON_Delete(items);
   if ((extracted > 0 || reinforce_valid > 0) && stored == 0 && reinforced == 0)
      return -1;
   synth_ledger_record(session_id, hash, stored + reinforced);

   pthread_mutex_lock(&g_synth_mu);
   g_synth_completed_jobs++;
   g_synth_stored_memories += stored;
   g_synth_reinforced_memories += reinforced;
   pthread_mutex_unlock(&g_synth_mu);

   LOG_INFO("chatlog.synth",
            "session %s synthesized: extracted %d, stored %d, reinforced %d L3 memories",
            session_id, extracted, stored, reinforced);
   return stored + reinforced;
}

static char *read_whole_file(const char *path, size_t max_bytes)
{
   FILE *f = fopen(path, "rb");
   if (!f)
      return NULL;
   if (fseek(f, 0, SEEK_END) != 0)
   {
      fclose(f);
      return NULL;
   }
   long sz = ftell(f);
   if (sz <= 0 || (size_t)sz > max_bytes)
   {
      fclose(f);
      return NULL;
   }
   rewind(f);
   char *buf = malloc((size_t)sz + 1);
   if (!buf)
   {
      fclose(f);
      return NULL;
   }
   size_t rd = fread(buf, 1, (size_t)sz, f);
   fclose(f);
   buf[rd] = '\0';
   return buf;
}

static int process_one_queued_file(const char *qdir)
{
   DIR *d = opendir(qdir);
   if (!d)
      return 0;
   char chosen[1200] = "";
   struct dirent *e;
   while ((e = readdir(d)) != NULL)
   {
      size_t nlen = strlen(e->d_name);
      if (nlen < 6 || strcmp(e->d_name + nlen - 5, ".json") != 0)
         continue;
      snprintf(chosen, sizeof(chosen), "%s/%s", qdir, e->d_name);
      break;
   }
   closedir(d);
   if (!chosen[0])
      return 0;

   char *raw = read_whole_file(chosen, 2 * 1024 * 1024);
   if (!raw)
   {
      unlink(chosen);
      return 1;
   }
   cJSON *job = cJSON_Parse(raw);
   free(raw);
   if (!cJSON_IsObject(job))
   {
      cJSON_Delete(job);
      unlink(chosen);
      return 1;
   }
   const char *sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(job, "session_id"));
   const char *proj = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(job, "project"));
   const char *acct = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(job, "account"));
   const char *princ = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(job, "principal"));
   const char *transcript =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(job, "transcript"));
   int force = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(job, "force"));

   pthread_mutex_lock(&g_synth_mu);
   g_synth_running_job = 1;
   pthread_mutex_unlock(&g_synth_mu);

   int rc = synthesize_session_transcript(sid ? sid : "unknown", proj ? proj : "", acct ? acct : "",
                                          princ ? princ : "", transcript, force);

   pthread_mutex_lock(&g_synth_mu);
   g_synth_running_job = 0;
   pthread_mutex_unlock(&g_synth_mu);

   cJSON_Delete(job);
   /* Remove job file on success or already-synthesized; keep on transient HTTP error
    * so it retries after backoff, unless it's malformed. */
   if (rc >= 0)
      unlink(chosen);
   return rc >= 0 ? 1 : -1;
}

static int process_one_idle_live_session(const char *dir)
{
   DIR *d = opendir(dir);
   if (!d)
      return 0;
   time_t now = time(NULL);
   char chosen[1200] = "";
   char sid[160] = "";
   struct dirent *e;
   while ((e = readdir(d)) != NULL)
   {
      size_t nlen = strlen(e->d_name);
      if (nlen < 7 || strcmp(e->d_name + nlen - 6, ".jsonl") != 0)
         continue;
      char path[1200];
      snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
      struct stat st;
      if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
         continue;
      if (now - st.st_mtime < CHATLOG_SYNTH_IDLE_SECS)
         continue;
      snprintf(chosen, sizeof(chosen), "%s", path);
      size_t slen = nlen - 6;
      if (slen >= sizeof(sid))
         slen = sizeof(sid) - 1;
      memcpy(sid, e->d_name, slen);
      sid[slen] = '\0';
      break;
   }
   closedir(d);
   if (!chosen[0])
      return 0;

   FILE *f = fopen(chosen, "rb");
   if (!f)
      return 0;
   cJSON *turns = cJSON_CreateArray();
   char project[128] = "", account[128] = "", principal[128] = "";
   char *line = NULL;
   size_t lcap = 0;
   ssize_t nread;
   while ((nread = getline(&line, &lcap, f)) > 0)
   {
      cJSON *row = cJSON_Parse(line);
      if (!cJSON_IsObject(row))
      {
         cJSON_Delete(row);
         continue;
      }
      if (!project[0])
      {
         const char *p = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "project"));
         if (p && p[0])
            snprintf(project, sizeof(project), "%s", p);
      }
      if (!account[0])
      {
         const char *a = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "account"));
         if (a && a[0])
            snprintf(account, sizeof(account), "%s", a);
      }
      if (!principal[0])
      {
         const char *pr = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(row, "principal"));
         if (pr && pr[0])
            snprintf(principal, sizeof(principal), "%s", pr);
      }
      cJSON_AddItemToArray(turns, row);
   }
   free(line);
   fclose(f);

   int kept = 0;
   char *transcript =
       server_chatlog_synth_render_turns(turns, project, CHATLOG_SYNTH_MAX_TRANSCRIPT_BYTES, &kept);
   cJSON_Delete(turns);
   if (!transcript || kept == 0)
   {
      free(transcript);
      unlink(chosen);
      return 0;
   }

   char hash[65];
   sha256_hex_string(transcript, strlen(transcript), hash);
   if (synth_ledger_has(sid, hash))
   {
      free(transcript);
      unlink(chosen);
      return 0;
   }

   pthread_mutex_lock(&g_synth_mu);
   g_synth_running_job = 1;
   pthread_mutex_unlock(&g_synth_mu);

   int rc = synthesize_session_transcript(sid, project, account, principal, transcript, 0);

   pthread_mutex_lock(&g_synth_mu);
   g_synth_running_job = 0;
   pthread_mutex_unlock(&g_synth_mu);

   free(transcript);
   if (rc >= 0)
      unlink(chosen);
   return rc >= 0 ? 1 : -1;
}

static void *synth_worker_main(void *arg)
{
   (void)arg;
   for (;;)
   {
      pthread_mutex_lock(&g_synth_mu);
      if (g_synth_stop)
      {
         pthread_mutex_unlock(&g_synth_mu);
         break;
      }
      pthread_mutex_unlock(&g_synth_mu);

      char url[600] = "", model[128] = "";
      int did_work = 0;
      if (resolve_synth_endpoint_and_model(url, sizeof(url), model, sizeof(model)))
      {
         char qdir[1024], dir[1024];
         if (chatlogs_dir(qdir, sizeof(qdir), 1) == 0)
            did_work = process_one_queued_file(qdir);
         if (!did_work && chatlogs_dir(dir, sizeof(dir), 0) == 0)
            did_work = process_one_idle_live_session(dir);
      }

      pthread_mutex_lock(&g_synth_mu);
      if (!g_synth_stop)
      {
         struct timespec ts;
         clock_gettime(CLOCK_REALTIME, &ts);
         ts.tv_sec += (did_work < 0) ? 60 : (did_work > 0 ? 2 : CHATLOG_SYNTH_POLL_SECS);
         pthread_cond_timedwait(&g_synth_cv, &g_synth_mu, &ts);
      }
      pthread_mutex_unlock(&g_synth_mu);
   }
   return NULL;
}

void server_chatlog_synth_init(void)
{
   pthread_mutex_lock(&g_synth_mu);
   if (g_synth_started)
   {
      pthread_mutex_unlock(&g_synth_mu);
      return;
   }
   g_synth_stop = 0;
   if (pthread_create(&g_synth_thread, NULL, synth_worker_main, NULL) == 0)
      g_synth_started = 1;
   pthread_mutex_unlock(&g_synth_mu);
}

void server_chatlog_synth_shutdown(void)
{
   pthread_mutex_lock(&g_synth_mu);
   if (!g_synth_started)
   {
      pthread_mutex_unlock(&g_synth_mu);
      return;
   }
   g_synth_stop = 1;
   pthread_cond_broadcast(&g_synth_cv);
   pthread_mutex_unlock(&g_synth_mu);
   pthread_join(g_synth_thread, NULL);
   pthread_mutex_lock(&g_synth_mu);
   g_synth_started = 0;
   pthread_mutex_unlock(&g_synth_mu);
}

void server_chatlog_synth_record_turn(const char *session_id, const char *project,
                                      const char *user_text, const char *assistant_text)
{
   if (!session_id || !session_id[0] || server_chatlog_synth_is_noise(user_text))
      return;
   char dir[1024];
   if (chatlogs_dir(dir, sizeof(dir), 0) != 0)
      return;
   char safe_sid[128];
   sanitize_id_for_filename(session_id, safe_sid, sizeof(safe_sid));
   char path[1200];
   if (snprintf(path, sizeof(path), "%s/%s.jsonl", dir, safe_sid) >= (int)sizeof(path))
      return;

   cJSON *row = cJSON_CreateObject();
   if (!row)
      return;
   cJSON_AddStringToObject(row, "user", user_text);
   if (assistant_text && assistant_text[0] && !server_chatlog_synth_is_noise(assistant_text))
      cJSON_AddStringToObject(row, "assistant", assistant_text);
   if (project && project[0])
      cJSON_AddStringToObject(row, "project", project);
   const char *acct = server_request_account ? server_request_account() : "";
   const char *princ = request_context_principal ? request_context_principal() : "";
   if (acct && acct[0])
      cJSON_AddStringToObject(row, "account", acct);
   if (princ && princ[0])
      cJSON_AddStringToObject(row, "principal", princ);
   cJSON_AddNumberToObject(row, "ts", (double)time(NULL));

   char *line = cJSON_PrintUnformatted(row);
   cJSON_Delete(row);
   if (!line)
      return;

   pthread_mutex_lock(&g_synth_mu);
   FILE *f = fopen(path, "a");
   if (f)
   {
      fprintf(f, "%s\n", line);
      fclose(f);
   }
   pthread_mutex_unlock(&g_synth_mu);
   free(line);
}

static int count_pending_queue(void)
{
   char qdir[1024];
   if (chatlogs_dir(qdir, sizeof(qdir), 1) != 0)
      return 0;
   DIR *d = opendir(qdir);
   if (!d)
      return 0;
   int n = 0;
   struct dirent *e;
   while ((e = readdir(d)) != NULL)
   {
      size_t l = strlen(e->d_name);
      if (l >= 6 && strcmp(e->d_name + l - 5, ".json") == 0)
         n++;
   }
   closedir(d);
   return n;
}

static int synth_ledger_has_session(const char *session_id)
{
   char dir[1024];
   if (!session_id || !session_id[0] || chatlogs_dir(dir, sizeof(dir), 0) != 0)
      return 0;
   char path[1100];
   snprintf(path, sizeof(path), "%s/.synthesized.tsv", dir);
   FILE *f = fopen(path, "r");
   if (!f)
      return 0;
   char line[512];
   int found = 0;
   while (fgets(line, sizeof(line), f))
   {
      char *tab = strchr(line, '\t');
      if (!tab)
         continue;
      *tab = '\0';
      if (strcmp(line, session_id) == 0)
      {
         found = 1;
         break;
      }
   }
   fclose(f);
   return found;
}

int server_chatlog_synth_handle_http(const char *body, char *resp, int cap)
{
   cJSON *req = (body && body[0]) ? cJSON_Parse(body) : cJSON_CreateObject();
   if (!cJSON_IsObject(req))
   {
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"status\":\"error\",\"message\":\"invalid JSON body for chatlog synthesis\"}");
      return 400;
   }
   const char *action = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "action"));
   if (action && strcmp(action, "check") == 0)
   {
      const char *csid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "session_id"));
      int mined = synth_ledger_has_session(csid);
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap, "{\"status\":\"ok\",\"mined\":%s}", mined ? "true" : "false");
      return 200;
   }
   if (action && strcmp(action, "facts") == 0)
   {
      if (!memory_user_typed_command)
      {
         cJSON_Delete(req);
         snprintf(resp, (size_t)cap,
                  "{\"status\":\"error\",\"message\":\"typed facts unavailable\"}");
         return 503;
      }
      const char *query = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "query"));
      const cJSON *jlim = cJSON_GetObjectItemCaseSensitive(req, "limit");
      int limit = (cJSON_IsNumber(jlim) && jlim->valueint > 0) ? jlim->valueint : 20;
      if (limit > 50)
         limit = 50;
      cJSON *freq = cJSON_CreateObject();
      const char *op = (query && query[0]) ? "user-search-graph" : "user-facts";
      if (query && query[0])
         cJSON_AddStringToObject(freq, "query", query);
      cJSON_AddNumberToObject(freq, "limit", limit);
      cJSON *fres = memory_user_typed_command(op, freq);
      cJSON_Delete(freq);
      cJSON_Delete(req);
      if (!fres)
      {
         snprintf(resp, (size_t)cap, "{\"status\":\"ok\",\"operation\":\"%s\",\"available\":false}",
                  op);
         return 200;
      }
      char *printed = cJSON_PrintUnformatted(fres);
      cJSON_Delete(fres);
      if (!printed)
      {
         snprintf(resp, (size_t)cap, "{\"status\":\"error\",\"message\":\"out of memory\"}");
         return 500;
      }
      snprintf(resp, (size_t)cap, "%s", printed);
      free(printed);
      return 200;
   }
   if (action && strcmp(action, "status") == 0)
   {
      char url[600] = "", model[128] = "";
      int enabled = resolve_synth_endpoint_and_model(url, sizeof(url), model, sizeof(model));
      int pending = count_pending_queue();
      pthread_mutex_lock(&g_synth_mu);
      int running = g_synth_running_job;
      long completed = g_synth_completed_jobs;
      long stored = g_synth_stored_memories;
      long reinforced = g_synth_reinforced_memories;
      pthread_mutex_unlock(&g_synth_mu);
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"status\":\"ok\",\"enabled\":%s,\"model\":\"%s\",\"pending\":%d,"
               "\"running\":%s,\"completed\":%ld,\"memories_stored\":%ld,"
               "\"memories_reinforced\":%ld}",
               enabled ? "true" : "false", model, pending, running ? "true" : "false", completed,
               stored, reinforced);
      return 200;
   }

   const char *sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "session_id"));
   const char *proj = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "project"));
   const char *compaction =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "compaction_summary"));
   const char *raw_transcript =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "transcript"));
   const cJSON *turns = cJSON_GetObjectItemCaseSensitive(req, "turns");
   int force = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(req, "force"));

   if (!sid || !sid[0])
   {
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap, "{\"status\":\"error\",\"message\":\"session_id is required\"}");
      return 400;
   }

   int kept = 0;
   char *rendered = NULL;
   if (cJSON_IsArray(turns))
   {
      char *turns_body =
          server_chatlog_synth_render_turns(turns, proj, CHATLOG_SYNTH_MAX_TRANSCRIPT_BYTES, &kept);
      if (compaction && compaction[0])
      {
         synth_buf_t combined = {0};
         combined.max_bytes = CHATLOG_SYNTH_MAX_TRANSCRIPT_BYTES;
         if (proj && proj[0])
         {
            synth_buf_append_str(&combined, "[Project: ");
            synth_buf_append_str(&combined, proj);
            synth_buf_append_str(&combined, "]\n\n");
         }
         synth_buf_append_str(&combined, "[Session Compaction Summary]\n");
         synth_buf_append_str(&combined, compaction);
         synth_buf_append_str(&combined, "\n\n");
         if (turns_body)
            synth_buf_append_str(&combined, turns_body);
         free(turns_body);
         rendered = combined.buf;
         if (kept == 0 && rendered && rendered[0])
            kept = 1;
      }
      else
      {
         rendered = turns_body;
      }
   }
   else if (raw_transcript && raw_transcript[0])
   {
      size_t rlen = strlen(raw_transcript);
      if (rlen > CHATLOG_SYNTH_MAX_TRANSCRIPT_BYTES)
         rlen = CHATLOG_SYNTH_MAX_TRANSCRIPT_BYTES;
      rendered = malloc(rlen + 1);
      if (rendered)
      {
         memcpy(rendered, raw_transcript, rlen);
         rendered[rlen] = '\0';
         kept = 1;
      }
   }

   if (!rendered || !rendered[0])
   {
      free(rendered);
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"status\":\"ok\",\"queued\":false,\"reason\":\"no_substantive_turns\"}");
      return 200;
   }

   char hash[65];
   sha256_hex_string(rendered, strlen(rendered), hash);
   if (!force && synth_ledger_has(sid, hash))
   {
      free(rendered);
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"status\":\"ok\",\"queued\":false,\"reason\":\"already_synthesized\"}");
      return 200;
   }

   char qdir[1024];
   if (chatlogs_dir(qdir, sizeof(qdir), 1) != 0)
   {
      free(rendered);
      cJSON_Delete(req);
      snprintf(resp, (size_t)cap,
               "{\"status\":\"error\",\"message\":\"cannot access chatlog queue directory\"}");
      return 500;
   }

   char safe_sid[128];
   sanitize_id_for_filename(sid, safe_sid, sizeof(safe_sid));
   char qpath[1200];
   snprintf(qpath, sizeof(qpath), "%s/%s.json", qdir, safe_sid);

   cJSON *job = cJSON_CreateObject();
   cJSON_AddStringToObject(job, "session_id", sid);
   if (proj && proj[0])
      cJSON_AddStringToObject(job, "project", proj);
   const char *acct = server_request_account ? server_request_account() : "";
   const char *princ = request_context_principal ? request_context_principal() : "";
   if (acct && acct[0])
      cJSON_AddStringToObject(job, "account", acct);
   if (princ && princ[0])
      cJSON_AddStringToObject(job, "principal", princ);
   cJSON_AddStringToObject(job, "transcript", rendered);
   if (force)
      cJSON_AddBoolToObject(job, "force", 1);

   char *jwire = cJSON_PrintUnformatted(job);
   cJSON_Delete(job);
   size_t bytes = strlen(rendered);
   free(rendered);
   cJSON_Delete(req);

   if (!jwire)
   {
      snprintf(resp, (size_t)cap, "{\"status\":\"error\",\"message\":\"out of memory\"}");
      return 500;
   }
   FILE *f = fopen(qpath, "wb");
   if (!f)
   {
      free(jwire);
      snprintf(resp, (size_t)cap,
               "{\"status\":\"error\",\"message\":\"failed to write synthesis job\"}");
      return 500;
   }
   fwrite(jwire, 1, strlen(jwire), f);
   fclose(f);
   free(jwire);

   pthread_mutex_lock(&g_synth_mu);
   pthread_cond_signal(&g_synth_cv);
   pthread_mutex_unlock(&g_synth_mu);

   snprintf(resp, (size_t)cap,
            "{\"status\":\"ok\",\"queued\":true,\"session_id\":\"%s\",\"turns\":%d,\"bytes\":%zu}",
            safe_sid, kept, bytes);
   return 200;
}
