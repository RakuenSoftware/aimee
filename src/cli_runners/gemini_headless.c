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
#include "provider_cli_headless_common.h"

#include "aimee.h"
#include "cJSON.h"
#include "log.h"
#include "mono_time.h"
#include "platform_path.h"
#include "secure_zero.h"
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

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define GEMINI_DEFAULT_TIMEOUT_MS     600000
#define GEMINI_NO_TOOLS_TIMEOUT_MS    180000
#define GEMINI_MAX_TURN_TIMEOUT_MS    7200000
#define GEMINI_MAX_RESPONSE_BYTES     (4u * 1024u * 1024u)
#define GEMINI_PROMPT_MAX_BYTES       (140u * 1024u)
#define GEMINI_PROMPT_SYSTEM_CAP      (24u * 1024u)
#define GEMINI_PROMPT_FINAL_CAP       (32u * 1024u)
#define GEMINI_PROMPT_HISTORY_MSG_CAP (16u * 1024u)
#define GEMINI_MAX_ACTIVE_TURNS       32
#define GEMINI_MAX_RESUME_CACHE       16
#define GEMINI_RESUME_TTL_MS          (2u * 60u * 60u * 1000u)
#define GEMINI_YIELD_BRIDGE_WAIT_MS   5000u
#define GEMINI_YIELD_TERM_WAIT_MS     2000u
#define GEMINI_YIELD_SELF_GRACE_MS    2000u

static provider_cli_session_table_t g_gemini_sessions = PROVIDER_CLI_SESSION_TABLE_INIT(
    GEMINI_RESUME_TTL_MS, GEMINI_YIELD_SELF_GRACE_MS, GEMINI_MAX_RESUME_CACHE);

void gemini_headless_clear_session(const char *principal, const char *session_id)
{
   provider_cli_table_clear_session(&g_gemini_sessions, principal, session_id);
   provider_cli_all_tables_clear_session(principal, session_id);
}

int gemini_headless_request_yield(const char *principal, const char *session_id,
                                  const char *new_prompt)
{
   return provider_cli_table_request_yield(&g_gemini_sessions, principal, session_id, new_prompt);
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
   if (sid && provider_cli_safe_session_id(sid))
   {
      const char *prompt_hint = (hint && hint[0]) ? hint : NULL;
      yielded = gemini_headless_request_yield(principal, sid, prompt_hint);
      if (provider_cli_all_tables_request_yield(principal, sid, prompt_hint))
         yielded = 1;
   }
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
      aimee_secure_zero(secret, secret_cap);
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
   int rc_unified = provider_cli_write_secret_file(cred_path, secret, n);
   int rc_legacy = (rc_unified == 0) ? provider_cli_write_secret_file(legacy_path, secret, n) : -1;
   aimee_secure_zero(secret, secret_cap);
   free(secret);
   if (rc_unified != 0 || rc_legacy != 0)
   {
      provider_cli_scrub_file(cred_path);
      provider_cli_scrub_file(legacy_path);
      cred_path[0] = '\0';
      legacy_path[0] = '\0';
      snprintf(err, errlen, "could not write ephemeral agy OAuth credentials");
      return -1;
   }
   return 0;
}

static int gemini_parse_line_cb(const char *line, void *state)
{
   return gemini_headless_parse_line(line, (gemini_headless_state_t *)state);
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
         if (provider_cli_buf_append(&raw, &len, &cap, blocks[j].text) != 0)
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
         (void)provider_cli_buf_append(&final_txt, &final_len, &final_cap, part);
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
      (void)provider_cli_buf_append(&buf, &len, &cap, sys_txt);
   if (omitted > 0)
   {
      char note[128];
      snprintf(note, sizeof(note),
               "[... %d earlier messages omitted to stay within agy input budget ...]", omitted);
      (void)provider_cli_buf_append(&buf, &len, &cap, note);
   }
   if (kept)
   {
      for (int i = 0; i < first_tail; i++)
      {
         if (kept[i])
         {
            (void)provider_cli_buf_append(&buf, &len, &cap, kept[i]);
            free(kept[i]);
         }
      }
      free(kept);
   }
   if (final_txt && final_txt[0])
   {
      if (no_tools && first_tail > 0)
         (void)provider_cli_buf_append(
             &buf, &len, &cap,
             "=== FINAL INSTRUCTION (RESPOND DIRECTLY IN PLAIN TEXT ONLY, DO NOT CALL TOOLS) ===");
      (void)provider_cli_buf_append(&buf, &len, &cap, final_txt);
   }
   free(sys_txt);
   free(final_txt);
   return buf;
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
            if (provider_cli_buf_append_slice(&tail, &tlen, &tcap, val, vlen, "\n\n") != 0)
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
            if (tlen > 0 && provider_cli_buf_append_slice(&tail, &tlen, &tcap, "\n", 1, NULL) != 0)
            {
               free(tail);
               return NULL;
            }
         }
         else if (provider_cli_buf_append_slice(&tail, &tlen, &tcap, p, llen, "\n") != 0)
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
      if (provider_cli_buf_append(&tail, &tlen, &tcap, after_cp) != 0)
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
   if (provider_cli_make_ephemeral_home(cfg->home, reuse_home, session_id, "gemini-sess",
                                        "gemini-turn", tmp_home, sizeof(tmp_home), &own_home,
                                        &persistent_home) != 0)
   {
      snprintf(out->error, sizeof(out->error), "could not create ephemeral agy home");
      return -1;
   }

   int is_oauth = strcmp(cfg->agent->auth_type, "gemini-oauth") == 0;
   if (is_oauth &&
       gemini_materialize_oauth(tmp_home, cred_path, sizeof(cred_path), legacy_cred_path,
                                sizeof(legacy_cred_path), out->error, sizeof(out->error)) != 0)
   {
      if (own_home)
         provider_cli_rm_rf(tmp_home);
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
   provider_cli_resolve_exe(cfg->agent, "agy", "gemini", 1, exe, sizeof(exe));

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
      provider_cli_scrub_file(mcp_cfg_path);
      free(bridged_prompt);
      provider_cli_scrub_file(cred_path);
      provider_cli_scrub_file(legacy_cred_path);
      if (own_home)
         provider_cli_rm_rf(tmp_home);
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
         provider_cli_scrub_file(mcp_cfg_path);
         free(bridged_prompt);
         provider_cli_scrub_file(cred_path);
         provider_cli_scrub_file(legacy_cred_path);
         if (own_home)
            provider_cli_rm_rf(tmp_home);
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
      provider_cli_scrub_file(mcp_cfg_path);
      free(bridged_prompt);
      provider_cli_scrub_file(cred_path);
      provider_cli_scrub_file(legacy_cred_path);
      if (own_home)
         provider_cli_rm_rf(tmp_home);
      snprintf(out->error, sizeof(out->error), "pipe failed");
      return -1;
   }

   pid_t pid = fork();
   if (pid < 0)
   {
      close(prompt_fd);
      if (host_bridge.active && gemini_host_bridge_stop)
         gemini_host_bridge_stop(&host_bridge);
      provider_cli_scrub_file(mcp_cfg_path);
      free(bridged_prompt);
      close(pipefd[0]);
      close(pipefd[1]);
      provider_cli_scrub_file(cred_path);
      provider_cli_scrub_file(legacy_cred_path);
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

   provider_cli_active_turn_t *active_slot =
       provider_cli_turn_register(&g_gemini_sessions, principal, session_id, prompt_hash);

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
   uint64_t start_ms = aimee_monotonic_ms();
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
   char err_hint[512] = "";
   provider_cli_poll_ctx_t poll_ctx = {
       .fd = pipefd[0],
       .pid = pid,
       .parse_line = gemini_parse_line_cb,
       .state = &st,
       .state_session_id = st.session_id,
       .cfg = cfg,
       .stream = stream,
       .active_slot = active_slot,
       .host_bridge = &host_bridge,
       .idle_timeout_ms = idle_timeout_ms,
       .deadline = deadline,
       .max_deadline = max_deadline,
       .yield_bridge_wait_ms = GEMINI_YIELD_BRIDGE_WAIT_MS,
       .yield_term_wait_ms = GEMINI_YIELD_TERM_WAIT_MS,
       .client_disconnected = server_http_sse_client_disconnected,
       .err_hint = err_hint,
       .err_hint_cap = sizeof(err_hint),
   };
   provider_cli_poll_subprocess(&poll_ctx);
   provider_cli_turn_unregister(&g_gemini_sessions, active_slot);
   int timed_out = poll_ctx.timed_out;
   int disconnected = poll_ctx.disconnected;
   int yielded = poll_ctx.yielded;

   close(pipefd[0]);

   free(bridged_prompt);
   int wstatus = 0;
   while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR)
      ;

   if (host_bridge.active && gemini_host_bridge_stop)
      gemini_host_bridge_stop(&host_bridge);
   provider_cli_scrub_file(mcp_cfg_path);
   provider_cli_scrub_file(cred_path);
   provider_cli_scrub_file(legacy_cred_path);

   const char *saved_conv = st.session_id[0] ? st.session_id : effective_resume;
   int keep_home = (!disconnected && !no_tools && persistent_home && session_id && session_id[0] &&
                    saved_conv && saved_conv[0]);
   if (keep_home)
   {
      provider_cli_resume_store(&g_gemini_sessions, principal, session_id, saved_conv, tmp_home,
                                yielded);
   }
   else if (own_home)
   {
      provider_cli_rm_rf(tmp_home);
   }

   if (disconnected)
   {
      snprintf(out->error, sizeof(out->error), "client disconnected");
      LOG_INFO("gemini_headless",
               "stopped agy on client disconnect (model=%s elapsed=%ds tool_calls=%d)",
               cfg->agent->model, (int)((aimee_monotonic_ms() - start_ms) / 1000u), st.tool_calls);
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
         (void)gemini_headless_append_text(&st, "[Paused to ingest your message.]");
      provider_cli_finalize_canonical_response(out, st.model[0] ? st.model : cfg->agent->model,
                                               st.prompt_tokens, st.completion_tokens,
                                               st.cached_tokens, &st.response);
      gemini_headless_state_free(&st);
      return 0;
   }

   /* If agy already streamed real response text before hitting the turn time
    * ceiling, finish the turn cleanly (end_turn) rather than emitting a
    * mid-stream server_error that triggers error-backoff retries. */
   if (timed_out && (!st.response || !st.response[0]))
   {
      int elapsed_s = (int)((aimee_monotonic_ms() - start_ms) / 1000u);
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
               cfg->agent->model, (int)((aimee_monotonic_ms() - start_ms) / 1000u), exit_ok,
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
               cfg->agent->model, (int)((aimee_monotonic_ms() - start_ms) / 1000u), st.tool_calls,
               st.saw_result);
      const char *fallback = st.tool_calls > 0 ? "[Completed tool actions.]" : "[Completed.]";
      (void)gemini_headless_append_text(&st, fallback);
   }
   provider_cli_finalize_canonical_response(out, st.model[0] ? st.model : cfg->agent->model,
                                            st.prompt_tokens, st.completion_tokens,
                                            st.cached_tokens, &st.response);
   gemini_headless_state_free(&st);
   return 0;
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
   char *raw_latest = cfg ? provider_cli_latest_user_prompt(cfg->canonical_request) : NULL;
   char *latest_user = raw_latest ? provider_cli_strip_session_tags(raw_latest, NULL, 0) : NULL;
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
   char *clean_prompt = provider_cli_strip_session_tags(src_prompt, session_id, sizeof(session_id));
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
      if (hdr_sid && provider_cli_safe_session_id(hdr_sid))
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
       provider_cli_prompt_hash((resume_prompt && resume_prompt[0]) ? resume_prompt : clean_prompt);

   char cached_conv[128] = "";
   char cached_home[256] = "";
   int prev_yielded = 0;
   int have_resume = !text_only && (!cfg->resume_id || !cfg->resume_id[0]) && session_id[0] &&
                     provider_cli_resume_lookup(&g_gemini_sessions, principal, session_id,
                                                cached_conv, sizeof(cached_conv), cached_home,
                                                sizeof(cached_home), &prev_yielded);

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
         provider_cli_clear_canonical_response(&out->canonical_response);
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
