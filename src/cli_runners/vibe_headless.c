/* vibe_headless.c: Mistral Vibe (`vibe -p --output streaming`) headless runner.
 *
 * Mirrors `gemini_headless.c` (`agy`) so Mistral Vibe consumes Vibe subscription
 * OIDC quota independently of `MISTRAL_API_KEY`:
 * - Materializes Vault-sealed OIDC tokens (`oidc_tokens.json`) + `auth_mechanism.json`
 *   into a per-turn 0700 ephemeral $VIBE_HOME with `VIBE_TOKEN_STORE=file` and
 *   `VIBE_AUTH_MECHANISM=oidc`, explicitly unsetting `MISTRAL_API_KEY`.
 * - Re-seals `oidc_tokens.json` into Vault if Vibe rotated its refresh token
 *   during the turn, then scrubs and deletes all credential files on exit.
 * - Reuses `gemini_host_bridge` (loopback MCP streamable-http server) via
 *   `$VIBE_HOME/config.toml` when an `X-Aimee-Runner` channel is active.
 * - Supports per-session `--session-id` / `--resume`, `no_tools` text-only mode,
 *   client disconnect teardown, mid-turn yield, and inactivity/ceiling timeouts. */
#include "vibe_headless.h"
#include "provider_cli_headless_common.h"

#include "aimee_sha256.h"
#include "cJSON.h"
#include "gemini_host_bridge.h"
#include "log.h"
#include "mono_time.h"
#include "platform_path.h"
#include "secure_zero.h"
#include "vault_service.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Weak hooks so standalone unit tests link without vault/http/bridge modules. */
extern vault_status_t vault_service_get_server_principal(const char *agent, const char *cred,
                                                         char *out, size_t out_len)
    __attribute__((weak));
extern vault_status_t vault_service_set_server(const char *agent, const char *cred,
                                               const char *secret) __attribute__((weak));
extern int agent_api_key_secret(const agent_t *agent, char *out, size_t out_len)
    __attribute__((weak));
extern const char *request_context_runner_channel(void) __attribute__((weak));
extern const char *server_http_identity_session_hdr(void) __attribute__((weak));
extern const char *server_http_identity_principal(void) __attribute__((weak));
extern int server_http_sse_client_disconnected(void) __attribute__((weak));
extern int gemini_host_bridge_start(const char *runner_channel, gemini_host_bridge_t *out)
    __attribute__((weak));
extern int gemini_host_bridge_write_vibe_config(const gemini_host_bridge_t *bridge,
                                                const char *vibe_home, char *cfg_path_out,
                                                size_t cfg_path_cap) __attribute__((weak));
extern void gemini_host_bridge_stop(gemini_host_bridge_t *bridge) __attribute__((weak));

#define VIBE_DEFAULT_TIMEOUT_MS    (10 * 60 * 1000)
#define VIBE_MAX_TURN_TIMEOUT_MS   (30 * 60 * 1000)
#define VIBE_NO_TOOLS_TIMEOUT_MS   (3 * 60 * 1000)
#define VIBE_YIELD_BRIDGE_WAIT_MS  2000u
#define VIBE_YIELD_TERM_WAIT_MS    1500u
#define VIBE_YIELD_SELF_GRACE_MS   1500u
#define VIBE_MAX_ACTIVE_TURNS      32
#define VIBE_MAX_RESUME_CACHE      32
#define VIBE_RESUME_TTL_MS         (60ULL * 60ULL * 1000ULL)
#define VIBE_OIDC_SECRET_CAP       65536u
#define VIBE_MAX_PROMPT_FILE_BYTES (960u * 1024u)

static provider_cli_session_table_t g_vibe_sessions = PROVIDER_CLI_SESSION_TABLE_INIT(
    VIBE_RESUME_TTL_MS, VIBE_YIELD_SELF_GRACE_MS, VIBE_MAX_RESUME_CACHE);
static pthread_mutex_t g_vibe_oidc_mu = PTHREAD_MUTEX_INITIALIZER;

static int vibe_generate_uuid_v4(char out[64])
{
   unsigned char b[16];
   int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
   if (fd < 0)
      return -1;
   size_t got = 0;
   while (got < sizeof(b))
   {
      ssize_t n = read(fd, b + got, sizeof(b) - got);
      if (n <= 0)
      {
         if (n < 0 && errno == EINTR)
            continue;
         close(fd);
         return -1;
      }
      got += (size_t)n;
   }
   close(fd);
   b[6] = (unsigned char)((b[6] & 0x0fu) | 0x40u);
   b[8] = (unsigned char)((b[8] & 0x3fu) | 0x80u);
   snprintf(out, 64, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0],
            b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14],
            b[15]);
   return 0;
}

static int vibe_materialize_oauth(const char *vibe_home, char *tok_path, size_t tok_cap,
                                  char *mech_path, size_t mech_cap, char orig_hash[65], char *err,
                                  size_t errlen)
{
   tok_path[0] = '\0';
   mech_path[0] = '\0';
   orig_hash[0] = '\0';
   if (platform_mkdir_p(vibe_home, 0700) != 0 && access(vibe_home, F_OK) != 0)
   {
      snprintf(err, errlen, "could not create ephemeral $VIBE_HOME directory");
      return -1;
   }
   chmod(vibe_home, 0700);
   char *secret = calloc(1, VIBE_OIDC_SECRET_CAP);
   if (!secret)
   {
      snprintf(err, errlen, "out of memory preparing ephemeral vibe OIDC credentials");
      return -1;
   }
   pthread_mutex_lock(&g_vibe_oidc_mu);
   int have_secret = (vault_service_get_server_principal &&
                      vault_service_get_server_principal("vibe", "oauth", secret,
                                                         VIBE_OIDC_SECRET_CAP) == VAULT_OK &&
                      secret[0]);
   pthread_mutex_unlock(&g_vibe_oidc_mu);
   if (!have_secret)
   {
      aimee_secure_zero(secret, VIBE_OIDC_SECRET_CAP);
      free(secret);
      snprintf(err, errlen,
               "vibe-oauth credential not found in Vault (run `aimee agent setup vibe-oauth`)");
      return -1;
   }

   snprintf(tok_path, tok_cap, "%s/oidc_tokens.json", vibe_home);
   snprintf(mech_path, mech_cap, "%s/auth_mechanism.json", vibe_home);
   size_t n = strlen(secret);
   aimee_sha256_hex(secret, n, orig_hash);
   static const char mech_json[] = "{\"mechanism\":\"oidc\",\"ignore_shell_api_key\":true}";
   int rc_tok = provider_cli_write_secret_file(tok_path, secret, n);
   int rc_mech = (rc_tok == 0)
                     ? provider_cli_write_secret_file(mech_path, mech_json, sizeof(mech_json) - 1u)
                     : -1;
   aimee_secure_zero(secret, VIBE_OIDC_SECRET_CAP);
   free(secret);
   if (rc_tok != 0 || rc_mech != 0)
   {
      provider_cli_scrub_file(tok_path);
      provider_cli_scrub_file(mech_path);
      tok_path[0] = '\0';
      mech_path[0] = '\0';
      snprintf(err, errlen, "could not write ephemeral vibe OIDC credentials");
      return -1;
   }
   return 0;
}

/* If Vibe refreshed/rotated its OIDC token bundle during the turn, persist the
 * updated `oidc_tokens.json` back into Vault before scrubbing the file. */
static void vibe_persist_refreshed_oauth(const char *tok_path, const char orig_hash[65])
{
   if (!tok_path || !tok_path[0] || !vault_service_set_server)
      return;
   int fd = open(tok_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
   if (fd < 0)
      return;
   char *buf = calloc(1, VIBE_OIDC_SECRET_CAP);
   if (!buf)
   {
      close(fd);
      return;
   }
   size_t used = 0;
   ssize_t n;
   while (used < VIBE_OIDC_SECRET_CAP - 1u &&
          (n = read(fd, buf + used, VIBE_OIDC_SECRET_CAP - 1u - used)) > 0)
      used += (size_t)n;
   close(fd);
   if (n >= 0 && used > 0)
   {
      buf[used] = '\0';
      char cur_hash[65] = "";
      aimee_sha256_hex(buf, used, cur_hash);
      if (strcmp(cur_hash, orig_hash) != 0)
      {
         cJSON *j = cJSON_Parse(buf);
         cJSON *entries = cJSON_IsObject(j) ? cJSON_GetObjectItemCaseSensitive(j, "entries") : NULL;
         cJSON *tok = cJSON_IsObject(entries)
                          ? cJSON_GetObjectItemCaseSensitive(entries, "cli-oidc:v1:tokens")
                          : NULL;
         if (cJSON_IsString(tok) && tok->valuestring && tok->valuestring[0])
         {
            pthread_mutex_lock(&g_vibe_oidc_mu);
            /* Only overwrite Vault if no concurrent turn already rotated it to
             * a newer bundle since we materialized orig_hash. */
            int should_write = 1;
            if (vault_service_get_server_principal)
            {
               char *live = calloc(1, VIBE_OIDC_SECRET_CAP);
               if (live)
               {
                  if (vault_service_get_server_principal("vibe", "oauth", live,
                                                         VIBE_OIDC_SECRET_CAP) == VAULT_OK &&
                      live[0])
                  {
                     char live_hash[65] = "";
                     aimee_sha256_hex(live, strlen(live), live_hash);
                     if (strcmp(live_hash, orig_hash) != 0)
                        should_write = 0;
                  }
                  aimee_secure_zero(live, VIBE_OIDC_SECRET_CAP);
                  free(live);
               }
            }
            if (should_write && vault_service_set_server("vibe", "oauth", buf) == VAULT_OK)
               LOG_INFO("vibe_headless", "re-sealed refreshed Vibe OIDC token in Vault");
            pthread_mutex_unlock(&g_vibe_oidc_mu);
         }
         cJSON_Delete(j);
      }
   }
   aimee_secure_zero(buf, VIBE_OIDC_SECRET_CAP);
   free(buf);
}

static int vibe_resolve_api_key(const agent_t *agent, char *out, size_t out_cap)
{
   if (!agent || !out || out_cap == 0)
      return 0;
   out[0] = '\0';
   if (vault_service_get_server_principal)
   {
      if (agent->name[0] &&
          vault_service_get_server_principal(agent->name, VAULT_API_KEY_CRED, out, out_cap) ==
              VAULT_OK &&
          out[0])
         return 1;
      if (agent->registration[0] &&
          vault_service_get_server_principal(agent->registration, VAULT_API_KEY_CRED, out,
                                             out_cap) == VAULT_OK &&
          out[0])
         return 1;
   }
   if (agent_api_key_secret && agent_api_key_secret(agent, out, out_cap) && out[0])
      return 1;
   if (agent->api_key[0] && agent->api_key[0] != '$')
   {
      snprintf(out, out_cap, "%s", agent->api_key);
      return 1;
   }
   return 0;
}

void vibe_headless_clear_session(const char *principal, const char *session_id)
{
   provider_cli_table_clear_session(&g_vibe_sessions, principal, session_id);
}

int vibe_headless_request_yield(const char *principal, const char *session_id,
                                const char *new_prompt)
{
   return provider_cli_table_request_yield(&g_vibe_sessions, principal, session_id, new_prompt);
}

static int vibe_parse_line_cb(const char *line, void *state)
{
   return vibe_headless_parse_line(line, (vibe_headless_state_t *)state);
}

static int vibe_write_prompt_file(const char *dir, const char *prompt, char *path_out,
                                  size_t path_cap)
{
   snprintf(path_out, path_cap, "%s/vibe-prompt.XXXXXX", dir);
   int fd = mkstemp(path_out);
   if (fd < 0)
   {
      path_out[0] = '\0';
      return -1;
   }
   chmod(path_out, 0600);
   size_t plen = strlen(prompt);
   if (plen > VIBE_MAX_PROMPT_FILE_BYTES)
      plen = VIBE_MAX_PROMPT_FILE_BYTES;
   size_t off = 0;
   while (off < plen)
   {
      ssize_t w = write(fd, prompt + off, plen - off);
      if (w < 0)
      {
         if (errno == EINTR)
            continue;
         close(fd);
         unlink(path_out);
         path_out[0] = '\0';
         return -1;
      }
      off += (size_t)w;
   }
   close(fd);
   return 0;
}

static int vibe_headless_run_attempt(const provider_cli_cfg_t *cfg,
                                     const gemini_headless_stream_cb_t *stream, const char *prompt,
                                     const char *principal, const char *session_id,
                                     uint64_t prompt_hash, const char *resume_uuid,
                                     const char *reuse_home, int prev_yielded, int no_tools,
                                     int *yielded_out, agent_result_t *out)
{
   if (yielded_out)
      *yielded_out = 0;
   memset(out, 0, sizeof(*out));

   char tmp_home[256] = "";
   char vibe_home[300] = "";
   char tok_path[512] = "";
   char mech_path[512] = "";
   char orig_hash[65] = "";
   int own_home = 0;
   int persistent_home = 0;

   if (provider_cli_make_ephemeral_home(cfg->home, reuse_home, session_id, "vibe-sess", "vibe-turn",
                                        tmp_home, sizeof(tmp_home), &own_home,
                                        &persistent_home) != 0)
   {
      snprintf(out->error, sizeof(out->error), "could not create ephemeral vibe home");
      return -1;
   }

   snprintf(vibe_home, sizeof(vibe_home), "%s/.vibe", tmp_home);
   if (mkdir(vibe_home, 0700) != 0 && errno != EEXIST && platform_mkdir_p(vibe_home, 0700) != 0 &&
       access(vibe_home, F_OK) != 0)
   {
      if (own_home)
         provider_cli_rm_rf(tmp_home);
      snprintf(out->error, sizeof(out->error), "could not create ephemeral $VIBE_HOME");
      return -1;
   }
   chmod(vibe_home, 0700);

   int is_oauth = strcmp(cfg->agent->auth_type, "vibe-oauth") == 0;
   char api_key[MAX_API_KEY_LEN] = "";
   if (is_oauth)
   {
      if (vibe_materialize_oauth(vibe_home, tok_path, sizeof(tok_path), mech_path,
                                 sizeof(mech_path), orig_hash, out->error, sizeof(out->error)) != 0)
      {
         if (own_home)
            provider_cli_rm_rf(tmp_home);
         return -1;
      }
   }
   else if (strcmp(cfg->agent->auth_type, "none") != 0)
   {
      if (!vibe_resolve_api_key(cfg->agent, api_key, sizeof(api_key)))
      {
         if (own_home)
            provider_cli_rm_rf(tmp_home);
         snprintf(out->error, sizeof(out->error),
                  "vibe API key not found in Vault (run `aimee model set %s --auth bearer "
                  "--key <key>`)",
                  cfg->agent->name[0] ? cfg->agent->name : "vibe");
         return -1;
      }
      snprintf(mech_path, sizeof(mech_path), "%s/auth_mechanism.json", vibe_home);
      static const char api_mech_json[] = "{\"mechanism\":\"api_key\"}";
      if (provider_cli_write_secret_file(mech_path, api_mech_json, sizeof(api_mech_json) - 1u) != 0)
      {
         aimee_secure_zero(api_key, sizeof(api_key));
         if (own_home)
            provider_cli_rm_rf(tmp_home);
         snprintf(out->error, sizeof(out->error), "could not write vibe auth_mechanism.json");
         return -1;
      }
   }

   /* Per-turn export dir inside tmp_home (always removed at turn end). */
   char out_dir[320] = "";
   snprintf(out_dir, sizeof(out_dir), "%s/export-XXXXXX", tmp_home);
   if (!mkdtemp(out_dir))
      out_dir[0] = '\0';
   else
      chmod(out_dir, 0700);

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
            gemini_host_bridge_write_vibe_config &&
            gemini_host_bridge_start(runner_ch, &host_bridge) == 0)
   {
      if (gemini_host_bridge_write_vibe_config(&host_bridge, vibe_home, mcp_cfg_path,
                                               sizeof(mcp_cfg_path)) == 0)
      {
         static const char host_note[] =
             "[Aimee Host Bridge] You are executing inside a remote server container. "
             "The user's local machine and workspace files are NOT on this container's "
             "filesystem. To run shell commands (including git, aimee, builds, tests) or "
             "read/write/list files in the user's repository, ALWAYS use the `host` MCP "
             "tools (`host_exec`, `host_read_file`, `host_write_file`, `host_list_dir`) "
             "instead of local container tools.\n\n";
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

   const char *effective_resume =
       (resume_uuid && resume_uuid[0])
           ? resume_uuid
           : (cfg->resume_id && cfg->resume_id[0] ? cfg->resume_id : NULL);
   if (effective_resume && prev_yielded)
   {
      static const char yield_note[] =
          "[Aimee Turn Interrupt] Your previous turn was paused to deliver this new message "
          "from the user. Respond directly to the user's new message below first:\n\n";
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

   char fresh_uuid[64] = "";
   if (!effective_resume && !no_tools && persistent_home && session_id && session_id[0])
      (void)vibe_generate_uuid_v4(fresh_uuid);

   char prompt_file[340] = "";
   if (vibe_write_prompt_file(tmp_home, prompt, prompt_file, sizeof(prompt_file)) != 0)
   {
      aimee_secure_zero(api_key, sizeof(api_key));
      if (host_bridge.active && gemini_host_bridge_stop)
         gemini_host_bridge_stop(&host_bridge);
      provider_cli_scrub_file(mcp_cfg_path);
      provider_cli_scrub_file(tok_path);
      provider_cli_scrub_file(mech_path);
      free(bridged_prompt);
      if (out_dir[0])
         provider_cli_rm_rf(out_dir);
      if (own_home)
         provider_cli_rm_rf(tmp_home);
      snprintf(out->error, sizeof(out->error), "failed to stage vibe prompt file");
      return -1;
   }

   char exe[512];
   provider_cli_resolve_exe(cfg->agent, "vibe", NULL, 0, exe, sizeof(exe));

   const char *argv[48];
   int ai = 0;
   argv[ai++] = exe;
   argv[ai++] = "-p";
   argv[ai++] = "--prompt-file";
   argv[ai++] = prompt_file;
   argv[ai++] = "--output";
   argv[ai++] = "streaming";
   argv[ai++] = "--auto-approve";
   argv[ai++] = "--trust";
   if (out_dir[0])
   {
      argv[ai++] = "--output-dir";
      argv[ai++] = out_dir;
   }
   if (no_tools)
   {
      static const char *const disabled[] = {"bash", "read_file",  "write_file", "search_replace",
                                             "grep", "web_search", "web_fetch",  NULL};
      argv[ai++] = "--max-turns";
      argv[ai++] = "1";
      for (int i = 0; disabled[i]; i++)
      {
         argv[ai++] = "--disabled-tools";
         argv[ai++] = disabled[i];
      }
   }
   if (!effective_resume)
   {
      const char *vibe_model = (cfg->agent->model[0] && strcmp(cfg->agent->model, "default") != 0 &&
                                strcmp(cfg->agent->model, "vibe") != 0)
                                   ? cfg->agent->model
                                   : "mistral-5-flash";
      argv[ai++] = "--model";
      argv[ai++] = vibe_model;
   }
   if (effective_resume)
   {
      argv[ai++] = "--resume";
      argv[ai++] = effective_resume;
   }
   else if (fresh_uuid[0])
   {
      argv[ai++] = "--session-id";
      argv[ai++] = fresh_uuid;
   }
   argv[ai] = NULL;

   int pipefd[2];
   if (pipe(pipefd) != 0)
   {
      aimee_secure_zero(api_key, sizeof(api_key));
      unlink(prompt_file);
      if (host_bridge.active && gemini_host_bridge_stop)
         gemini_host_bridge_stop(&host_bridge);
      provider_cli_scrub_file(mcp_cfg_path);
      provider_cli_scrub_file(tok_path);
      provider_cli_scrub_file(mech_path);
      free(bridged_prompt);
      if (out_dir[0])
         provider_cli_rm_rf(out_dir);
      if (own_home)
         provider_cli_rm_rf(tmp_home);
      snprintf(out->error, sizeof(out->error), "pipe failed");
      return -1;
   }

   pid_t pid = fork();
   if (pid < 0)
   {
      aimee_secure_zero(api_key, sizeof(api_key));
      close(pipefd[0]);
      close(pipefd[1]);
      unlink(prompt_file);
      if (host_bridge.active && gemini_host_bridge_stop)
         gemini_host_bridge_stop(&host_bridge);
      provider_cli_scrub_file(mcp_cfg_path);
      provider_cli_scrub_file(tok_path);
      provider_cli_scrub_file(mech_path);
      free(bridged_prompt);
      if (out_dir[0])
         provider_cli_rm_rf(out_dir);
      if (own_home)
         provider_cli_rm_rf(tmp_home);
      snprintf(out->error, sizeof(out->error), "fork failed");
      return -1;
   }

   if (pid == 0)
   {
      close(pipefd[0]);
      dup2(pipefd[1], STDOUT_FILENO);
      dup2(pipefd[1], STDERR_FILENO);
      close(pipefd[1]);
      int devnull = open("/dev/null", O_RDONLY);
      if (devnull >= 0)
      {
         dup2(devnull, STDIN_FILENO);
         close(devnull);
      }
      if (cfg->cwd && cfg->cwd[0])
         (void)chdir(cfg->cwd);
      setenv("HOME", tmp_home, 1);
      setenv("VIBE_HOME", vibe_home, 1);
      setenv("VIBE_TOKEN_STORE", "file", 1);
      setenv("DBUS_SESSION_BUS_ADDRESS", "", 1);
      setenv("NO_BROWSER", "true", 1);
      setenv("NO_COLOR", "1", 1);
      setenv("CI", "1", 1);
      if (is_oauth)
      {
         /* Guarantee Mistral Vibe uses OIDC subscription quota and never
          * falls back to metered MISTRAL_API_KEY billing. */
         unsetenv("MISTRAL_API_KEY");
         setenv("VIBE_AUTH_MECHANISM", "oidc", 1);
      }
      else if (api_key[0])
      {
         setenv("MISTRAL_API_KEY", api_key, 1);
         setenv("VIBE_AUTH_MECHANISM", "api_key", 1);
      }
      else
      {
         setenv("VIBE_AUTH_MECHANISM", "api_key", 1);
      }
      aimee_secure_zero(api_key, sizeof(api_key));
      execvp(exe, (char *const *)argv);
      _exit(127);
   }

   aimee_secure_zero(api_key, sizeof(api_key));
   close(pipefd[1]);
   int flags = fcntl(pipefd[0], F_GETFL, 0);
   if (flags >= 0)
      fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);

   provider_cli_active_turn_t *active_slot =
       provider_cli_turn_register(&g_vibe_sessions, principal, session_id, prompt_hash);

   int idle_timeout_ms =
       cfg->agent->timeout_ms > 0 ? cfg->agent->timeout_ms : VIBE_DEFAULT_TIMEOUT_MS;
   if (idle_timeout_ms >= 60000 && idle_timeout_ms < VIBE_DEFAULT_TIMEOUT_MS)
      idle_timeout_ms = VIBE_DEFAULT_TIMEOUT_MS;
   uint64_t max_turn_ms = (uint64_t)VIBE_MAX_TURN_TIMEOUT_MS;
   if (no_tools)
   {
      if (idle_timeout_ms > VIBE_NO_TOOLS_TIMEOUT_MS)
         idle_timeout_ms = VIBE_NO_TOOLS_TIMEOUT_MS;
      max_turn_ms = (uint64_t)VIBE_NO_TOOLS_TIMEOUT_MS;
   }
   else if ((uint64_t)idle_timeout_ms > max_turn_ms)
      max_turn_ms = (uint64_t)idle_timeout_ms;

   uint64_t start_ms = aimee_monotonic_ms();
   uint64_t max_deadline = start_ms + max_turn_ms;
   uint64_t deadline = start_ms + (uint64_t)idle_timeout_ms;
   if (deadline > max_deadline)
      deadline = max_deadline;

   vibe_headless_state_t st = {0};
   if (fresh_uuid[0])
      snprintf(st.session_id, sizeof(st.session_id), "%s", fresh_uuid);
   if (stream)
   {
      st.on_text = stream->on_text;
      st.on_thinking = stream->on_thinking;
      st.on_tool = stream->on_tool;
      st.stream_ctx = stream->ctx;
      st.emit_progress_text = (host_bridge.active && !stream->on_tool) ? 1 : 0;
   }

   char err_hint[512] = "";
   provider_cli_poll_ctx_t poll_ctx = {
       .fd = pipefd[0],
       .pid = pid,
       .parse_line = vibe_parse_line_cb,
       .state = &st,
       .state_session_id = st.session_id,
       .cfg = cfg,
       .stream = stream,
       .active_slot = active_slot,
       .host_bridge = &host_bridge,
       .idle_timeout_ms = idle_timeout_ms,
       .deadline = deadline,
       .max_deadline = max_deadline,
       .yield_bridge_wait_ms = VIBE_YIELD_BRIDGE_WAIT_MS,
       .yield_term_wait_ms = VIBE_YIELD_TERM_WAIT_MS,
       .client_disconnected = server_http_sse_client_disconnected,
       .err_hint = err_hint,
       .err_hint_cap = sizeof(err_hint),
   };
   provider_cli_poll_subprocess(&poll_ctx);
   provider_cli_turn_unregister(&g_vibe_sessions, active_slot);
   int timed_out = poll_ctx.timed_out;
   int disconnected = poll_ctx.disconnected;
   int yielded = poll_ctx.yielded;

   close(pipefd[0]);
   free(bridged_prompt);

   int wstatus = 0;
   while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR)
      ;

   if (out_dir[0])
   {
      char export_path[384];
      snprintf(export_path, sizeof(export_path), "%s/export.json", out_dir);
      (void)vibe_headless_parse_export(export_path, &st);
      provider_cli_rm_rf(out_dir);
   }

   if (host_bridge.active && gemini_host_bridge_stop)
      gemini_host_bridge_stop(&host_bridge);
   unlink(prompt_file);
   provider_cli_scrub_file(mcp_cfg_path);
   if (is_oauth)
      vibe_persist_refreshed_oauth(tok_path, orig_hash);
   provider_cli_scrub_file(tok_path);
   provider_cli_scrub_file(mech_path);

   const char *saved_uuid = st.session_id[0] ? st.session_id : effective_resume;
   int keep_home = (!disconnected && !no_tools && persistent_home && session_id && session_id[0] &&
                    saved_uuid && saved_uuid[0]);
   if (keep_home)
      provider_cli_resume_store(&g_vibe_sessions, principal, session_id, saved_uuid, tmp_home,
                                yielded);
   else if (own_home)
      provider_cli_rm_rf(tmp_home);

   if (disconnected)
   {
      snprintf(out->error, sizeof(out->error), "client disconnected");
      vibe_headless_state_free(&st);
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
         (void)vibe_headless_append_text(&st, "[Paused to ingest your message.]");
      provider_cli_finalize_canonical_response(out, st.model[0] ? st.model : cfg->agent->model,
                                               st.prompt_tokens, st.completion_tokens,
                                               st.cached_tokens, &st.response);
      vibe_headless_state_free(&st);
      return 0;
   }

   if (timed_out && (!st.response || !st.response[0]))
   {
      int elapsed_s = (int)((aimee_monotonic_ms() - start_ms) / 1000u);
      snprintf(out->error, sizeof(out->error), "vibe CLI timed out after %ds", elapsed_s);
      vibe_headless_state_free(&st);
      return -1;
   }

   int exit_ok = WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0;
   if ((!exit_ok || (st.saw_result && !st.result_ok)) && (!st.response || !st.response[0]))
   {
      if (st.error[0])
         snprintf(out->error, sizeof(out->error), "%s", st.error);
      else if (WIFEXITED(wstatus) && err_hint[0])
         snprintf(out->error, sizeof(out->error), "vibe CLI exited with status %d: %s",
                  WEXITSTATUS(wstatus), err_hint);
      else if (WIFEXITED(wstatus))
         snprintf(out->error, sizeof(out->error), "vibe CLI exited with status %d",
                  WEXITSTATUS(wstatus));
      else
         snprintf(out->error, sizeof(out->error), "vibe CLI exited with error");
      vibe_headless_state_free(&st);
      return -1;
   }

   if (!st.response || !st.response[0])
   {
      const char *fallback = st.tool_calls > 0 ? "[Completed tool actions.]" : "[Completed.]";
      (void)vibe_headless_append_text(&st, fallback);
   }
   provider_cli_finalize_canonical_response(out, st.model[0] ? st.model : cfg->agent->model,
                                            st.prompt_tokens, st.completion_tokens,
                                            st.cached_tokens, &st.response);
   vibe_headless_state_free(&st);
   return 0;
}

int vibe_headless_run(const provider_cli_cfg_t *cfg, agent_result_t *out)
{
   return vibe_headless_run_stream(cfg, NULL, out);
}

int vibe_headless_run_stream(const provider_cli_cfg_t *cfg,
                             const gemini_headless_stream_cb_t *stream, agent_result_t *out)
{
   if (!out)
      return -1;
   memset(out, 0, sizeof(*out));
   int no_tools_req = (cfg && cfg->canonical_request && cfg->canonical_request->n_tools == 0);
   char *raw_latest = cfg ? provider_cli_latest_user_prompt(cfg->canonical_request) : NULL;
   char *latest_user = raw_latest ? provider_cli_strip_session_tags(raw_latest, NULL, 0) : NULL;
   free(raw_latest);

   char *raw_prompt =
       cfg ? gemini_headless_format_prompt(cfg->canonical_request, no_tools_req) : NULL;
   const char *src_prompt =
       (raw_prompt && raw_prompt[0]) ? raw_prompt : (cfg ? cfg->user_prompt : NULL);
   if (!cfg || !cfg->agent || !src_prompt || !src_prompt[0])
   {
      free(latest_user);
      free(raw_prompt);
      snprintf(out->error, sizeof(out->error), "vibe headless call missing agent or prompt");
      return -1;
   }

   char session_id[128] = "";
   char *clean_prompt = provider_cli_strip_session_tags(src_prompt, session_id, sizeof(session_id));
   free(raw_prompt);
   if (!clean_prompt || !clean_prompt[0])
   {
      free(latest_user);
      free(clean_prompt);
      snprintf(out->error, sizeof(out->error), "vibe headless call missing prompt");
      return -1;
   }
   if (!session_id[0] && server_http_identity_session_hdr)
   {
      const char *hdr_sid = server_http_identity_session_hdr();
      if (hdr_sid && provider_cli_safe_session_id(hdr_sid))
         snprintf(session_id, sizeof(session_id), "%s", hdr_sid);
   }
   const char *principal = server_http_identity_principal ? server_http_identity_principal() : "";
   int text_only = no_tools_req && !session_id[0];

   uint64_t prompt_hash =
       provider_cli_prompt_hash((latest_user && latest_user[0]) ? latest_user : clean_prompt);

   char cached_uuid[128] = "";
   char cached_home[256] = "";
   int prev_yielded = 0;
   int have_resume = !text_only && (!cfg->resume_id || !cfg->resume_id[0]) && session_id[0] &&
                     provider_cli_resume_lookup(&g_vibe_sessions, principal, session_id,
                                                cached_uuid, sizeof(cached_uuid), cached_home,
                                                sizeof(cached_home), &prev_yielded);

   int yielded = 0;
   int rc = 0;
   if (have_resume && latest_user && latest_user[0])
   {
      rc = vibe_headless_run_attempt(cfg, stream, latest_user, principal, session_id, prompt_hash,
                                     cached_uuid, cached_home, prev_yielded, text_only, &yielded,
                                     out);
      if (rc != 0 && !yielded && out->canonical_response.n_content == 0)
      {
         vibe_headless_clear_session(principal, session_id);
         provider_cli_clear_canonical_response(&out->canonical_response);
         rc = vibe_headless_run_attempt(cfg, stream, clean_prompt, principal, session_id,
                                        prompt_hash, NULL, NULL, 0, text_only, &yielded, out);
      }
   }
   else
   {
      rc = vibe_headless_run_attempt(cfg, stream, clean_prompt, principal,
                                     text_only ? "" : session_id, prompt_hash, NULL, NULL, 0,
                                     text_only, &yielded, out);
   }

   free(latest_user);
   free(clean_prompt);
   return rc;
}
