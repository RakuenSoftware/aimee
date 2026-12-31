/* gemini_headless.c: `agy` headless lifecycle and stream-json parser.
 *
 * Mirrors claude_headless.c for Google Antigravity CLI (`agy`): runs
 * `agy --input-format text --output-format stream-json` argv-only (no shell)
 * with the prompt staged on stdin (avoiding Linux's 128 KiB MAX_ARG_STRLEN),
 * materializes Vault-sealed Google OAuth credentials into a per-turn 0700
 * runtime HOME (`$HOME/.gemini/antigravity-cli/antigravity-oauth-token`) when
 * auth_type is "gemini-oauth", disables D-Bus keyring lookups, scrubs and
 * removes the credentials on exit, and parses JSONL events (`init`,
 * `step_update`, `message`, `tool_use`, `error`, `result`) into `agent_result_t`. */
#include "gemini_headless.h"
#include "gemini_host_bridge.h"

#include "aimee.h"
#include "cJSON.h"
#include "lib/hash_fnv1a.h"
#include "log.h"
#include "mono_time.h"
#include "platform_path.h"
#include "vault_service.h"

/* Non-server unit tests link gemini_headless.o without vault_service.o,
 * request_context.o, or gemini_host_bridge.o. */
extern vault_status_t vault_service_get_server_principal(const char *agent, const char *cred,
                                                         char *out, size_t out_len)
    __attribute__((weak));
extern const char *request_context_runner_channel(void) __attribute__((weak));
extern const char *server_http_identity_session_hdr(void) __attribute__((weak));
extern const char *server_http_identity_principal(void) __attribute__((weak));
extern int server_http_sse_client_disconnected(void) __attribute__((weak));
extern int gemini_host_bridge_start(const char *runner_channel, gemini_host_bridge_t *out)
    __attribute__((weak));
extern int gemini_host_bridge_write_mcp_config(const gemini_host_bridge_t *bridge, const char *home,
                                               char *cfg_path_out, size_t cfg_path_cap)
    __attribute__((weak));
extern void gemini_host_bridge_stop(gemini_host_bridge_t *bridge) __attribute__((weak));

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define GEMINI_DEFAULT_TIMEOUT_MS     600000
#define GEMINI_NO_TOOLS_TIMEOUT_MS    180000
#define GEMINI_MAX_TURN_TIMEOUT_MS    7200000
#define GEMINI_MAX_RESPONSE_BYTES     (4u * 1024u * 1024u)
#define GEMINI_PROMPT_MAX_BYTES       (140u * 1024u)
#define GEMINI_PROMPT_SYSTEM_CAP      (24u * 1024u)
#define GEMINI_PROMPT_FINAL_CAP       (32u * 1024u)
#define GEMINI_PROMPT_HISTORY_MSG_CAP (16u * 1024u)
#define GEMINI_TOOL_OUT_PREVIEW_CAP   1536u
#define GEMINI_TOOL_ARG_STR_CAP       512u
#define GEMINI_MAX_ACTIVE_TURNS       32
#define GEMINI_MAX_RESUME_CACHE       16
#define GEMINI_RESUME_TTL_MS          (2u * 60u * 60u * 1000u)
#define GEMINI_YIELD_BRIDGE_WAIT_MS   5000u
#define GEMINI_YIELD_TERM_WAIT_MS     2000u
#define GEMINI_YIELD_SELF_GRACE_MS    2000u

typedef struct
{
   int in_use;
   char principal[128];
   char session_id[128];
   uint64_t prompt_hash;
   uint64_t started_ms;
   atomic_int yield_requested;
} gemini_active_turn_t;

typedef struct
{
   int in_use;
   int last_yielded;
   char principal[128];
   char session_id[128];
   char conversation_id[128];
   char home_dir[256];
   uint64_t last_used_ms;
} gemini_resume_entry_t;

static pthread_mutex_t g_gemini_turn_mu = PTHREAD_MUTEX_INITIALIZER;
static gemini_active_turn_t g_gemini_active_turns[GEMINI_MAX_ACTIVE_TURNS];
static gemini_resume_entry_t g_gemini_resume_cache[GEMINI_MAX_RESUME_CACHE];

static uint64_t gemini_mono_ms(void)
{
   return aimee_monotonic_ms();
}

static uint64_t gemini_fnv1a(const char *s)
{
   if (!s)
      return AIMEE_FNV1A_64_OFFSET;
   while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
      s++;
   size_t len = strlen(s);
   while (len > 0 &&
          (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n'))
      len--;
   return aimee_fnv1a_64(s, len);
}

static int gemini_safe_session_id(const char *sid)
{
   if (!sid || !sid[0] || strlen(sid) > 96)
      return 0;
   for (const unsigned char *p = (const unsigned char *)sid; *p; p++)
      if (!isalnum(*p) && *p != '-' && *p != '_')
         return 0;
   return 1;
}

static void gemini_rm_rf(const char *path)
{
   if (!path || !path[0] || strcmp(path, "/") == 0)
      return;
   struct stat st;
   if (lstat(path, &st) != 0)
      return;
   if (!S_ISDIR(st.st_mode))
   {
      unlink(path);
      return;
   }
   DIR *d = opendir(path);
   if (d)
   {
      struct dirent *ent;
      while ((ent = readdir(d)) != NULL)
      {
         if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
         char child[1024];
         int n = snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
         if (n > 0 && (size_t)n < sizeof(child))
            gemini_rm_rf(child);
      }
      closedir(d);
   }
   rmdir(path);
}

/* Strip all `<aimee-session-id>...</aimee-session-id>` markers from `src`,
 * recording the last valid ID into `sid_out` (if non-NULL). Caller frees. */
static char *gemini_strip_session_tags(const char *src, char *sid_out, size_t sid_cap)
{
   if (!src)
      return NULL;
   static const char open_tag[] = "<aimee-session-id>";
   static const char close_tag[] = "</aimee-session-id>";
   const size_t open_len = sizeof(open_tag) - 1;
   const size_t close_len = sizeof(close_tag) - 1;
   size_t slen = strlen(src);
   char *out = malloc(slen + 1);
   if (!out)
      return NULL;
   size_t w = 0;
   const char *p = src;
   while (*p)
   {
      const char *hit = strstr(p, open_tag);
      if (!hit)
      {
         size_t rem = strlen(p);
         memcpy(out + w, p, rem);
         w += rem;
         break;
      }
      const char *val = hit + open_len;
      const char *end = strstr(val, close_tag);
      if (!end)
      {
         size_t rem = strlen(p);
         memcpy(out + w, p, rem);
         w += rem;
         break;
      }
      size_t id_len = (size_t)(end - val);
      char candidate[128] = "";
      if (id_len > 0 && id_len < sizeof(candidate))
      {
         memcpy(candidate, val, id_len);
         candidate[id_len] = '\0';
      }
      if (gemini_safe_session_id(candidate))
      {
         if (sid_out && sid_cap > 0)
            snprintf(sid_out, sid_cap, "%s", candidate);
         size_t prefix = (size_t)(hit - p);
         memcpy(out + w, p, prefix);
         w += prefix;
         p = end + close_len;
         while (*p == '\r' || *p == '\n')
            p++;
      }
      else
      {
         size_t step = (size_t)((hit + open_len) - p);
         memcpy(out + w, p, step);
         w += step;
         p = hit + open_len;
      }
   }
   out[w] = '\0';
   return out;
}

static int gemini_principal_matches(const char *a, const char *b)
{
   if (!a || !a[0] || !b || !b[0])
      return 1;
   return strcmp(a, b) == 0;
}

static gemini_active_turn_t *gemini_turn_register(const char *principal, const char *session_id,
                                                  uint64_t prompt_hash)
{
   if (!session_id || !session_id[0])
      return NULL;
   gemini_active_turn_t *slot = NULL;
   pthread_mutex_lock(&g_gemini_turn_mu);
   for (int i = 0; i < GEMINI_MAX_ACTIVE_TURNS; i++)
   {
      if (!g_gemini_active_turns[i].in_use)
      {
         slot = &g_gemini_active_turns[i];
         memset(slot, 0, sizeof(*slot));
         slot->in_use = 1;
         snprintf(slot->principal, sizeof(slot->principal), "%s", principal ? principal : "");
         snprintf(slot->session_id, sizeof(slot->session_id), "%s", session_id);
         slot->prompt_hash = prompt_hash;
         slot->started_ms = gemini_mono_ms();
         atomic_init(&slot->yield_requested, 0);
         break;
      }
   }
   pthread_mutex_unlock(&g_gemini_turn_mu);
   return slot;
}

static void gemini_turn_unregister(gemini_active_turn_t *slot)
{
   if (!slot)
      return;
   pthread_mutex_lock(&g_gemini_turn_mu);
   slot->in_use = 0;
   atomic_store(&slot->yield_requested, 0);
   pthread_mutex_unlock(&g_gemini_turn_mu);
}

static int gemini_resume_lookup(const char *principal, const char *session_id, char *conv_out,
                                size_t conv_cap, char *home_out, size_t home_cap,
                                int *was_yielded_out)
{
   if (was_yielded_out)
      *was_yielded_out = 0;
   if (!session_id || !session_id[0])
      return 0;
   int found = 0;
   uint64_t now = gemini_mono_ms();
   char stale_dir[256] = "";
   pthread_mutex_lock(&g_gemini_turn_mu);
   for (int i = 0; i < GEMINI_MAX_RESUME_CACHE; i++)
   {
      gemini_resume_entry_t *e = &g_gemini_resume_cache[i];
      if (!e->in_use)
         continue;
      if (strcmp(e->session_id, session_id) == 0 &&
          gemini_principal_matches(e->principal, principal))
      {
         if (now - e->last_used_ms > GEMINI_RESUME_TTL_MS || !e->home_dir[0] ||
             access(e->home_dir, F_OK) != 0)
         {
            snprintf(stale_dir, sizeof(stale_dir), "%s", e->home_dir);
            e->in_use = 0;
         }
         else
         {
            e->last_used_ms = now;
            if (conv_out && conv_cap > 0)
               snprintf(conv_out, conv_cap, "%s", e->conversation_id);
            if (home_out && home_cap > 0)
               snprintf(home_out, home_cap, "%s", e->home_dir);
            if (was_yielded_out)
               *was_yielded_out = e->last_yielded;
            found = 1;
         }
         break;
      }
   }
   pthread_mutex_unlock(&g_gemini_turn_mu);
   if (stale_dir[0])
      gemini_rm_rf(stale_dir);
   return found;
}

static void gemini_resume_store(const char *principal, const char *session_id,
                                const char *conversation_id, const char *home_dir, int was_yielded)
{
   if (!session_id || !session_id[0] || !conversation_id || !conversation_id[0] || !home_dir ||
       !home_dir[0])
      return;
   uint64_t now = gemini_mono_ms();
   char evicted_dir[256] = "";
   pthread_mutex_lock(&g_gemini_turn_mu);
   int idx = -1;
   int oldest = 0;
   for (int i = 0; i < GEMINI_MAX_RESUME_CACHE; i++)
   {
      gemini_resume_entry_t *e = &g_gemini_resume_cache[i];
      if (e->in_use && strcmp(e->session_id, session_id) == 0 &&
          gemini_principal_matches(e->principal, principal))
      {
         idx = i;
         break;
      }
      if (!e->in_use && idx < 0)
         idx = i;
      if (e->in_use && (!g_gemini_resume_cache[oldest].in_use ||
                        e->last_used_ms < g_gemini_resume_cache[oldest].last_used_ms))
         oldest = i;
   }
   if (idx < 0)
   {
      idx = oldest;
      if (g_gemini_resume_cache[idx].in_use &&
          strcmp(g_gemini_resume_cache[idx].home_dir, home_dir) != 0)
         snprintf(evicted_dir, sizeof(evicted_dir), "%s", g_gemini_resume_cache[idx].home_dir);
   }
   else if (g_gemini_resume_cache[idx].in_use &&
            strcmp(g_gemini_resume_cache[idx].home_dir, home_dir) != 0)
   {
      snprintf(evicted_dir, sizeof(evicted_dir), "%s", g_gemini_resume_cache[idx].home_dir);
   }
   gemini_resume_entry_t *dst = &g_gemini_resume_cache[idx];
   dst->in_use = 1;
   dst->last_yielded = was_yielded ? 1 : 0;
   snprintf(dst->principal, sizeof(dst->principal), "%s", principal ? principal : "");
   snprintf(dst->session_id, sizeof(dst->session_id), "%s", session_id);
   snprintf(dst->conversation_id, sizeof(dst->conversation_id), "%s", conversation_id);
   snprintf(dst->home_dir, sizeof(dst->home_dir), "%s", home_dir);
   dst->last_used_ms = now;
   pthread_mutex_unlock(&g_gemini_turn_mu);
   if (evicted_dir[0])
      gemini_rm_rf(evicted_dir);
}

void gemini_headless_clear_session(const char *principal, const char *session_id)
{
   if (!session_id || !session_id[0])
      return;
   char remove_dir[256] = "";
   pthread_mutex_lock(&g_gemini_turn_mu);
   for (int i = 0; i < GEMINI_MAX_RESUME_CACHE; i++)
   {
      gemini_resume_entry_t *e = &g_gemini_resume_cache[i];
      if (e->in_use && strcmp(e->session_id, session_id) == 0 &&
          gemini_principal_matches(e->principal, principal))
      {
         snprintf(remove_dir, sizeof(remove_dir), "%s", e->home_dir);
         e->in_use = 0;
         break;
      }
   }
   pthread_mutex_unlock(&g_gemini_turn_mu);
   if (remove_dir[0])
      gemini_rm_rf(remove_dir);
}

int gemini_headless_request_yield(const char *principal, const char *session_id,
                                  const char *new_prompt)
{
   if (!session_id || !session_id[0])
      return 0;
   uint64_t now = gemini_mono_ms();
   int has_prompt = (new_prompt && new_prompt[0]);
   uint64_t new_hash = has_prompt ? gemini_fnv1a(new_prompt) : 0;
   int signalled = 0;
   pthread_mutex_lock(&g_gemini_turn_mu);
   for (int i = 0; i < GEMINI_MAX_ACTIVE_TURNS; i++)
   {
      gemini_active_turn_t *t = &g_gemini_active_turns[i];
      if (!t->in_use)
         continue;
      if (strcmp(t->session_id, session_id) != 0 ||
          !gemini_principal_matches(t->principal, principal))
         continue;
      if (has_prompt && t->prompt_hash != 0 && new_hash == t->prompt_hash)
         continue;
      if (!has_prompt && now - t->started_ms < GEMINI_YIELD_SELF_GRACE_MS)
         continue;
      atomic_store(&t->yield_requested, 1);
      signalled = 1;
   }
   pthread_mutex_unlock(&g_gemini_turn_mu);
   return signalled;
}

int gemini_headless_on_recall_request(const char *principal, const char *header_sid,
                                      const char *body, char *resp, int cap, int *handled_out)
{
   if (handled_out)
      *handled_out = 0;
   if (!body || !body[0])
      return 0;
   cJSON *j = cJSON_Parse(body);
   if (!cJSON_IsObject(j))
   {
      cJSON_Delete(j);
      return 0;
   }
   int is_submit = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "user_prompt_submit"));
   int yield_only = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "yield_only"));
   if (!is_submit && !yield_only)
   {
      cJSON_Delete(j);
      return 0;
   }
   const char *sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "session_id"));
   if (!sid || !sid[0])
      sid = header_sid;
   const char *hint = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "task_hint"));
   if (!hint || !hint[0])
      hint = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "prompt"));
   int yielded = 0;
   if (sid && gemini_safe_session_id(sid))
      yielded = gemini_headless_request_yield(principal, sid, (hint && hint[0]) ? hint : NULL);
   cJSON_Delete(j);
   if (yield_only && handled_out)
   {
      *handled_out = 1;
      if (resp && cap > 0)
         snprintf(resp, (size_t)cap, "{\"ok\":true,\"yielded\":%s}", yielded ? "true" : "false");
      return 200;
   }
   return 0;
}

static int gemini_append_text(gemini_headless_state_t *st, const char *text)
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
         if (gemini_append_text(st, delta) != 0)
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
         if (gemini_append_text(st, content) != 0)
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
                  if (gemini_append_text(st, btext) != 0)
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
         if (final_text && final_text[0] && gemini_append_text(st, final_text) != 0)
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
                      gemini_append_text(st, btext) != 0)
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

static void gemini_scrub_file(const char *path)
{
   if (!path || !path[0])
      return;
   int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
   if (fd >= 0)
   {
      struct stat st;
      if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0)
      {
         char zeroes[4096] = {0};
         off_t rem = st.st_size;
         while (rem > 0)
         {
            size_t chunk = rem > (off_t)sizeof(zeroes) ? sizeof(zeroes) : (size_t)rem;
            ssize_t w = write(fd, zeroes, chunk);
            if (w <= 0)
               break;
            rem -= w;
         }
         (void)ftruncate(fd, 0);
      }
      close(fd);
   }
   unlink(path);
}

static int gemini_write_secret_file(const char *path, const char *secret, size_t n)
{
   int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
   if (fd < 0)
      return -1;
   size_t off = 0;
   while (off < n)
   {
      ssize_t w = write(fd, secret + off, n - off);
      if (w <= 0)
      {
         close(fd);
         gemini_scrub_file(path);
         return -1;
      }
      off += (size_t)w;
   }
   close(fd);
   return 0;
}

static int gemini_materialize_oauth(const char *home_dir, char *cred_path, size_t cred_cap,
                                    char *legacy_path, size_t legacy_cap, char *err, size_t errlen)
{
   cred_path[0] = '\0';
   legacy_path[0] = '\0';
   char dir[512];
   snprintf(dir, sizeof(dir), "%s/.gemini/antigravity-cli", home_dir);
   if (platform_mkdir_p(dir, 0700) != 0 && access(dir, F_OK) != 0)
   {
      snprintf(err, errlen, "could not create ephemeral .gemini/antigravity-cli directory");
      return -1;
   }
   chmod(dir, 0700);
   const size_t secret_cap = 65536;
   char *secret = calloc(1, secret_cap);
   if (!secret)
   {
      snprintf(err, errlen, "out of memory preparing ephemeral agy OAuth credentials");
      return -1;
   }
   if (!vault_service_get_server_principal ||
       vault_service_get_server_principal("gemini", "oauth", secret, secret_cap) != VAULT_OK ||
       !secret[0])
   {
      explicit_bzero(secret, secret_cap);
      free(secret);
      snprintf(err, errlen,
               "gemini-oauth credential not found in Vault (run `aimee model setup gemini-oauth`)");
      return -1;
   }
   /* Write both `antigravity-oauth-token-unified` (agy >= 1.5) and legacy
    * `antigravity-oauth-token` so either CLI version authenticates cleanly. */
   snprintf(cred_path, cred_cap, "%s/antigravity-oauth-token-unified", dir);
   snprintf(legacy_path, legacy_cap, "%s/antigravity-oauth-token", dir);
   size_t n = strlen(secret);
   int rc_unified = gemini_write_secret_file(cred_path, secret, n);
   int rc_legacy = (rc_unified == 0) ? gemini_write_secret_file(legacy_path, secret, n) : -1;
   explicit_bzero(secret, secret_cap);
   free(secret);
   if (rc_unified != 0 || rc_legacy != 0)
   {
      gemini_scrub_file(cred_path);
      gemini_scrub_file(legacy_path);
      cred_path[0] = '\0';
      legacy_path[0] = '\0';
      snprintf(err, errlen, "could not write ephemeral agy OAuth credentials");
      return -1;
   }
   return 0;
}

static void gemini_resolve_exe(const agent_t *ag, char *out, size_t cap)
{
   const char *cmd = (ag && ag->cli_cmd[0]) ? ag->cli_cmd : "agy";
   /* Migrate legacy saved `gemini` cli_cmd to `agy` transparently. */
   if (strcmp(cmd, "gemini") == 0)
      cmd = "agy";
   if (strchr(cmd, '/'))
   {
      snprintf(out, cap, "%s", cmd);
      return;
   }
   const char *aimee_home = getenv("AIMEE_HOME");
   if (aimee_home && aimee_home[0])
   {
      snprintf(out, cap, "%s/.local/bin/%s", aimee_home, cmd);
      if (access(out, X_OK) == 0)
         return;
   }
   const char *proc_home = getenv("HOME");
   if (proc_home && proc_home[0])
   {
      snprintf(out, cap, "%s/.local/bin/%s", proc_home, cmd);
      if (access(out, X_OK) == 0)
         return;
   }
   snprintf(out, cap, "/usr/local/bin/%s", cmd);
   if (access(out, X_OK) == 0)
      return;
   if (aimee_home && aimee_home[0])
   {
      snprintf(out, cap, "%s/.npm-global/bin/%s", aimee_home, cmd);
      if (access(out, X_OK) == 0)
         return;
   }
   snprintf(out, cap, "%s", cmd);
}

static int gemini_buf_append(char **buf, size_t *len, size_t *cap, const char *text)
{
   if (!text || !text[0])
      return 0;
   size_t tlen = strlen(text);
   size_t sep = (*len > 0) ? 2 : 0;
   if (*len + sep + tlen + 1 > *cap)
   {
      size_t ncap = *cap ? *cap * 2 : 4096;
      while (ncap < *len + sep + tlen + 1)
         ncap *= 2;
      char *tmp = realloc(*buf, ncap);
      if (!tmp)
         return -1;
      *buf = tmp;
      *cap = ncap;
   }
   if (sep)
   {
      (*buf)[(*len)++] = '\n';
      (*buf)[(*len)++] = '\n';
   }
   memcpy(*buf + *len, text, tlen);
   *len += tlen;
   (*buf)[*len] = '\0';
   return 0;
}

static char *gemini_collect_blocks_bounded(const aimee_block_t *blocks, int n_blocks,
                                           size_t cap_bytes, int keep_tail)
{
   char *raw = NULL;
   size_t len = 0, cap = 0;
   for (int j = 0; j < n_blocks; j++)
   {
      if (blocks[j].type == AIMEE_BLK_TEXT && blocks[j].text && blocks[j].text[0])
      {
         if (gemini_buf_append(&raw, &len, &cap, blocks[j].text) != 0)
         {
            free(raw);
            return NULL;
         }
      }
   }
   if (!raw || cap_bytes == 0 || len <= cap_bytes)
      return raw;
   static const char marker[] = "\n...[truncated]...\n";
   size_t mlen = sizeof(marker) - 1;
   if (cap_bytes <= mlen + 16u)
   {
      raw[cap_bytes] = '\0';
      return raw;
   }
   char *out = malloc(cap_bytes + 1);
   if (!out)
      return raw;
   if (keep_tail)
   {
      size_t take = cap_bytes - mlen;
      memcpy(out, marker, mlen);
      memcpy(out + mlen, raw + (len - take), take);
      out[cap_bytes] = '\0';
   }
   else
   {
      size_t head = (cap_bytes - mlen) / 2;
      size_t tail = cap_bytes - mlen - head;
      memcpy(out, raw, head);
      memcpy(out + head, marker, mlen);
      memcpy(out + head + mlen, raw + (len - tail), tail);
      out[cap_bytes] = '\0';
   }
   free(raw);
   return out;
}

char *gemini_headless_format_prompt(const aimee_request_t *req, int no_tools)
{
   if (!req)
      return NULL;
   char *sys_txt =
       gemini_collect_blocks_bounded(req->system, req->n_system, GEMINI_PROMPT_SYSTEM_CAP, 0);
   size_t sys_len = sys_txt ? strlen(sys_txt) : 0;

   /* Reserve the trailing user message run verbatim so agy's ~192 KiB stdin
    * truncation cliff can never chop off the active prompt or compaction task. */
   int first_tail = req->n_messages;
   for (int i = req->n_messages - 1; i >= 0; i--)
   {
      if (!req->messages[i].role || strcmp(req->messages[i].role, "user") != 0)
         break;
      first_tail = i;
   }
   char *final_txt = NULL;
   size_t final_len = 0, final_cap = 0;
   for (int i = first_tail; i < req->n_messages; i++)
   {
      char *part = gemini_collect_blocks_bounded(req->messages[i].blocks, req->messages[i].n_blocks,
                                                 GEMINI_PROMPT_FINAL_CAP, 1);
      if (part && part[0])
      {
         (void)gemini_buf_append(&final_txt, &final_len, &final_cap, part);
      }
      free(part);
   }
   if (final_txt && final_len > GEMINI_PROMPT_FINAL_CAP)
   {
      size_t cut = final_len - GEMINI_PROMPT_FINAL_CAP;
      memmove(final_txt, final_txt + cut, GEMINI_PROMPT_FINAL_CAP + 1);
      final_len = GEMINI_PROMPT_FINAL_CAP;
   }

   size_t overhead = 512u;
   size_t hist_budget = 0;
   if (GEMINI_PROMPT_MAX_BYTES > sys_len + final_len + overhead)
      hist_budget = GEMINI_PROMPT_MAX_BYTES - sys_len - final_len - overhead;

   char **kept = (first_tail > 0) ? calloc((size_t)first_tail, sizeof(char *)) : NULL;
   int omitted = 0;
   size_t hist_used = 0;
   if (kept)
   {
      for (int i = first_tail - 1; i >= 0; i--)
      {
         char *m = gemini_collect_blocks_bounded(req->messages[i].blocks, req->messages[i].n_blocks,
                                                 GEMINI_PROMPT_HISTORY_MSG_CAP, 0);
         if (!m || !m[0])
         {
            free(m);
            continue;
         }
         size_t mlen = strlen(m);
         if (hist_used + mlen + 2u > hist_budget)
         {
            free(m);
            omitted++;
            continue;
         }
         kept[i] = m;
         hist_used += mlen + 2u;
      }
   }

   char *buf = NULL;
   size_t len = 0, cap = 0;
   if (sys_txt && sys_txt[0])
      (void)gemini_buf_append(&buf, &len, &cap, sys_txt);
   if (omitted > 0)
   {
      char note[128];
      snprintf(note, sizeof(note),
               "[... %d earlier messages omitted to stay within agy input budget ...]", omitted);
      (void)gemini_buf_append(&buf, &len, &cap, note);
   }
   if (kept)
   {
      for (int i = 0; i < first_tail; i++)
      {
         if (kept[i])
         {
            (void)gemini_buf_append(&buf, &len, &cap, kept[i]);
            free(kept[i]);
         }
      }
      free(kept);
   }
   if (final_txt && final_txt[0])
   {
      if (no_tools && first_tail > 0)
         (void)gemini_buf_append(
             &buf, &len, &cap,
             "=== FINAL INSTRUCTION (RESPOND DIRECTLY IN PLAIN TEXT ONLY, DO NOT CALL TOOLS) ===");
      (void)gemini_buf_append(&buf, &len, &cap, final_txt);
   }
   free(sys_txt);
   free(final_txt);
   return buf;
}

static int gemini_buf_append_slice(char **buf, size_t *len, size_t *cap, const char *text,
                                   size_t tlen, const char *sep)
{
   if (!text || tlen == 0)
      return 0;
   size_t slen = (*len > 0 && sep) ? strlen(sep) : 0;
   if (*len + slen + tlen + 1 > *cap)
   {
      size_t ncap = *cap ? *cap * 2 : 4096;
      while (ncap < *len + slen + tlen + 1)
         ncap *= 2;
      char *tmp = realloc(*buf, ncap);
      if (!tmp)
         return -1;
      *buf = tmp;
      *cap = ncap;
   }
   if (slen > 0)
   {
      memcpy(*buf + *len, sep, slen);
      *len += slen;
   }
   memcpy(*buf + *len, text, tlen);
   *len += tlen;
   (*buf)[*len] = '\0';
   return 0;
}

/* OpenCode wraps compacted history + newly queued user prompts inside
 * `<conversation-checkpoint> ... <recent-context>User: ...</recent-context>
 * </conversation-checkpoint>` with the preamble "Treat it as historical context,
 * not as new instructions." Extract all trailing unanswered `User:` entries
 * after the last `Assistant:` entry inside `<recent-context>`, plus any trailing
 * non-whitespace text after `</conversation-checkpoint>`. Caller frees. */
static char *gemini_extract_checkpoint_user_tail(const char *src, int *has_trailing_after_out)
{
   if (has_trailing_after_out)
      *has_trailing_after_out = 0;
   if (!src)
      return NULL;
   static const char cp_open[] = "<conversation-checkpoint>";
   static const char cp_close[] = "</conversation-checkpoint>";
   static const char rc_open[] = "<recent-context>";
   static const char rc_close[] = "</recent-context>";

   const char *cp_start = strstr(src, cp_open);
   if (!cp_start)
      return NULL;
   const char *cp_end = strstr(cp_start + sizeof(cp_open) - 1, cp_close);
   if (!cp_end)
      return NULL;
   const char *after_cp = cp_end + sizeof(cp_close) - 1;
   while (*after_cp == ' ' || *after_cp == '\t' || *after_cp == '\r' || *after_cp == '\n')
      after_cp++;
   if (has_trailing_after_out && *after_cp)
      *has_trailing_after_out = 1;

   const char *rc_start = strstr(cp_start + sizeof(cp_open) - 1, rc_open);
   if (!rc_start || rc_start >= cp_end)
      return NULL;
   rc_start += sizeof(rc_open) - 1;
   const char *rc_end = strstr(rc_start, rc_close);
   if (!rc_end || rc_end > cp_end)
      return NULL;

   char *tail = NULL;
   size_t tlen = 0, tcap = 0;
   int in_user = 0;
   const char *p = rc_start;
   while (p < rc_end)
   {
      const char *nl = memchr(p, '\n', (size_t)(rc_end - p));
      const char *line_end = nl ? nl : rc_end;
      size_t llen = (size_t)(line_end - p);
      while (llen > 0 && p[llen - 1] == '\r')
         llen--;

      if (llen >= 10 && strncmp(p, "Assistant:", 10) == 0)
      {
         in_user = 0;
         tlen = 0;
         if (tail)
            tail[0] = '\0';
      }
      else if (llen >= 5 && strncmp(p, "User:", 5) == 0)
      {
         in_user = 1;
         const char *val = p + 5;
         size_t vlen = llen - 5;
         if (vlen > 0 && (*val == ' ' || *val == '\t'))
         {
            val++;
            vlen--;
         }
         while (tlen > 0 && (tail[tlen - 1] == '\n' || tail[tlen - 1] == '\r' ||
                             tail[tlen - 1] == ' ' || tail[tlen - 1] == '\t'))
            tail[--tlen] = '\0';
         if (vlen > 0)
         {
            if (gemini_buf_append_slice(&tail, &tlen, &tcap, val, vlen, "\n\n") != 0)
            {
               free(tail);
               return NULL;
            }
         }
      }
      else if (in_user)
      {
         if (llen == 0)
         {
            if (tlen > 0 && gemini_buf_append_slice(&tail, &tlen, &tcap, "\n", 1, NULL) != 0)
            {
               free(tail);
               return NULL;
            }
         }
         else if (gemini_buf_append_slice(&tail, &tlen, &tcap, p, llen, "\n") != 0)
         {
            free(tail);
            return NULL;
         }
      }
      p = nl ? (nl + 1) : rc_end;
   }

   while (tlen > 0 && (tail[tlen - 1] == '\n' || tail[tlen - 1] == '\r' || tail[tlen - 1] == ' ' ||
                       tail[tlen - 1] == '\t'))
      tail[--tlen] = '\0';

   if (*after_cp)
   {
      if (gemini_buf_append(&tail, &tlen, &tcap, after_cp) != 0)
      {
         free(tail);
         return NULL;
      }
   }

   if (!tail || !tail[0])
   {
      free(tail);
      return NULL;
   }
   return tail;
}

static char *gemini_latest_user_prompt(const aimee_request_t *req)
{
   if (!req || req->n_messages <= 0)
      return NULL;
   /* Collect the entire trailing run of consecutive `user` messages after the
    * last non-`user` (e.g. `assistant`) message in chronological order. Walking
    * backward past an `assistant` message would re-send an older turn's prompt
    * (e.g. on a tool_result-only follow-up), while stopping at only the final
    * `user` message drops queued user prompts followed by synthetic reminders. */
   int first_tail = req->n_messages;
   for (int i = req->n_messages - 1; i >= 0; i--)
   {
      const aimee_message_t *m = &req->messages[i];
      if (!m->role || strcmp(m->role, "user") != 0)
         break;
      first_tail = i;
   }
   if (first_tail >= req->n_messages)
      return NULL;

   char *buf = NULL;
   size_t len = 0, cap = 0;
   for (int i = first_tail; i < req->n_messages; i++)
   {
      const aimee_message_t *m = &req->messages[i];
      for (int j = 0; j < m->n_blocks; j++)
      {
         if (m->blocks[j].type == AIMEE_BLK_TEXT && m->blocks[j].text && m->blocks[j].text[0])
         {
            if (gemini_buf_append(&buf, &len, &cap, m->blocks[j].text) != 0)
            {
               free(buf);
               return NULL;
            }
         }
      }
   }
   if (buf && buf[0])
      return buf;
   free(buf);
   buf = NULL;
   len = cap = 0;

   /* Trailing user message(s) contain only tool results (e.g. after a client
    * tool call or completion gate). Summarize the tool results rather than
    * walking backward past the last assistant turn. */
   int saw_tool_result = 0;
   for (int i = first_tail; i < req->n_messages && len < 16384u; i++)
   {
      const aimee_message_t *m = &req->messages[i];
      for (int j = 0; j < m->n_blocks && len < 16384u; j++)
      {
         const aimee_block_t *b = &m->blocks[j];
         if (b->type != AIMEE_BLK_TOOL_RESULT)
            continue;
         saw_tool_result = 1;
         char *rendered = NULL;
         const char *txt = NULL;
         if (cJSON_IsString(b->tool_result))
            txt = b->tool_result->valuestring;
         else if (b->tool_result)
         {
            rendered = cJSON_PrintUnformatted(b->tool_result);
            txt = rendered;
         }
         if (txt && txt[0])
         {
            size_t tlen = strlen(txt);
            if (tlen > 4096u)
               tlen = 4096u;
            if (gemini_buf_append_slice(&buf, &len, &cap, txt, tlen, "\n\n") != 0)
            {
               free(rendered);
               free(buf);
               return NULL;
            }
         }
         free(rendered);
      }
   }
   if (buf && buf[0])
      return buf;
   free(buf);
   if (saw_tool_result)
      return strdup("Tool results received. Continue.");
   return NULL;
}

static void gemini_drain_pipe_chunk(int fd, gemini_headless_state_t *st,
                                    const provider_cli_cfg_t *cfg, char **lbuf, size_t *llen,
                                    size_t *lcap, char *err_hint, size_t err_hint_cap, int *bound,
                                    int *eof_out)
{
   char chunk[4096];
   ssize_t n = read(fd, chunk, sizeof(chunk));
   if (n < 0)
   {
      if (errno != EAGAIN && errno != EINTR && eof_out)
         *eof_out = 1;
      return;
   }
   if (n == 0)
   {
      if (eof_out)
         *eof_out = 1;
      return;
   }
   if (*llen + (size_t)n + 1 > *lcap)
   {
      size_t ncap = *lcap ? *lcap * 2 : 8192;
      while (ncap < *llen + (size_t)n + 1)
         ncap *= 2;
      char *tmp = realloc(*lbuf, ncap);
      if (!tmp)
         return;
      *lbuf = tmp;
      *lcap = ncap;
   }
   memcpy(*lbuf + *llen, chunk, (size_t)n);
   *llen += (size_t)n;
   (*lbuf)[*llen] = '\0';

   char *start = *lbuf;
   char *nl;
   while ((nl = strchr(start, '\n')) != NULL)
   {
      *nl = '\0';
      if (gemini_headless_parse_line(start, st) != 0)
      {
         const char *s = start;
         while (*s == ' ' || *s == '\t' || *s == '\r')
            s++;
         if (*s)
            snprintf(err_hint, err_hint_cap, "%s", s);
      }
      if (!*bound && st->session_id[0] && cfg->bind_session)
      {
         *bound = 1;
         (void)cfg->bind_session(st->session_id, cfg->bind_context);
      }
      start = nl + 1;
   }
   size_t leftover = *llen - (size_t)(start - *lbuf);
   if (leftover > 0 && start != *lbuf)
      memmove(*lbuf, start, leftover);
   *llen = leftover;
   if (*lbuf)
      (*lbuf)[*llen] = '\0';
}

int gemini_headless_run(const provider_cli_cfg_t *cfg, agent_result_t *out)
{
   return gemini_headless_run_stream(cfg, NULL, out);
}

static int gemini_headless_run_attempt(
    const provider_cli_cfg_t *cfg, const gemini_headless_stream_cb_t *stream, const char *prompt,
    const char *principal, const char *session_id, uint64_t prompt_hash, const char *resume_id,
    const char *reuse_home, int prev_yielded, int no_tools, int *yielded_out, agent_result_t *out)
{
   if (yielded_out)
      *yielded_out = 0;
   memset(out, 0, sizeof(*out));

   char tmp_home[256] = "";
   char cred_path[512] = "";
   char legacy_cred_path[512] = "";
   int own_home = 0;
   int persistent_home = 0;
   if (cfg->home && cfg->home[0])
      snprintf(tmp_home, sizeof(tmp_home), "%s", cfg->home);
   else if (reuse_home && reuse_home[0] && access(reuse_home, F_OK) == 0)
   {
      snprintf(tmp_home, sizeof(tmp_home), "%s", reuse_home);
      persistent_home = 1;
   }
   else
   {
      const char *rt = getenv("AIMEE_RUNTIME_DIR");
      snprintf(tmp_home, sizeof(tmp_home), "%s/%s-XXXXXX", (rt && rt[0] == '/') ? rt : "/tmp",
               (session_id && session_id[0]) ? "gemini-sess" : "gemini-turn");
      if (!mkdtemp(tmp_home))
      {
         snprintf(out->error, sizeof(out->error), "could not create ephemeral agy home");
         return -1;
      }
      chmod(tmp_home, 0700);
      own_home = 1;
      persistent_home = (session_id && session_id[0]) ? 1 : 0;
   }

   int is_oauth = strcmp(cfg->agent->auth_type, "gemini-oauth") == 0;
   if (is_oauth &&
       gemini_materialize_oauth(tmp_home, cred_path, sizeof(cred_path), legacy_cred_path,
                                sizeof(legacy_cred_path), out->error, sizeof(out->error)) != 0)
   {
      if (own_home)
         gemini_rm_rf(tmp_home);
      return -1;
   }

   /* When the caller has an active local-host reverse channel (X-Aimee-Runner)
    * AND tools are enabled (n_tools > 0), spin up a per-turn loopback MCP bridge
    * so agy forwards workspace commands/file ops to the user's local machine.
    * Tool-less turns (e.g. OpenCode compaction/summarization with tools: [])
    * MUST NOT receive the host MCP bridge or tool instructions. */
   gemini_host_bridge_t host_bridge = {0};
   char mcp_cfg_path[512] = "";
   char *bridged_prompt = NULL;
   const char *runner_ch = request_context_runner_channel ? request_context_runner_channel() : "";
   if (no_tools)
   {
      static const char text_only_note[] =
          "[Text-Only Mode] Do NOT call any tools, shell commands, file readers/writers, "
          "web searches, or background timers. Reply immediately in plain text only, "
          "strictly following the final instruction at the end of this prompt.\n\n";
      size_t need = sizeof(text_only_note) + strlen(prompt);
      bridged_prompt = malloc(need);
      if (bridged_prompt)
      {
         snprintf(bridged_prompt, need, "%s%s", text_only_note, prompt);
         prompt = bridged_prompt;
      }
   }
   else if (runner_ch && runner_ch[0] && gemini_host_bridge_start &&
            gemini_host_bridge_write_mcp_config &&
            gemini_host_bridge_start(runner_ch, &host_bridge) == 0)
   {
      if (gemini_host_bridge_write_mcp_config(&host_bridge, tmp_home, mcp_cfg_path,
                                              sizeof(mcp_cfg_path)) == 0)
      {
         static const char host_note[] =
             "[Aimee Host Bridge] You are executing inside a remote server container. "
             "The user's local machine and workspace files are NOT on this container's "
             "filesystem. To run shell commands (including git, aimee, builds, tests) or "
             "read/write/list files in the user's repository, ALWAYS use the `host` MCP "
             "tools (`host_exec`, `host_read_file`, `host_write_file`, `host_list_dir`) "
             "instead of local container tools. During multi-step tasks, write a brief "
             "1-sentence progress update to the user between major milestones (e.g. after "
             "inspecting code, applying edits, running tests, or opening/merging a PR) "
             "so they can follow your progress.\n\n";
         size_t need = sizeof(host_note) + strlen(prompt);
         bridged_prompt = malloc(need);
         if (bridged_prompt)
         {
            snprintf(bridged_prompt, need, "%s%s", host_note, prompt);
            prompt = bridged_prompt;
         }
      }
      else if (gemini_host_bridge_stop)
         gemini_host_bridge_stop(&host_bridge);
   }

   const char *effective_resume_hint =
       (resume_id && resume_id[0]) ? resume_id
                                   : (cfg->resume_id && cfg->resume_id[0] ? cfg->resume_id : NULL);
   if (effective_resume_hint && prev_yielded)
   {
      static const char yield_note[] =
          "[Aimee Turn Interrupt] Your previous turn was paused to deliver this new message "
          "from the user. Ignore any server-restart notice and respond directly to the user's "
          "new message below first:\n\n";
      size_t need = sizeof(yield_note) + strlen(prompt);
      char *with_yield = malloc(need);
      if (with_yield)
      {
         snprintf(with_yield, need, "%s%s", yield_note, prompt);
         free(bridged_prompt);
         bridged_prompt = with_yield;
         prompt = bridged_prompt;
      }
   }

   char exe[512];
   gemini_resolve_exe(cfg->agent, exe, sizeof(exe));

   /* Pass the prompt via an unlinked temp fd on stdin (`--input-format text`)
    * rather than `-p <prompt>` on argv: Linux enforces MAX_ARG_STRLEN (128 KiB)
    * per argv element, so long sessions fail execvp() with E2BIG (exit 127).
    * Using an unlinked regular file avoids both E2BIG and pipe-buffer deadlock. */
   const char *pdir = own_home ? tmp_home : getenv("TMPDIR");
   if (!pdir || !pdir[0])
      pdir = "/tmp";
   char prompt_path[576];
   snprintf(prompt_path, sizeof(prompt_path), "%s/agy-prompt.XXXXXX", pdir);
   int prompt_fd = mkstemp(prompt_path);
   if (prompt_fd >= 0)
      unlink(prompt_path);
   if (prompt_fd < 0)
   {
      if (host_bridge.active && gemini_host_bridge_stop)
         gemini_host_bridge_stop(&host_bridge);
      gemini_scrub_file(mcp_cfg_path);
      free(bridged_prompt);
      gemini_scrub_file(cred_path);
      gemini_scrub_file(legacy_cred_path);
      if (own_home)
         gemini_rm_rf(tmp_home);
      snprintf(out->error, sizeof(out->error), "failed to stage prompt input");
      return -1;
   }
   {
      size_t plen = strlen(prompt);
      size_t off = 0;
      while (off < plen)
      {
         ssize_t w = write(prompt_fd, prompt + off, plen - off);
         if (w < 0)
         {
            if (errno == EINTR)
               continue;
            close(prompt_fd);
            prompt_fd = -1;
            break;
         }
         off += (size_t)w;
      }
      if (prompt_fd < 0 || lseek(prompt_fd, 0, SEEK_SET) != 0)
      {
         if (prompt_fd >= 0)
            close(prompt_fd);
         if (host_bridge.active && gemini_host_bridge_stop)
            gemini_host_bridge_stop(&host_bridge);
         gemini_scrub_file(mcp_cfg_path);
         free(bridged_prompt);
         gemini_scrub_file(cred_path);
         gemini_scrub_file(legacy_cred_path);
         if (own_home)
            gemini_rm_rf(tmp_home);
         snprintf(out->error, sizeof(out->error), "failed to write prompt input");
         return -1;
      }
   }

   const char *argv[16];
   int ai = 0;
   argv[ai++] = exe;
   argv[ai++] = "--input-format";
   argv[ai++] = "text";
   argv[ai++] = "--output-format";
   argv[ai++] = "stream-json";
   argv[ai++] = "--dangerously-skip-permissions";
   argv[ai++] = "--disable-slash-commands";
   if (cfg->agent->model[0] && strcmp(cfg->agent->model, "default") != 0)
   {
      argv[ai++] = "--model";
      argv[ai++] = cfg->agent->model;
   }
   const char *effective_resume =
       (resume_id && resume_id[0]) ? resume_id
                                   : (cfg->resume_id && cfg->resume_id[0] ? cfg->resume_id : NULL);
   if (effective_resume)
   {
      argv[ai++] = "--resume";
      argv[ai++] = effective_resume;
   }
   argv[ai] = NULL;

   int pipefd[2];
   if (pipe(pipefd) != 0)
   {
      close(prompt_fd);
      if (host_bridge.active && gemini_host_bridge_stop)
         gemini_host_bridge_stop(&host_bridge);
      gemini_scrub_file(mcp_cfg_path);
      free(bridged_prompt);
      gemini_scrub_file(cred_path);
      gemini_scrub_file(legacy_cred_path);
      if (own_home)
         gemini_rm_rf(tmp_home);
      snprintf(out->error, sizeof(out->error), "pipe failed");
      return -1;
   }

   pid_t pid = fork();
   if (pid < 0)
   {
      close(prompt_fd);
      if (host_bridge.active && gemini_host_bridge_stop)
         gemini_host_bridge_stop(&host_bridge);
      gemini_scrub_file(mcp_cfg_path);
      free(bridged_prompt);
      close(pipefd[0]);
      close(pipefd[1]);
      gemini_scrub_file(cred_path);
      gemini_scrub_file(legacy_cred_path);
      if (own_home)
         gemini_rm_rf(tmp_home);
      snprintf(out->error, sizeof(out->error), "fork failed");
      return -1;
   }

   if (pid == 0)
   {
      close(pipefd[0]);
      dup2(pipefd[1], STDOUT_FILENO);
      dup2(pipefd[1], STDERR_FILENO);
      dup2(prompt_fd, STDIN_FILENO);
      close(prompt_fd);
      close(pipefd[1]);
      if (cfg->cwd && cfg->cwd[0])
         (void)chdir(cfg->cwd);
      setenv("HOME", tmp_home, 1);
      setenv("DBUS_SESSION_BUS_ADDRESS", "", 1);
      setenv("NO_BROWSER", "true", 1);
      setenv("NO_COLOR", "1", 1);
      setenv("CI", "1", 1);
      if (!is_oauth && cfg->agent->api_key[0])
         setenv("GEMINI_API_KEY", cfg->agent->api_key, 1);
      execvp(exe, (char *const *)argv);
      _exit(127);
   }

   close(prompt_fd);
   close(pipefd[1]);
   int flags = fcntl(pipefd[0], F_GETFL, 0);
   if (flags >= 0)
      fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);

   gemini_active_turn_t *active_slot = gemini_turn_register(principal, session_id, prompt_hash);

   /* `agy` runs an entire multi-step agentic loop inside a single turn, so
    * treat the per-agent timeout as an *inactivity* deadline (reset whenever
    * stdout produces progress) bounded by a generous turn ceiling.
    * Keep small explicit test timeouts (< 60s) verbatim. */
   int idle_timeout_ms =
       cfg->agent->timeout_ms > 0 ? cfg->agent->timeout_ms : GEMINI_DEFAULT_TIMEOUT_MS;
   if (idle_timeout_ms >= 60000 && idle_timeout_ms < GEMINI_DEFAULT_TIMEOUT_MS)
      idle_timeout_ms = GEMINI_DEFAULT_TIMEOUT_MS;
   uint64_t max_turn_ms = (uint64_t)GEMINI_MAX_TURN_TIMEOUT_MS;
   if (no_tools)
   {
      if (idle_timeout_ms > GEMINI_NO_TOOLS_TIMEOUT_MS)
         idle_timeout_ms = GEMINI_NO_TOOLS_TIMEOUT_MS;
      max_turn_ms = (uint64_t)GEMINI_NO_TOOLS_TIMEOUT_MS;
   }
   else if ((uint64_t)idle_timeout_ms > max_turn_ms)
      max_turn_ms = (uint64_t)idle_timeout_ms;
   uint64_t start_ms = gemini_mono_ms();
   uint64_t max_deadline = start_ms + max_turn_ms;
   uint64_t deadline = start_ms + (uint64_t)idle_timeout_ms;
   if (deadline > max_deadline)
      deadline = max_deadline;

   gemini_headless_state_t st = {0};
   if (stream)
   {
      st.on_text = stream->on_text;
      st.on_thinking = stream->on_thinking;
      st.on_tool = stream->on_tool;
      st.stream_ctx = stream->ctx;
      /* Interactive host-bridged turns on Chat Completions (which has no
       * provider-executed tool wire type) stream concise tool progress via
       * on_text; frontends that wire on_tool (/v1/responses, /v1/messages)
       * project structured server-tool events directly. */
      st.emit_progress_text = (host_bridge.active && !stream->on_tool) ? 1 : 0;
   }
   uint64_t last_keepalive = gemini_mono_ms();
   char err_hint[512] = "";
   char *lbuf = NULL;
   size_t llen = 0, lcap = 0;
   int timed_out = 0;
   int disconnected = 0;
   int yielded = 0;
   int bound = 0;
   int eof = 0;

   for (;;)
   {
      uint64_t now = gemini_mono_ms();
      if (server_http_sse_client_disconnected && server_http_sse_client_disconnected())
      {
         kill(pid, SIGTERM);
         uint64_t term_end = now + GEMINI_YIELD_TERM_WAIT_MS;
         while (!eof && gemini_mono_ms() < term_end)
         {
            struct pollfd tpfd = {.fd = pipefd[0], .events = POLLIN};
            if (poll(&tpfd, 1, 50) > 0)
               gemini_drain_pipe_chunk(pipefd[0], &st, cfg, &lbuf, &llen, &lcap, err_hint,
                                       sizeof(err_hint), &bound, &eof);
         }
         if (!eof)
            kill(pid, SIGKILL);
         disconnected = 1;
         break;
      }
      if (active_slot && atomic_load(&active_slot->yield_requested))
      {
         /* Wait briefly for any in-flight host tool call to complete cleanly
          * before signalling agy to yield. */
         uint64_t wait_end = now + GEMINI_YIELD_BRIDGE_WAIT_MS;
         while (!eof && host_bridge.active && atomic_load(&host_bridge.in_flight) > 0 &&
                gemini_mono_ms() < wait_end)
         {
            struct pollfd bpfd = {.fd = pipefd[0], .events = POLLIN};
            if (poll(&bpfd, 1, 50) > 0)
               gemini_drain_pipe_chunk(pipefd[0], &st, cfg, &lbuf, &llen, &lcap, err_hint,
                                       sizeof(err_hint), &bound, &eof);
         }
         kill(pid, SIGTERM);
         uint64_t term_end = gemini_mono_ms() + GEMINI_YIELD_TERM_WAIT_MS;
         while (!eof && gemini_mono_ms() < term_end)
         {
            struct pollfd tpfd = {.fd = pipefd[0], .events = POLLIN};
            if (poll(&tpfd, 1, 50) > 0)
               gemini_drain_pipe_chunk(pipefd[0], &st, cfg, &lbuf, &llen, &lcap, err_hint,
                                       sizeof(err_hint), &bound, &eof);
         }
         if (!eof)
            kill(pid, SIGKILL);
         yielded = 1;
         break;
      }
      if (now >= deadline)
      {
         timed_out = 1;
         kill(pid, SIGKILL);
         break;
      }
      if (stream && stream->on_keepalive && now - last_keepalive >= 5000u)
      {
         stream->on_keepalive(stream->ctx);
         last_keepalive = now;
      }
      int rem = (int)(deadline - now);
      if (rem > 200)
         rem = 200;
      struct pollfd pfd = {.fd = pipefd[0], .events = POLLIN};
      int pr = poll(&pfd, 1, rem);
      if (pr < 0 && errno == EINTR)
         continue;
      if (pr <= 0)
         continue;
      gemini_drain_pipe_chunk(pipefd[0], &st, cfg, &lbuf, &llen, &lcap, err_hint, sizeof(err_hint),
                              &bound, &eof);
      if (eof)
         break;
      {
         uint64_t next_idle = gemini_mono_ms() + (uint64_t)idle_timeout_ms;
         deadline = next_idle < max_deadline ? next_idle : max_deadline;
      }
   }
   gemini_turn_unregister(active_slot);

   if (llen > 0 && lbuf)
   {
      if (gemini_headless_parse_line(lbuf, &st) != 0)
      {
         const char *s = lbuf;
         while (*s == ' ' || *s == '\t' || *s == '\r')
            s++;
         if (*s)
            snprintf(err_hint, sizeof(err_hint), "%s", s);
      }
   }
   free(lbuf);
   close(pipefd[0]);

   free(bridged_prompt);
   int wstatus = 0;
   while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR)
      ;

   if (host_bridge.active && gemini_host_bridge_stop)
      gemini_host_bridge_stop(&host_bridge);
   gemini_scrub_file(mcp_cfg_path);
   gemini_scrub_file(cred_path);
   gemini_scrub_file(legacy_cred_path);

   const char *saved_conv = st.session_id[0] ? st.session_id : effective_resume;
   int keep_home = (!disconnected && !no_tools && persistent_home && session_id && session_id[0] &&
                    saved_conv && saved_conv[0]);
   if (keep_home)
   {
      gemini_resume_store(principal, session_id, saved_conv, tmp_home, yielded);
   }
   else if (own_home)
   {
      gemini_rm_rf(tmp_home);
   }

   if (disconnected)
   {
      snprintf(out->error, sizeof(out->error), "client disconnected");
      LOG_INFO("gemini_headless",
               "stopped agy on client disconnect (model=%s elapsed=%ds tool_calls=%d)",
               cfg->agent->model, (int)((gemini_mono_ms() - start_ms) / 1000u), st.tool_calls);
      gemini_headless_state_free(&st);
      return -1;
   }

   out->prompt_tokens = st.prompt_tokens;
   out->completion_tokens = st.completion_tokens;
   out->cache_read_tokens = st.cached_tokens;
   out->tool_calls = st.tool_calls;
   if (yielded_out)
      *yielded_out = yielded;

   if (yielded)
   {
      if (!st.response || !st.response[0])
         (void)gemini_append_text(&st, "[Paused to ingest your message.]");
      out->canonical_response.role = strdup("assistant");
      out->canonical_response.model = strdup(st.model[0] ? st.model : cfg->agent->model);
      out->canonical_response.stop_reason = AIMEE_STOP_END_TURN;
      out->canonical_response.usage_in = st.prompt_tokens;
      out->canonical_response.usage_out = st.completion_tokens;
      out->canonical_response.usage_cache_read = st.cached_tokens;
      if (st.response && st.response[0])
      {
         aimee_block_t *blk = calloc(1, sizeof(*blk));
         if (blk)
         {
            blk->type = AIMEE_BLK_TEXT;
            blk->text = st.response;
            st.response = NULL;
            out->canonical_response.content = blk;
            out->canonical_response.n_content = 1;
         }
      }
      out->turns = 1;
      out->success = 1;
      gemini_headless_state_free(&st);
      return 0;
   }

   /* If agy already streamed real response text before hitting the turn time
    * ceiling, finish the turn cleanly (end_turn) rather than emitting a
    * mid-stream server_error that triggers error-backoff retries. */
   if (timed_out && (!st.response || !st.response[0]))
   {
      int elapsed_s = (int)((gemini_mono_ms() - start_ms) / 1000u);
      snprintf(out->error, sizeof(out->error), "agy CLI timed out after %ds", elapsed_s);
      LOG_WARN("gemini_headless",
               "agy timed out without text (model=%s elapsed=%ds tool_calls=%d saw_result=%d)",
               cfg->agent->model, elapsed_s, st.tool_calls, st.saw_result);
      gemini_headless_state_free(&st);
      return -1;
   }
   int exit_ok = WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0;
   if ((!exit_ok || (st.saw_result && !st.result_ok)) && (!st.response || !st.response[0]))
   {
      if (st.error[0])
         snprintf(out->error, sizeof(out->error), "%s", st.error);
      else if (WIFEXITED(wstatus) && err_hint[0])
         snprintf(out->error, sizeof(out->error), "agy CLI exited with status %d: %s",
                  WEXITSTATUS(wstatus), err_hint);
      else if (WIFEXITED(wstatus))
         snprintf(out->error, sizeof(out->error), "agy CLI exited with status %d",
                  WEXITSTATUS(wstatus));
      else
         snprintf(out->error, sizeof(out->error), "agy CLI exited with error");
      LOG_WARN("gemini_headless",
               "agy failed without text (model=%s elapsed=%ds exit_ok=%d saw_result=%d "
               "result_ok=%d tool_calls=%d): %s",
               cfg->agent->model, (int)((gemini_mono_ms() - start_ms) / 1000u), exit_ok,
               st.saw_result, st.result_ok, st.tool_calls, out->error);
      gemini_headless_state_free(&st);
      return -1;
   }
   /* Canonical IR requires at least one non-empty authored text block on an
    * end_turn response. If agy exited cleanly (e.g. after completing tool calls
    * or streaming thinking) without emitting final text, synthesize a minimal
    * completion note so persistence and OpenAI SSE finish_reason succeed. */
   if (!st.response || !st.response[0])
   {
      LOG_WARN("gemini_headless",
               "agy exited cleanly without final text (model=%s elapsed=%ds tool_calls=%d "
               "saw_result=%d); synthesizing completion text",
               cfg->agent->model, (int)((gemini_mono_ms() - start_ms) / 1000u), st.tool_calls,
               st.saw_result);
      const char *fallback = st.tool_calls > 0 ? "[Completed tool actions.]" : "[Completed.]";
      (void)gemini_append_text(&st, fallback);
   }
   out->canonical_response.role = strdup("assistant");
   out->canonical_response.model = strdup(st.model[0] ? st.model : cfg->agent->model);
   out->canonical_response.stop_reason = AIMEE_STOP_END_TURN;
   out->canonical_response.usage_in = st.prompt_tokens;
   out->canonical_response.usage_out = st.completion_tokens;
   out->canonical_response.usage_cache_read = st.cached_tokens;
   if (st.response && st.response[0])
   {
      aimee_block_t *blk = calloc(1, sizeof(*blk));
      if (blk)
      {
         blk->type = AIMEE_BLK_TEXT;
         blk->text = st.response;
         st.response = NULL;
         out->canonical_response.content = blk;
         out->canonical_response.n_content = 1;
      }
   }
   out->turns = 1;
   out->success = 1;
   gemini_headless_state_free(&st);
   return 0;
}

static void gemini_clear_canonical_response(aimee_response_t *r)
{
   if (!r)
      return;
   free(r->role);
   free(r->model);
   for (int i = 0; i < r->n_content; i++)
      free(r->content[i].text);
   free(r->content);
   memset(r, 0, sizeof(*r));
}

static int gemini_text_has_ci(const char *hay, const char *needle)
{
   if (!hay || !needle || !needle[0])
      return 0;
   size_t nlen = strlen(needle);
   for (const char *p = hay; *p; p++)
      if (strncasecmp(p, needle, nlen) == 0)
         return 1;
   return 0;
}

static int gemini_is_text_only_summary(const aimee_request_t *req, const char *session_id,
                                       const char *final_user)
{
   if (!req || req->n_tools > 0)
      return 0;
   if (!session_id || !session_id[0])
      return 1;
   if (final_user && (gemini_text_has_ci(final_user, "continuing our conversation") ||
                      gemini_text_has_ci(final_user, "summarize our conversation") ||
                      gemini_text_has_ci(final_user, "summarize the conversation") ||
                      gemini_text_has_ci(final_user, "compact this conversation") ||
                      gemini_text_has_ci(final_user, "conversation summary")))
      return 1;
   return 0;
}

int gemini_headless_run_stream(const provider_cli_cfg_t *cfg,
                               const gemini_headless_stream_cb_t *stream, agent_result_t *out)
{
   if (!out)
      return -1;
   memset(out, 0, sizeof(*out));
   int no_tools_req = (cfg && cfg->canonical_request && cfg->canonical_request->n_tools == 0);
   char *raw_latest = cfg ? gemini_latest_user_prompt(cfg->canonical_request) : NULL;
   char *latest_user = raw_latest ? gemini_strip_session_tags(raw_latest, NULL, 0) : NULL;
   free(raw_latest);

   /* Determine session_id before choosing text-only summary mode so tool-less
    * requests without a session (OpenCode compaction/title) never touch the
    * resume cache, while named test/chat sessions still resume cleanly. */
   char *raw_prompt =
       cfg ? gemini_headless_format_prompt(cfg->canonical_request, no_tools_req) : NULL;
   const char *src_prompt =
       (raw_prompt && raw_prompt[0]) ? raw_prompt : (cfg ? cfg->user_prompt : NULL);
   if (!cfg || !cfg->agent || !src_prompt || !src_prompt[0])
   {
      free(latest_user);
      free(raw_prompt);
      snprintf(out->error, sizeof(out->error), "gemini headless call missing agent or prompt");
      return -1;
   }

   char session_id[128] = "";
   char *clean_prompt = gemini_strip_session_tags(src_prompt, session_id, sizeof(session_id));
   free(raw_prompt);
   if (!clean_prompt || !clean_prompt[0])
   {
      free(latest_user);
      free(clean_prompt);
      snprintf(out->error, sizeof(out->error), "gemini headless call missing prompt");
      return -1;
   }
   if (!session_id[0] && server_http_identity_session_hdr)
   {
      const char *hdr_sid = server_http_identity_session_hdr();
      if (hdr_sid && gemini_safe_session_id(hdr_sid))
         snprintf(session_id, sizeof(session_id), "%s", hdr_sid);
   }
   const char *principal = server_http_identity_principal ? server_http_identity_principal() : "";
   int text_only = gemini_is_text_only_summary(cfg->canonical_request, session_id, latest_user);

   /* If OpenCode compacted right before this turn, unwrap the active user
    * prompt(s) from `<conversation-checkpoint>...<recent-context>` so:
    * 1) resumed `agy` turns receive the user's actual message directly (not the
    *    12 KB "Treat it as historical context, not as new instructions" wrapper),
    * 2) `prompt_hash` matches the raw user prompt from `user-prompt-submit`, and
    * 3) fresh `agy` turns explicitly surface the active user message after the
    *    historical checkpoint so Gemini never treats it as passive history. */
   char *unwrapped_latest = NULL;
   if (latest_user && latest_user[0])
   {
      int has_after = 0;
      unwrapped_latest = gemini_extract_checkpoint_user_tail(latest_user, &has_after);
   }
   const char *resume_prompt =
       (unwrapped_latest && unwrapped_latest[0]) ? unwrapped_latest : latest_user;

   char *fresh_prompt_buf = NULL;
   if (clean_prompt && strstr(clean_prompt, "<conversation-checkpoint>"))
   {
      int has_after = 0;
      char *cp_user = gemini_extract_checkpoint_user_tail(clean_prompt, &has_after);
      if (cp_user && cp_user[0] && !has_after)
      {
         static const char active_hdr[] =
             "\n\n[Active User Message]\nRespond directly to this latest message from the user "
             "(do not treat it as passive historical context):\n\n";
         size_t need = strlen(clean_prompt) + sizeof(active_hdr) + strlen(cp_user);
         fresh_prompt_buf = malloc(need);
         if (fresh_prompt_buf)
            snprintf(fresh_prompt_buf, need, "%s%s%s", clean_prompt, active_hdr, cp_user);
      }
      free(cp_user);
   }
   const char *fresh_prompt = fresh_prompt_buf ? fresh_prompt_buf : clean_prompt;

   uint64_t prompt_hash =
       gemini_fnv1a((resume_prompt && resume_prompt[0]) ? resume_prompt : clean_prompt);

   char cached_conv[128] = "";
   char cached_home[256] = "";
   int prev_yielded = 0;
   int have_resume = !text_only && (!cfg->resume_id || !cfg->resume_id[0]) && session_id[0] &&
                     gemini_resume_lookup(principal, session_id, cached_conv, sizeof(cached_conv),
                                          cached_home, sizeof(cached_home), &prev_yielded);

   int yielded = 0;
   int rc = 0;
   if (have_resume && resume_prompt && resume_prompt[0])
   {
      rc = gemini_headless_run_attempt(cfg, stream, resume_prompt, principal, session_id,
                                       prompt_hash, cached_conv, cached_home, prev_yielded,
                                       text_only, &yielded, out);
      if (rc != 0 && !yielded && out->canonical_response.n_content == 0)
      {
         /* Cached conversation could not be resumed; evict and fall back cleanly
          * to a fresh full-transcript turn. */
         gemini_headless_clear_session(principal, session_id);
         gemini_clear_canonical_response(&out->canonical_response);
         rc = gemini_headless_run_attempt(cfg, stream, fresh_prompt, principal, session_id,
                                          prompt_hash, NULL, NULL, 0, text_only, &yielded, out);
      }
   }
   else
   {
      rc = gemini_headless_run_attempt(cfg, stream, fresh_prompt, principal,
                                       text_only ? "" : session_id, prompt_hash, NULL, NULL, 0,
                                       text_only, &yielded, out);
   }

   free(fresh_prompt_buf);
   free(unwrapped_latest);
   free(latest_user);
   free(clean_prompt);
   return rc;
}
