/* provider_cli_headless_common.c: shared lifecycle, session-table, prompt,
 * and subprocess poll primitives for headless provider CLI runners. */
#include "provider_cli_headless_common.h"

#include "lib/hash_fnv1a.h"
#include "mono_time.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PROVIDER_CLI_MAX_TABLES 8

static pthread_mutex_t g_tables_mu = PTHREAD_MUTEX_INITIALIZER;
static provider_cli_session_table_t *g_tables[PROVIDER_CLI_MAX_TABLES];
static int g_table_count = 0;

uint64_t provider_cli_prompt_hash(const char *s)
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

int provider_cli_safe_session_id(const char *sid)
{
   if (!sid || !sid[0])
      return 0;
   size_t n = strlen(sid);
   if (n > 120)
      return 0;
   for (size_t i = 0; i < n; i++)
   {
      unsigned char c = (unsigned char)sid[i];
      if (!isalnum(c) && c != '-' && c != '_' && c != '.')
         return 0;
   }
   return 1;
}

void provider_cli_rm_rf(const char *path)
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
            provider_cli_rm_rf(child);
      }
      closedir(d);
   }
   rmdir(path);
}

void provider_cli_scrub_file(const char *path)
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

int provider_cli_write_secret_file(const char *path, const char *secret, size_t n)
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
         provider_cli_scrub_file(path);
         return -1;
      }
      off += (size_t)w;
   }
   close(fd);
   return 0;
}

void provider_cli_resolve_exe(const agent_t *ag, const char *default_cmd, const char *legacy_alias,
                              int check_npm_global, char *out, size_t cap)
{
   const char *cmd = (ag && ag->cli_cmd[0]) ? ag->cli_cmd : default_cmd;
   if (legacy_alias && legacy_alias[0] && strcmp(cmd, legacy_alias) == 0)
      cmd = default_cmd;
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
   if (check_npm_global && aimee_home && aimee_home[0])
   {
      snprintf(out, cap, "%s/.npm-global/bin/%s", aimee_home, cmd);
      if (access(out, X_OK) == 0)
         return;
   }
   snprintf(out, cap, "%s", cmd);
}

int provider_cli_make_ephemeral_home(const char *cfg_home, const char *reuse_home,
                                     const char *session_id, const char *sess_prefix,
                                     const char *turn_prefix, char *home_out, size_t home_cap,
                                     int *own_home_out, int *persistent_home_out)
{
   if (own_home_out)
      *own_home_out = 0;
   if (persistent_home_out)
      *persistent_home_out = 0;
   if (cfg_home && cfg_home[0])
   {
      snprintf(home_out, home_cap, "%s", cfg_home);
      return 0;
   }
   if (reuse_home && reuse_home[0] && access(reuse_home, F_OK) == 0)
   {
      snprintf(home_out, home_cap, "%s", reuse_home);
      if (persistent_home_out)
         *persistent_home_out = 1;
      return 0;
   }
   const char *rt = getenv("AIMEE_RUNTIME_DIR");
   const char *base = (rt && rt[0] == '/') ? rt : getenv("TMPDIR");
   if (!base || base[0] != '/')
      base = "/tmp";
   snprintf(home_out, home_cap, "%s/%s-XXXXXX", base,
            (session_id && session_id[0]) ? sess_prefix : turn_prefix);
   if (!mkdtemp(home_out))
   {
      home_out[0] = '\0';
      return -1;
   }
   chmod(home_out, 0700);
   if (own_home_out)
      *own_home_out = 1;
   if (persistent_home_out)
      *persistent_home_out = (session_id && session_id[0]) ? 1 : 0;
   return 0;
}

int provider_cli_buf_append_slice(char **buf, size_t *len, size_t *cap, const char *text,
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
   if (slen)
   {
      memcpy(*buf + *len, sep, slen);
      *len += slen;
   }
   memcpy(*buf + *len, text, tlen);
   *len += tlen;
   (*buf)[*len] = '\0';
   return 0;
}

int provider_cli_buf_append(char **buf, size_t *len, size_t *cap, const char *text)
{
   if (!text || !text[0])
      return 0;
   return provider_cli_buf_append_slice(buf, len, cap, text, strlen(text), "\n\n");
}

char *provider_cli_strip_session_tags(const char *src, char *sid_out, size_t sid_cap)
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
      if (provider_cli_safe_session_id(candidate))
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

char *provider_cli_latest_user_prompt(const aimee_request_t *req)
{
   if (!req || req->n_messages <= 0)
      return NULL;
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
            if (provider_cli_buf_append(&buf, &len, &cap, m->blocks[j].text) != 0)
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
            if (provider_cli_buf_append_slice(&buf, &len, &cap, txt, tlen, "\n\n") != 0)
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

static int principal_matches(const char *a, const char *b)
{
   if (!a || !a[0] || !b || !b[0])
      return 1;
   return strcmp(a, b) == 0;
}

void provider_cli_session_table_register(provider_cli_session_table_t *tbl)
{
   if (!tbl)
      return;
   pthread_mutex_lock(&g_tables_mu);
   if (!tbl->registered && g_table_count < PROVIDER_CLI_MAX_TABLES)
   {
      g_tables[g_table_count++] = tbl;
      tbl->registered = 1;
   }
   pthread_mutex_unlock(&g_tables_mu);
}

provider_cli_active_turn_t *provider_cli_turn_register(provider_cli_session_table_t *tbl,
                                                       const char *principal,
                                                       const char *session_id, uint64_t prompt_hash)
{
   if (!tbl || !session_id || !session_id[0])
      return NULL;
   provider_cli_session_table_register(tbl);
   provider_cli_active_turn_t *slot = NULL;
   pthread_mutex_lock(&tbl->mu);
   for (int i = 0; i < PROVIDER_CLI_MAX_ACTIVE_TURNS; i++)
   {
      if (!tbl->active_turns[i].in_use)
      {
         slot = &tbl->active_turns[i];
         memset(slot, 0, sizeof(*slot));
         slot->in_use = 1;
         snprintf(slot->principal, sizeof(slot->principal), "%s", principal ? principal : "");
         snprintf(slot->session_id, sizeof(slot->session_id), "%s", session_id);
         slot->prompt_hash = prompt_hash;
         slot->started_ms = aimee_monotonic_ms();
         atomic_init(&slot->yield_requested, 0);
         break;
      }
   }
   pthread_mutex_unlock(&tbl->mu);
   return slot;
}

void provider_cli_turn_unregister(provider_cli_session_table_t *tbl,
                                  provider_cli_active_turn_t *slot)
{
   if (!tbl || !slot)
      return;
   pthread_mutex_lock(&tbl->mu);
   slot->in_use = 0;
   atomic_store(&slot->yield_requested, 0);
   pthread_mutex_unlock(&tbl->mu);
}

int provider_cli_resume_lookup(provider_cli_session_table_t *tbl, const char *principal,
                               const char *session_id, char *remote_out, size_t remote_cap,
                               char *home_out, size_t home_cap, int *was_yielded_out)
{
   if (was_yielded_out)
      *was_yielded_out = 0;
   if (!tbl || !session_id || !session_id[0])
      return 0;
   int cap = tbl->resume_cap > PROVIDER_CLI_MAX_RESUME_CACHE ? PROVIDER_CLI_MAX_RESUME_CACHE
                                                             : tbl->resume_cap;
   int found = 0;
   uint64_t now = aimee_monotonic_ms();
   char stale_dir[256] = "";
   pthread_mutex_lock(&tbl->mu);
   for (int i = 0; i < cap; i++)
   {
      provider_cli_resume_entry_t *e = &tbl->resume_cache[i];
      if (!e->in_use)
         continue;
      if (strcmp(e->session_id, session_id) == 0 && principal_matches(e->principal, principal))
      {
         if (now - e->last_used_ms > tbl->resume_ttl_ms || !e->home_dir[0] ||
             access(e->home_dir, F_OK) != 0)
         {
            snprintf(stale_dir, sizeof(stale_dir), "%s", e->home_dir);
            e->in_use = 0;
         }
         else
         {
            e->last_used_ms = now;
            if (remote_out && remote_cap > 0)
               snprintf(remote_out, remote_cap, "%s", e->remote_id);
            if (home_out && home_cap > 0)
               snprintf(home_out, home_cap, "%s", e->home_dir);
            if (was_yielded_out)
               *was_yielded_out = e->last_yielded;
            found = 1;
         }
         break;
      }
   }
   pthread_mutex_unlock(&tbl->mu);
   if (stale_dir[0])
      provider_cli_rm_rf(stale_dir);
   return found;
}

void provider_cli_resume_store(provider_cli_session_table_t *tbl, const char *principal,
                               const char *session_id, const char *remote_id, const char *home_dir,
                               int was_yielded)
{
   if (!tbl || !session_id || !session_id[0] || !remote_id || !remote_id[0] || !home_dir ||
       !home_dir[0])
      return;
   provider_cli_session_table_register(tbl);
   int cap = tbl->resume_cap > PROVIDER_CLI_MAX_RESUME_CACHE ? PROVIDER_CLI_MAX_RESUME_CACHE
                                                             : tbl->resume_cap;
   uint64_t now = aimee_monotonic_ms();
   char evicted_dir[256] = "";
   pthread_mutex_lock(&tbl->mu);
   int idx = -1;
   int oldest = 0;
   for (int i = 0; i < cap; i++)
   {
      provider_cli_resume_entry_t *e = &tbl->resume_cache[i];
      if (e->in_use && strcmp(e->session_id, session_id) == 0 &&
          principal_matches(e->principal, principal))
      {
         idx = i;
         break;
      }
      if (!e->in_use && idx < 0)
         idx = i;
      if (e->in_use && (!tbl->resume_cache[oldest].in_use ||
                        e->last_used_ms < tbl->resume_cache[oldest].last_used_ms))
         oldest = i;
   }
   if (idx < 0)
   {
      idx = oldest;
      if (tbl->resume_cache[idx].in_use && strcmp(tbl->resume_cache[idx].home_dir, home_dir) != 0)
         snprintf(evicted_dir, sizeof(evicted_dir), "%s", tbl->resume_cache[idx].home_dir);
   }
   else if (tbl->resume_cache[idx].in_use && strcmp(tbl->resume_cache[idx].home_dir, home_dir) != 0)
   {
      snprintf(evicted_dir, sizeof(evicted_dir), "%s", tbl->resume_cache[idx].home_dir);
   }
   provider_cli_resume_entry_t *dst = &tbl->resume_cache[idx];
   dst->in_use = 1;
   dst->last_yielded = was_yielded ? 1 : 0;
   snprintf(dst->principal, sizeof(dst->principal), "%s", principal ? principal : "");
   snprintf(dst->session_id, sizeof(dst->session_id), "%s", session_id);
   snprintf(dst->remote_id, sizeof(dst->remote_id), "%s", remote_id);
   snprintf(dst->home_dir, sizeof(dst->home_dir), "%s", home_dir);
   dst->last_used_ms = now;
   pthread_mutex_unlock(&tbl->mu);
   if (evicted_dir[0])
      provider_cli_rm_rf(evicted_dir);
}

void provider_cli_table_clear_session(provider_cli_session_table_t *tbl, const char *principal,
                                      const char *session_id)
{
   if (!tbl || !session_id || !session_id[0])
      return;
   int cap = tbl->resume_cap > PROVIDER_CLI_MAX_RESUME_CACHE ? PROVIDER_CLI_MAX_RESUME_CACHE
                                                             : tbl->resume_cap;
   char remove_dir[256] = "";
   pthread_mutex_lock(&tbl->mu);
   for (int i = 0; i < cap; i++)
   {
      provider_cli_resume_entry_t *e = &tbl->resume_cache[i];
      if (e->in_use && strcmp(e->session_id, session_id) == 0 &&
          principal_matches(e->principal, principal))
      {
         snprintf(remove_dir, sizeof(remove_dir), "%s", e->home_dir);
         e->in_use = 0;
         break;
      }
   }
   pthread_mutex_unlock(&tbl->mu);
   if (remove_dir[0])
      provider_cli_rm_rf(remove_dir);
}

int provider_cli_table_request_yield(provider_cli_session_table_t *tbl, const char *principal,
                                     const char *session_id, const char *new_prompt)
{
   if (!tbl || !session_id || !session_id[0])
      return 0;
   uint64_t now = aimee_monotonic_ms();
   int has_prompt = (new_prompt && new_prompt[0]);
   uint64_t new_hash = has_prompt ? provider_cli_prompt_hash(new_prompt) : 0;
   int signalled = 0;
   pthread_mutex_lock(&tbl->mu);
   for (int i = 0; i < PROVIDER_CLI_MAX_ACTIVE_TURNS; i++)
   {
      provider_cli_active_turn_t *t = &tbl->active_turns[i];
      if (!t->in_use)
         continue;
      if (strcmp(t->session_id, session_id) != 0 || !principal_matches(t->principal, principal))
         continue;
      if (has_prompt && t->prompt_hash != 0 && new_hash == t->prompt_hash)
         continue;
      if (!has_prompt && now - t->started_ms < tbl->yield_self_grace_ms)
         continue;
      atomic_store(&t->yield_requested, 1);
      signalled = 1;
   }
   pthread_mutex_unlock(&tbl->mu);
   return signalled;
}

void provider_cli_all_tables_clear_session(const char *principal, const char *session_id)
{
   provider_cli_session_table_t *snap[PROVIDER_CLI_MAX_TABLES];
   int n = 0;
   pthread_mutex_lock(&g_tables_mu);
   n = g_table_count;
   for (int i = 0; i < n; i++)
      snap[i] = g_tables[i];
   pthread_mutex_unlock(&g_tables_mu);
   for (int i = 0; i < n; i++)
      provider_cli_table_clear_session(snap[i], principal, session_id);
}

int provider_cli_all_tables_request_yield(const char *principal, const char *session_id,
                                          const char *new_prompt)
{
   provider_cli_session_table_t *snap[PROVIDER_CLI_MAX_TABLES];
   int n = 0;
   pthread_mutex_lock(&g_tables_mu);
   n = g_table_count;
   for (int i = 0; i < n; i++)
      snap[i] = g_tables[i];
   pthread_mutex_unlock(&g_tables_mu);
   int yielded = 0;
   for (int i = 0; i < n; i++)
      if (provider_cli_table_request_yield(snap[i], principal, session_id, new_prompt))
         yielded = 1;
   return yielded;
}

static void drain_pipe_chunk(provider_cli_poll_ctx_t *p, char **lbuf, size_t *llen, size_t *lcap,
                             int *bound, int *eof_out)
{
   char chunk[4096];
   ssize_t n = read(p->fd, chunk, sizeof(chunk));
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
      if (p->parse_line(start, p->state) != 0)
      {
         const char *s = start;
         while (*s == ' ' || *s == '\t' || *s == '\r')
            s++;
         if (*s && p->err_hint && p->err_hint_cap > 0)
            snprintf(p->err_hint, p->err_hint_cap, "%s", s);
      }
      if (!*bound && p->state_session_id && p->state_session_id[0] && p->cfg &&
          p->cfg->bind_session)
      {
         *bound = 1;
         (void)p->cfg->bind_session(p->state_session_id, p->cfg->bind_context);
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

void provider_cli_poll_subprocess(provider_cli_poll_ctx_t *p)
{
   if (!p)
      return;
   uint64_t last_keepalive = aimee_monotonic_ms();
   char *lbuf = NULL;
   size_t llen = 0, lcap = 0;
   int bound = 0;
   int eof = 0;

   for (;;)
   {
      uint64_t now = aimee_monotonic_ms();
      if (p->client_disconnected && p->client_disconnected())
      {
         kill(p->pid, SIGTERM);
         uint64_t term_end = now + p->yield_term_wait_ms;
         while (!eof && aimee_monotonic_ms() < term_end)
         {
            struct pollfd tpfd = {.fd = p->fd, .events = POLLIN};
            if (poll(&tpfd, 1, 50) > 0)
               drain_pipe_chunk(p, &lbuf, &llen, &lcap, &bound, &eof);
         }
         if (!eof)
            kill(p->pid, SIGKILL);
         p->disconnected = 1;
         break;
      }
      if (p->active_slot && atomic_load(&p->active_slot->yield_requested))
      {
         uint64_t wait_end = now + p->yield_bridge_wait_ms;
         while (!eof && p->host_bridge && p->host_bridge->active &&
                atomic_load(&p->host_bridge->in_flight) > 0 && aimee_monotonic_ms() < wait_end)
         {
            struct pollfd bpfd = {.fd = p->fd, .events = POLLIN};
            if (poll(&bpfd, 1, 50) > 0)
               drain_pipe_chunk(p, &lbuf, &llen, &lcap, &bound, &eof);
         }
         kill(p->pid, SIGTERM);
         uint64_t term_end = aimee_monotonic_ms() + p->yield_term_wait_ms;
         while (!eof && aimee_monotonic_ms() < term_end)
         {
            struct pollfd tpfd = {.fd = p->fd, .events = POLLIN};
            if (poll(&tpfd, 1, 50) > 0)
               drain_pipe_chunk(p, &lbuf, &llen, &lcap, &bound, &eof);
         }
         if (!eof)
            kill(p->pid, SIGKILL);
         p->yielded = 1;
         break;
      }
      if (now >= p->deadline)
      {
         p->timed_out = 1;
         kill(p->pid, SIGKILL);
         break;
      }
      if (p->stream && p->stream->on_keepalive && now - last_keepalive >= 5000u)
      {
         p->stream->on_keepalive(p->stream->ctx);
         last_keepalive = now;
      }
      int rem = (int)(p->deadline - now);
      if (rem > 200)
         rem = 200;
      struct pollfd pfd = {.fd = p->fd, .events = POLLIN};
      int pr = poll(&pfd, 1, rem);
      if (pr < 0 && errno == EINTR)
         continue;
      if (pr <= 0)
         continue;
      drain_pipe_chunk(p, &lbuf, &llen, &lcap, &bound, &eof);
      if (eof)
         break;
      {
         uint64_t next_idle = aimee_monotonic_ms() + (uint64_t)p->idle_timeout_ms;
         p->deadline = next_idle < p->max_deadline ? next_idle : p->max_deadline;
      }
   }

   if (llen > 0 && lbuf)
   {
      if (p->parse_line(lbuf, p->state) != 0)
      {
         const char *s = lbuf;
         while (*s == ' ' || *s == '\t' || *s == '\r')
            s++;
         if (*s && p->err_hint && p->err_hint_cap > 0)
            snprintf(p->err_hint, p->err_hint_cap, "%s", s);
      }
   }
   free(lbuf);
}

void provider_cli_clear_canonical_response(aimee_response_t *r)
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

void provider_cli_finalize_canonical_response(agent_result_t *out, const char *model,
                                              int prompt_tokens, int completion_tokens,
                                              int cached_tokens, char **response_ptr)
{
   out->canonical_response.role = strdup("assistant");
   out->canonical_response.model = strdup(model ? model : "");
   out->canonical_response.stop_reason = AIMEE_STOP_END_TURN;
   out->canonical_response.usage_in = prompt_tokens;
   out->canonical_response.usage_out = completion_tokens;
   out->canonical_response.usage_cache_read = cached_tokens;
   if (response_ptr && *response_ptr && (*response_ptr)[0])
   {
      aimee_block_t *blk = calloc(1, sizeof(*blk));
      if (blk)
      {
         blk->type = AIMEE_BLK_TEXT;
         blk->text = *response_ptr;
         *response_ptr = NULL;
         out->canonical_response.content = blk;
         out->canonical_response.n_content = 1;
      }
   }
   out->turns = 1;
   out->success = 1;
}

int provider_cli_append_response_text(char **buf, size_t *len, size_t *cap, size_t max_bytes,
                                      int newline_sep, const char *text,
                                      void (*on_text)(const char *, void *), void *stream_ctx,
                                      int *progress_text_emitted)
{
   if (!buf || !len || !cap || !text || !text[0])
      return 0;
   size_t add = strlen(text);
   if (add > max_bytes || *len > max_bytes - add)
      return -1;
   size_t sep = (newline_sep && *len > 0 && (*buf)[*len - 1] != '\n') ? 1u : 0u;
   size_t need = *len + sep + add + 1u;
   if (need > *cap)
   {
      size_t ncap = *cap ? *cap : 4096u;
      while (ncap < need)
         ncap *= 2u;
      if (ncap > max_bytes + 1u)
         ncap = max_bytes + 1u;
      char *tmp = realloc(*buf, ncap);
      if (!tmp)
         return -1;
      *buf = tmp;
      *cap = ncap;
   }
   if (sep)
      (*buf)[(*len)++] = '\n';
   memcpy(*buf + *len, text, add);
   *len += add;
   (*buf)[*len] = '\0';
   if (on_text)
   {
      int emit_nl = (progress_text_emitted && *progress_text_emitted) || sep;
      if (emit_nl)
      {
         on_text("\n", stream_ctx);
         if (progress_text_emitted)
            *progress_text_emitted = 0;
      }
      on_text(text, stream_ctx);
   }
   return 0;
}

int provider_cli_json_int(const cJSON *obj, const char *key)
{
   const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
   return cJSON_IsNumber(v) ? (int)v->valuedouble : 0;
}
