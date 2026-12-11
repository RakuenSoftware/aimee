/* gemini_headless.c: `gemini -p` print-mode lifecycle and stream-json parser.
 *
 * Mirrors claude_headless.c for `@google/gemini-cli`: runs `gemini -p <prompt>
 * --output-format stream-json` argv-only (no shell), materializes Vault-sealed
 * OAuth credentials into a per-turn 0700 runtime HOME when auth_type is
 * "gemini-oauth", scrubs and removes the credentials on exit, and parses JSONL
 * events (`init`, `message`, `tool_use`, `tool_result`, `error`, `result`) into
 * `agent_result_t`. */
#include "gemini_headless.h"

#include "aimee.h"
#include "cJSON.h"
#include "log.h"
#include "platform_path.h"
#include "vault_service.h"

/* Non-server unit tests link gemini_headless.o without vault_service.o. */
extern vault_status_t vault_service_get_server_principal(const char *agent, const char *cred,
                                                         char *out, size_t out_len)
    __attribute__((weak));

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define GEMINI_DEFAULT_TIMEOUT_MS 300000
#define GEMINI_MAX_RESPONSE_BYTES (4u * 1024u * 1024u)

static uint64_t gemini_mono_ms(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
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
   const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "type"));
   if (!type)
   {
      cJSON_Delete(ev);
      return 0;
   }
   if (strcmp(type, "init") == 0)
   {
      st->saw_init = 1;
      const char *sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "session_id"));
      const char *model = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "model"));
      if (sid && sid[0])
         snprintf(st->session_id, sizeof(st->session_id), "%s", sid);
      if (model && model[0])
         snprintf(st->model, sizeof(st->model), "%s", model);
   }
   else if (strcmp(type, "message") == 0)
   {
      const char *role = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "role"));
      const char *content = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "content"));
      if (role && strcmp(role, "assistant") == 0 && content && content[0])
      {
         if (gemini_append_text(st, content) != 0)
         {
            cJSON_Delete(ev);
            return -1;
         }
      }
   }
   else if (strcmp(type, "tool_use") == 0)
      st->tool_calls++;
   else if (strcmp(type, "error") == 0)
   {
      const char *msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "message"));
      if (!msg)
      {
         const cJSON *eo = cJSON_GetObjectItemCaseSensitive(ev, "error");
         msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(eo, "message"));
      }
      if (msg && msg[0])
         snprintf(st->error, sizeof(st->error), "%s", msg);
   }
   else if (strcmp(type, "result") == 0)
   {
      st->saw_result = 1;
      const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ev, "status"));
      st->result_ok = (!status || strcmp(status, "success") == 0) ? 1 : 0;
      if (!st->result_ok)
      {
         const cJSON *eo = cJSON_GetObjectItemCaseSensitive(ev, "error");
         const char *msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(eo, "message"));
         if (msg && msg[0])
            snprintf(st->error, sizeof(st->error), "%s", msg);
      }
      const cJSON *stats = cJSON_GetObjectItemCaseSensitive(ev, "stats");
      if (cJSON_IsObject(stats))
      {
         int in_tok = json_int_field(stats, "input_tokens");
         int out_tok = json_int_field(stats, "output_tokens");
         int cached = json_int_field(stats, "cached");
         if (in_tok > 0)
            st->prompt_tokens = in_tok;
         if (out_tok > 0)
            st->completion_tokens = out_tok;
         if (cached > 0)
            st->cached_tokens = cached;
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

static int gemini_materialize_oauth(const char *home_dir, char *cred_path, size_t cred_cap,
                                    char *settings_path, size_t settings_cap, char *err,
                                    size_t errlen)
{
   cred_path[0] = '\0';
   settings_path[0] = '\0';
   char dir[512];
   snprintf(dir, sizeof(dir), "%s/.gemini", home_dir);
   if (platform_mkdir_p(dir, 0700) != 0 && access(dir, F_OK) != 0)
   {
      snprintf(err, errlen, "could not create ephemeral .gemini directory");
      return -1;
   }
   chmod(dir, 0700);
   char secret[65536];
   memset(secret, 0, sizeof(secret));
   if (!vault_service_get_server_principal ||
       vault_service_get_server_principal("gemini", "oauth", secret, sizeof(secret)) != VAULT_OK ||
       !secret[0])
   {
      memset(secret, 0, sizeof(secret));
      snprintf(err, errlen,
               "gemini-oauth credential not found in Vault (run `aimee agent setup gemini-oauth`)");
      return -1;
   }
   snprintf(cred_path, cred_cap, "%s/oauth_creds.json", dir);
   int fd = open(cred_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
   if (fd < 0)
   {
      memset(secret, 0, sizeof(secret));
      snprintf(err, errlen, "could not write ephemeral gemini OAuth credentials");
      return -1;
   }
   size_t n = strlen(secret), off = 0;
   int ok = 1;
   while (off < n)
   {
      ssize_t w = write(fd, secret + off, n - off);
      if (w <= 0)
      {
         ok = 0;
         break;
      }
      off += (size_t)w;
   }
   close(fd);
   memset(secret, 0, sizeof(secret));
   if (!ok)
   {
      gemini_scrub_file(cred_path);
      cred_path[0] = '\0';
      snprintf(err, errlen, "short write materializing gemini OAuth credentials");
      return -1;
   }
   /* @google/gemini-cli >=0.73 requires selectedType="oauth-personal" in
    * $HOME/.gemini/settings.json for headless (-p) mode to use oauth_creds.json. */
   static const char settings_json[] =
       "{\"security\":{\"auth\":{\"selectedType\":\"oauth-personal\"}}}\n";
   snprintf(settings_path, settings_cap, "%s/settings.json", dir);
   int sfd = open(settings_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
   if (sfd < 0)
   {
      gemini_scrub_file(cred_path);
      cred_path[0] = '\0';
      settings_path[0] = '\0';
      snprintf(err, errlen, "could not write ephemeral gemini settings.json");
      return -1;
   }
   size_t sn = sizeof(settings_json) - 1, soff = 0;
   while (soff < sn)
   {
      ssize_t w = write(sfd, settings_json + soff, sn - soff);
      if (w <= 0)
      {
         ok = 0;
         break;
      }
      soff += (size_t)w;
   }
   close(sfd);
   if (!ok)
   {
      unlink(settings_path);
      settings_path[0] = '\0';
      gemini_scrub_file(cred_path);
      cred_path[0] = '\0';
      snprintf(err, errlen, "short write materializing gemini settings.json");
      return -1;
   }
   return 0;
}

static void gemini_resolve_exe(const agent_t *ag, char *out, size_t cap)
{
   const char *cmd = (ag && ag->cli_cmd[0]) ? ag->cli_cmd : "gemini";
   if (strchr(cmd, '/'))
   {
      snprintf(out, cap, "%s", cmd);
      return;
   }
   const char *home = getenv("AIMEE_HOME");
   if (home && home[0])
   {
      snprintf(out, cap, "%s/.npm-global/bin/%s", home, cmd);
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

static char *gemini_prompt_from_request(const aimee_request_t *req)
{
   if (!req)
      return NULL;
   char *buf = NULL;
   size_t len = 0, cap = 0;
   for (int i = 0; i < req->n_system; i++)
   {
      if (req->system[i].type == AIMEE_BLK_TEXT && req->system[i].text && req->system[i].text[0])
      {
         if (gemini_buf_append(&buf, &len, &cap, req->system[i].text) != 0)
         {
            free(buf);
            return NULL;
         }
      }
   }
   for (int i = 0; i < req->n_messages; i++)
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
   return buf;
}

int gemini_headless_run(const provider_cli_cfg_t *cfg, agent_result_t *out)
{
   if (!out)
      return -1;
   memset(out, 0, sizeof(*out));
   char *owned_prompt = cfg ? gemini_prompt_from_request(cfg->canonical_request) : NULL;
   const char *prompt =
       (owned_prompt && owned_prompt[0]) ? owned_prompt : (cfg ? cfg->user_prompt : NULL);
   if (!cfg || !cfg->agent || !prompt || !prompt[0])
   {
      free(owned_prompt);
      snprintf(out->error, sizeof(out->error), "gemini headless call missing agent or prompt");
      return -1;
   }

   char tmp_home[256] = "";
   char cred_path[512] = "";
   char settings_path[512] = "";
   int own_home = 0;
   if (cfg->home && cfg->home[0])
      snprintf(tmp_home, sizeof(tmp_home), "%s", cfg->home);
   else
   {
      const char *rt = getenv("AIMEE_RUNTIME_DIR");
      snprintf(tmp_home, sizeof(tmp_home), "%s/gemini-turn-XXXXXX",
               (rt && rt[0] == '/') ? rt : "/tmp");
      if (!mkdtemp(tmp_home))
      {
         free(owned_prompt);
         snprintf(out->error, sizeof(out->error), "could not create ephemeral gemini home");
         return -1;
      }
      chmod(tmp_home, 0700);
      own_home = 1;
   }

   int is_oauth = strcmp(cfg->agent->auth_type, "gemini-oauth") == 0;
   if (is_oauth &&
       gemini_materialize_oauth(tmp_home, cred_path, sizeof(cred_path), settings_path,
                                sizeof(settings_path), out->error, sizeof(out->error)) != 0)
   {
      free(owned_prompt);
      if (own_home)
         rmdir(tmp_home);
      return -1;
   }

   char exe[512];
   gemini_resolve_exe(cfg->agent, exe, sizeof(exe));

   const char *argv[16];
   int ai = 0;
   argv[ai++] = exe;
   argv[ai++] = "-p";
   argv[ai++] = prompt;
   argv[ai++] = "--output-format";
   argv[ai++] = "stream-json";
   if (cfg->agent->model[0] && strcmp(cfg->agent->model, "default") != 0)
   {
      argv[ai++] = "--model";
      argv[ai++] = cfg->agent->model;
   }
   if (cfg->resume_id && cfg->resume_id[0])
   {
      argv[ai++] = "--resume";
      argv[ai++] = cfg->resume_id;
   }
   argv[ai] = NULL;

   int pipefd[2];
   if (pipe(pipefd) != 0)
   {
      free(owned_prompt);
      if (settings_path[0])
         unlink(settings_path);
      gemini_scrub_file(cred_path);
      if (own_home)
         rmdir(tmp_home);
      snprintf(out->error, sizeof(out->error), "pipe failed");
      return -1;
   }

   pid_t pid = fork();
   if (pid < 0)
   {
      free(owned_prompt);
      close(pipefd[0]);
      close(pipefd[1]);
      if (settings_path[0])
         unlink(settings_path);
      gemini_scrub_file(cred_path);
      if (own_home)
         rmdir(tmp_home);
      snprintf(out->error, sizeof(out->error), "fork failed");
      return -1;
   }

   if (pid == 0)
   {
      close(pipefd[0]);
      dup2(pipefd[1], STDOUT_FILENO);
      dup2(pipefd[1], STDERR_FILENO);
      int devnull = open("/dev/null", O_RDWR);
      if (devnull >= 0)
      {
         dup2(devnull, STDIN_FILENO);
         close(devnull);
      }
      close(pipefd[1]);
      if (cfg->cwd && cfg->cwd[0])
         (void)chdir(cfg->cwd);
      setenv("HOME", tmp_home, 1);
      setenv("NO_BROWSER", "true", 1);
      setenv("GEMINI_CLI_TRUST_WORKSPACE", "true", 1);
      setenv("NO_COLOR", "1", 1);
      setenv("CI", "1", 1);
      if (!is_oauth && cfg->agent->api_key[0])
         setenv("GEMINI_API_KEY", cfg->agent->api_key, 1);
      execvp(exe, (char *const *)argv);
      _exit(127);
   }

   close(pipefd[1]);
   int flags = fcntl(pipefd[0], F_GETFL, 0);
   if (flags >= 0)
      fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);

   int timeout_ms = cfg->agent->timeout_ms > 0 ? cfg->agent->timeout_ms : GEMINI_DEFAULT_TIMEOUT_MS;
   uint64_t deadline = gemini_mono_ms() + (uint64_t)timeout_ms;

   gemini_headless_state_t st = {0};
   char err_hint[512] = "";
   char *lbuf = NULL;
   size_t llen = 0, lcap = 0;
   int timed_out = 0;
   int bound = 0;

   for (;;)
   {
      uint64_t now = gemini_mono_ms();
      if (now >= deadline)
      {
         timed_out = 1;
         kill(pid, SIGKILL);
         break;
      }
      int rem = (int)(deadline - now);
      if (rem > 500)
         rem = 500;
      struct pollfd pfd = {.fd = pipefd[0], .events = POLLIN};
      int pr = poll(&pfd, 1, rem);
      if (pr < 0 && errno == EINTR)
         continue;
      if (pr <= 0)
         continue;
      char chunk[4096];
      ssize_t n = read(pipefd[0], chunk, sizeof(chunk));
      if (n < 0)
      {
         if (errno == EAGAIN || errno == EINTR)
            continue;
         break;
      }
      if (n == 0)
         break;
      if (llen + (size_t)n + 1 > lcap)
      {
         size_t ncap = lcap ? lcap * 2 : 8192;
         while (ncap < llen + (size_t)n + 1)
            ncap *= 2;
         char *tmp = realloc(lbuf, ncap);
         if (!tmp)
            break;
         lbuf = tmp;
         lcap = ncap;
      }
      memcpy(lbuf + llen, chunk, (size_t)n);
      llen += (size_t)n;
      lbuf[llen] = '\0';

      char *start = lbuf;
      char *nl;
      while ((nl = strchr(start, '\n')) != NULL)
      {
         *nl = '\0';
         if (gemini_headless_parse_line(start, &st) != 0)
         {
            const char *s = start;
            while (*s == ' ' || *s == '\t' || *s == '\r')
               s++;
            if (*s)
               snprintf(err_hint, sizeof(err_hint), "%s", s);
         }
         if (!bound && st.session_id[0] && cfg->bind_session)
         {
            bound = 1;
            (void)cfg->bind_session(st.session_id, cfg->bind_context);
         }
         start = nl + 1;
      }
      size_t leftover = llen - (size_t)(start - lbuf);
      if (leftover > 0 && start != lbuf)
         memmove(lbuf, start, leftover);
      llen = leftover;
      if (lbuf)
         lbuf[llen] = '\0';
   }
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

   free(owned_prompt);
   int wstatus = 0;
   while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR)
      ;

   if (settings_path[0])
      unlink(settings_path);
   gemini_scrub_file(cred_path);
   if (own_home)
   {
      char gdir[512];
      snprintf(gdir, sizeof(gdir), "%s/.gemini", tmp_home);
      rmdir(gdir);
      rmdir(tmp_home);
   }

   out->prompt_tokens = st.prompt_tokens;
   out->completion_tokens = st.completion_tokens;
   out->cache_read_tokens = st.cached_tokens;
   out->tool_calls = st.tool_calls;

   if (timed_out)
   {
      snprintf(out->error, sizeof(out->error), "gemini CLI timed out after %ds", timeout_ms / 1000);
      gemini_headless_state_free(&st);
      return -1;
   }
   int exit_ok = WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0;
   if ((!exit_ok || (st.saw_result && !st.result_ok)) && (!st.response || !st.response[0]))
   {
      if (st.error[0])
         snprintf(out->error, sizeof(out->error), "%s", st.error);
      else if (WIFEXITED(wstatus) && err_hint[0])
         snprintf(out->error, sizeof(out->error), "gemini CLI exited with status %d: %s",
                  WEXITSTATUS(wstatus), err_hint);
      else if (WIFEXITED(wstatus))
         snprintf(out->error, sizeof(out->error), "gemini CLI exited with status %d",
                  WEXITSTATUS(wstatus));
      else
         snprintf(out->error, sizeof(out->error), "gemini CLI exited with error");
      gemini_headless_state_free(&st);
      return -1;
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
