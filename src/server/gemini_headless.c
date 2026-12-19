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
#include "log.h"
#include "platform_path.h"
#include "vault_service.h"

/* Non-server unit tests link gemini_headless.o without vault_service.o,
 * request_context.o, or gemini_host_bridge.o. */
extern vault_status_t vault_service_get_server_principal(const char *agent, const char *cred,
                                                         char *out, size_t out_len)
    __attribute__((weak));
extern const char *request_context_runner_channel(void) __attribute__((weak));
extern int gemini_host_bridge_start(const char *runner_channel, gemini_host_bridge_t *out)
    __attribute__((weak));
extern int gemini_host_bridge_write_mcp_config(const gemini_host_bridge_t *bridge, const char *home,
                                               char *cfg_path_out, size_t cfg_path_cap)
    __attribute__((weak));
extern void gemini_host_bridge_stop(gemini_host_bridge_t *bridge) __attribute__((weak));

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define GEMINI_DEFAULT_TIMEOUT_MS  600000
#define GEMINI_MAX_TURN_TIMEOUT_MS 7200000
#define GEMINI_MAX_RESPONSE_BYTES  (4u * 1024u * 1024u)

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
   if (st->on_text)
      st->on_text(text, st->stream_ctx);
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
   int cached = json_int_field(obj, "cached_tokens");
   if (cached <= 0)
      cached = json_int_field(obj, "cached");
   if (cached <= 0)
      cached = json_int_field(obj, "cache_read_input_tokens");
   if (in_tok > 0)
      st->prompt_tokens = in_tok;
   if (out_tok > 0)
      st->completion_tokens = out_tok;
   if (cached > 0)
      st->cached_tokens = cached;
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
      if (tc != NULL || (step_type && (strstr(step_type, "tool") || strstr(step_type, "command") ||
                                       strstr(step_type, "mcp"))))
      {
         st->tool_calls++;
         if (st->on_thinking)
         {
            const char *tname =
                cJSON_IsObject(tc)
                    ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tc, "name"))
                    : NULL;
            if ((!tname || !tname[0]) && cJSON_IsObject(tc))
               tname = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tc, "tool_name"));
            if (!tname || !tname[0])
               tname = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "tool_name"));
            if (!tname || !tname[0])
               tname = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(su, "name"));
            if (!tname || !tname[0])
               tname = step_type;
            if (tname && tname[0])
            {
               char note[160];
               snprintf(note, sizeof(note), "[%s]\n", tname);
               st->on_thinking(note, st->stream_ctx);
            }
         }
      }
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
         if (final_text && final_text[0] && gemini_append_text(st, final_text) != 0)
         {
            cJSON_Delete(ev);
            return -1;
         }
      }
      gemini_extract_usage(cJSON_GetObjectItemCaseSensitive(res, "usage"), st);
      gemini_extract_usage(cJSON_GetObjectItemCaseSensitive(res, "stats"), st);
      if (res != ev)
      {
         gemini_extract_usage(cJSON_GetObjectItemCaseSensitive(ev, "usage"), st);
         gemini_extract_usage(cJSON_GetObjectItemCaseSensitive(ev, "stats"), st);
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
   char secret[65536];
   memset(secret, 0, sizeof(secret));
   if (!vault_service_get_server_principal ||
       vault_service_get_server_principal("gemini", "oauth", secret, sizeof(secret)) != VAULT_OK ||
       !secret[0])
   {
      memset(secret, 0, sizeof(secret));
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
   memset(secret, 0, sizeof(secret));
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
   return gemini_headless_run_stream(cfg, NULL, out);
}

int gemini_headless_run_stream(const provider_cli_cfg_t *cfg,
                               const gemini_headless_stream_cb_t *stream, agent_result_t *out)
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
   char legacy_cred_path[512] = "";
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
         snprintf(out->error, sizeof(out->error), "could not create ephemeral agy home");
         return -1;
      }
      chmod(tmp_home, 0700);
      own_home = 1;
   }

   int is_oauth = strcmp(cfg->agent->auth_type, "gemini-oauth") == 0;
   if (is_oauth &&
       gemini_materialize_oauth(tmp_home, cred_path, sizeof(cred_path), legacy_cred_path,
                                sizeof(legacy_cred_path), out->error, sizeof(out->error)) != 0)
   {
      free(owned_prompt);
      if (own_home)
         rmdir(tmp_home);
      return -1;
   }

   /* When the caller has an active local-host reverse channel (X-Aimee-Runner),
    * spin up a per-turn loopback MCP bridge so agy forwards workspace commands
    * and file operations to the user's local machine instead of this container. */
   gemini_host_bridge_t host_bridge = {0};
   char mcp_cfg_path[512] = "";
   char *bridged_prompt = NULL;
   const char *runner_ch = request_context_runner_channel ? request_context_runner_channel() : "";
   if (runner_ch && runner_ch[0] && gemini_host_bridge_start &&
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
      free(owned_prompt);
      gemini_scrub_file(cred_path);
      gemini_scrub_file(legacy_cred_path);
      if (own_home)
         rmdir(tmp_home);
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
         free(owned_prompt);
         gemini_scrub_file(cred_path);
         gemini_scrub_file(legacy_cred_path);
         if (own_home)
            rmdir(tmp_home);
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
   if (cfg->resume_id && cfg->resume_id[0])
   {
      argv[ai++] = "--resume";
      argv[ai++] = cfg->resume_id;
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
      free(owned_prompt);
      gemini_scrub_file(cred_path);
      gemini_scrub_file(legacy_cred_path);
      if (own_home)
         rmdir(tmp_home);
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
      free(owned_prompt);
      close(pipefd[0]);
      close(pipefd[1]);
      gemini_scrub_file(cred_path);
      gemini_scrub_file(legacy_cred_path);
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

   /* `agy` runs an entire multi-step agentic loop inside a single turn, so
    * treat the per-agent timeout as an *inactivity* deadline (reset whenever
    * stdout produces progress) bounded by a generous 30-minute turn ceiling.
    * Keep small explicit test timeouts (< 60s) verbatim. */
   int idle_timeout_ms =
       cfg->agent->timeout_ms > 0 ? cfg->agent->timeout_ms : GEMINI_DEFAULT_TIMEOUT_MS;
   if (idle_timeout_ms >= 60000 && idle_timeout_ms < GEMINI_DEFAULT_TIMEOUT_MS)
      idle_timeout_ms = GEMINI_DEFAULT_TIMEOUT_MS;
   uint64_t max_turn_ms = (uint64_t)GEMINI_MAX_TURN_TIMEOUT_MS;
   if ((uint64_t)idle_timeout_ms > max_turn_ms)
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
      st.stream_ctx = stream->ctx;
   }
   uint64_t last_keepalive = gemini_mono_ms();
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
      if (stream && stream->on_keepalive && now - last_keepalive >= 5000u)
      {
         stream->on_keepalive(stream->ctx);
         last_keepalive = now;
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
      if (stream && (stream->on_text || stream->on_thinking))
         last_keepalive = gemini_mono_ms();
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
      {
         uint64_t next_idle = gemini_mono_ms() + (uint64_t)idle_timeout_ms;
         deadline = next_idle < max_deadline ? next_idle : max_deadline;
      }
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

   free(bridged_prompt);
   free(owned_prompt);
   int wstatus = 0;
   while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR)
      ;

   if (host_bridge.active && gemini_host_bridge_stop)
      gemini_host_bridge_stop(&host_bridge);
   gemini_scrub_file(mcp_cfg_path);
   gemini_scrub_file(cred_path);
   gemini_scrub_file(legacy_cred_path);
   if (own_home)
   {
      char adir[512], cdir[512], gdir[512];
      snprintf(adir, sizeof(adir), "%s/.gemini/antigravity-cli", tmp_home);
      rmdir(adir);
      snprintf(cdir, sizeof(cdir), "%s/.gemini/config", tmp_home);
      rmdir(cdir);
      snprintf(gdir, sizeof(gdir), "%s/.gemini", tmp_home);
      rmdir(gdir);
      rmdir(tmp_home);
   }

   out->prompt_tokens = st.prompt_tokens;
   out->completion_tokens = st.completion_tokens;
   out->cache_read_tokens = st.cached_tokens;
   out->tool_calls = st.tool_calls;

   /* If agy already streamed real response text before hitting the turn time
    * ceiling, finish the turn cleanly (end_turn) rather than emitting a
    * mid-stream server_error that triggers error-backoff retries. */
   if (timed_out && (!st.response || !st.response[0]))
   {
      snprintf(out->error, sizeof(out->error), "agy CLI timed out after %ds",
               (int)((gemini_mono_ms() - start_ms) / 1000u));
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
