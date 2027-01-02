/* test_server_cli_oauth.c: the security-critical pure helpers of the OAuth-CLI
 * module — vendor allowlist, URL/code scraping, and paste-back-code validation.
 * Real pane samples come from the 2026-06-15 spike. */
#include "server_cli_oauth.h"
#include "gemini_headless.h"
#include "gemini_host_bridge.h"
#include "vibe_headless.h"
#include "cJSON.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* --- stubs for the linked-but-unexercised deps of server_cli_oauth.o --- */
int safe_exec_capture_cwd_env_timeout(const char *const argv[], const char *cwd, char *const envp[],
                                      char **out_buf, size_t max_out, int timeout_ms)
{
   (void)argv;
   (void)cwd;
   (void)envp;
   (void)max_out;
   (void)timeout_ms;
   if (out_buf)
      *out_buf = NULL;
   return -1;
}
int platform_mkdir_p(const char *path, int mode)
{
   (void)path;
   (void)mode;
   return 0;
}
void aimee_log(int level, const char *module, const char *fmt, ...)
{
   (void)level;
   (void)module;
   (void)fmt;
}
int vault_service_set_server(const char *agent, const char *cred, const char *secret)
{
   (void)agent;
   (void)cred;
   (void)secret;
   return 0;
}

static const char *CLAUDE_PANE =
    "Browser didn't open? Use the url below to sign in (c to copy)\n\n"
    "https://claude.com/cai/oauth/authorize?code=true&client_id=9d1c250a-e61b-44d9-88ed"
    "&response_type=code&scope=user%3Ainference\n\n Paste code here if prompted >";

static const char *CODEX_PANE =
    "Welcome to Codex\nFollow these steps to sign in with ChatGPT using device code "
    "authorization:\n"
    "1. Open this link in your browser and sign in to your account\n"
    "   https://auth.openai.com/codex/device\n"
    "2. Enter this one-time code (expires in 15 minutes)\n"
    "   OHLP-GPWP9\nDevice codes are a common phishing target. Never share this code.\n";

static void test_vendor_parse(void)
{
   cli_oauth_vendor_t v;
   assert(cli_oauth_vendor_parse("claude", &v) == 0 && v == CLI_OAUTH_CLAUDE);
   assert(cli_oauth_vendor_parse("claude-oauth", &v) == 0 && v == CLI_OAUTH_CLAUDE);
   assert(cli_oauth_vendor_parse("codex", &v) == 0 && v == CLI_OAUTH_CODEX);
   assert(cli_oauth_vendor_parse("codex-oauth", &v) == 0 && v == CLI_OAUTH_CODEX);
   assert(cli_oauth_vendor_parse("gemini", &v) == 0 && v == CLI_OAUTH_GEMINI);
   assert(cli_oauth_vendor_parse("gemini-oauth", &v) == 0 && v == CLI_OAUTH_GEMINI);
   assert(cli_oauth_vendor_parse("vibe", &v) == 0 && v == CLI_OAUTH_VIBE);
   assert(cli_oauth_vendor_parse("vibe-oauth", &v) == 0 && v == CLI_OAUTH_VIBE);
   assert(cli_oauth_vendor_parse("mistral-vibe", &v) == 0 && v == CLI_OAUTH_VIBE);
   /* anything outside the closed set is rejected before any process runs */
   assert(cli_oauth_vendor_parse("claude; rm -rf /", &v) == -1);
   assert(cli_oauth_vendor_parse("../evil", &v) == -1);
   assert(cli_oauth_vendor_parse("", &v) == -1);
   assert(cli_oauth_vendor_parse(NULL, &v) == -1);
   assert(strcmp(cli_oauth_vendor_name(CLI_OAUTH_CLAUDE), "claude") == 0);
   assert(strcmp(cli_oauth_vendor_name(CLI_OAUTH_CODEX), "codex") == 0);
   assert(strcmp(cli_oauth_vendor_name(CLI_OAUTH_GEMINI), "gemini") == 0);
   assert(strcmp(cli_oauth_agent_name(CLI_OAUTH_GEMINI), "gemini") == 0);
   assert(strcmp(cli_oauth_vendor_name(CLI_OAUTH_VIBE), "vibe") == 0);
   assert(strcmp(cli_oauth_agent_name(CLI_OAUTH_VIBE), "vibe") == 0);
   printf("  test_vendor_parse: ok\n");
}

static void test_scrape_url(void)
{
   char url[1024];
   assert(cli_oauth_scrape_url(CLAUDE_PANE, "https://claude.com/", url, sizeof(url)) == 0);
   assert(strncmp(url, "https://claude.com/cai/oauth/authorize?code=true", 47) == 0);
   assert(strchr(url, ' ') == NULL && strchr(url, '\n') == NULL); /* stops at whitespace */

   assert(cli_oauth_scrape_url(CODEX_PANE, "https://auth.openai.com/codex/device", url,
                               sizeof(url)) == 0);
   assert(strcmp(url, "https://auth.openai.com/codex/device") == 0);

   /* anchor absent -> no URL */
   assert(cli_oauth_scrape_url("no url here", "https://claude.com/", url, sizeof(url)) == -1);
   printf("  test_scrape_url: ok\n");
}

static void test_scrape_codex_code(void)
{
   char code[64];
   assert(cli_oauth_scrape_codex_code(CODEX_PANE, code, sizeof(code)) == 0);
   assert(strcmp(code, "OHLP-GPWP9") == 0);
   /* no device-code-shaped token -> not found */
   assert(cli_oauth_scrape_codex_code("just some prose without a code", code, sizeof(code)) == -1);
   printf("  test_scrape_codex_code: ok\n");
}

static void test_code_is_safe(void)
{
   assert(cli_oauth_code_is_safe("sk-ant-oat01_AbC-123.xyz/Q+w=="));
   assert(cli_oauth_code_is_safe("OHLP-GPWP9"));
   assert(cli_oauth_code_is_safe(
       "https://antigravity.google/oauth-callback?state=cB-WLnK6&code=4/0AfJoh-X_1&scope=openid"));
   assert(!cli_oauth_code_is_safe("code; rm -rf /")); /* space + ; rejected */
   assert(!cli_oauth_code_is_safe("with space"));
   assert(!cli_oauth_code_is_safe("back`tick`"));
   assert(!cli_oauth_code_is_safe("pipe|cmd"));
   assert(!cli_oauth_code_is_safe("dollar$var"));
   assert(!cli_oauth_code_is_safe("new\nline"));
   assert(!cli_oauth_code_is_safe(""));
   assert(!cli_oauth_code_is_safe(NULL));
   printf("  test_code_is_safe: ok\n");
}

static void write_file(const char *path, const char *body)
{
   FILE *f = fopen(path, "w");
   assert(f);
   fputs(body, f);
   fclose(f);
}

static void test_claude_token_is_fresh(void)
{
   const char *path = "test_claude_creds.tmp";
   char body[256];
   long long now_ms = (long long)time(NULL) * 1000LL;

   /* Absent file -> not fresh. */
   remove(path);
   assert(cli_oauth_claude_token_is_fresh(path) == 0);

   /* Expired token (the real-world stale-file case) -> NOT fresh: a bare existence
    * check would have wrongly reported success here. */
   snprintf(body, sizeof(body), "{\"claudeAiOauth\":{\"accessToken\":\"x\",\"expiresAt\":%lld}}",
            now_ms - 3600000LL);
   write_file(path, body);
   assert(cli_oauth_claude_token_is_fresh(path) == 0);

   /* Fresh token with a future expiry -> fresh. */
   snprintf(body, sizeof(body), "{\"claudeAiOauth\":{\"accessToken\":\"x\",\"expiresAt\":%lld}}",
            now_ms + 3600000LL);
   write_file(path, body);
   assert(cli_oauth_claude_token_is_fresh(path) == 1);

   /* Present file but no expiresAt -> fail closed (not fresh). */
   write_file(path, "{\"claudeAiOauth\":{\"accessToken\":\"x\"}}");
   assert(cli_oauth_claude_token_is_fresh(path) == 0);

   remove(path);
   printf("  test_claude_token_is_fresh: ok\n");
}

typedef struct
{
   char text[256];
   char thinking[256];
   int tool_starts;
   int tool_dones;
   int tool_errors;
   char last_server[32];
   char last_tool[64];
   char last_args[1024];
   char last_output[2048];
   char last_error[128];
} stream_cap_t;

static void cap_on_text(const char *s, void *ud)
{
   stream_cap_t *c = (stream_cap_t *)ud;
   strncat(c->text, s, sizeof(c->text) - strlen(c->text) - 1);
}

static void cap_on_thinking(const char *s, void *ud)
{
   stream_cap_t *c = (stream_cap_t *)ud;
   strncat(c->thinking, s, sizeof(c->thinking) - strlen(c->thinking) - 1);
}

static void cap_on_tool(const gemini_headless_tool_event_t *ev, void *ud)
{
   stream_cap_t *c = (stream_cap_t *)ud;
   if (ev->is_done)
      c->tool_dones++;
   else
      c->tool_starts++;
   if (ev->is_error)
      c->tool_errors++;
   snprintf(c->last_server, sizeof(c->last_server), "%s", ev->server_label ? ev->server_label : "");
   snprintf(c->last_tool, sizeof(c->last_tool), "%s", ev->tool_name ? ev->tool_name : "");
   snprintf(c->last_args, sizeof(c->last_args), "%s", ev->arguments_json ? ev->arguments_json : "");
   snprintf(c->last_output, sizeof(c->last_output), "%s", ev->output ? ev->output : "");
   snprintf(c->last_error, sizeof(c->last_error), "%s", ev->error ? ev->error : "");
}

static void test_gemini_token_and_stream_json(void)
{
   const char *path = "test_gemini_creds.tmp";
   char body[256];
   long long now_ms = (long long)time(NULL) * 1000LL;

   remove(path);
   assert(cli_oauth_gemini_token_is_fresh(path) == 0);
   snprintf(body, sizeof(body), "{\"access_token\":\"a\",\"expiry_date\":%lld}", now_ms - 60000LL);
   write_file(path, body);
   assert(cli_oauth_gemini_token_is_fresh(path) == 0);
   snprintf(body, sizeof(body), "{\"access_token\":\"a\",\"expiry_date\":%lld}",
            now_ms + 3600000LL);
   write_file(path, body);
   assert(cli_oauth_gemini_token_is_fresh(path) == 1);
   remove(path);

   char url[1024];
   const char *agy_pane =
       "Open this URL in a browser to sign in with Google:\n\n"
       "  https://accounts.google.com/o/oauth2/auth?access_type=offline&client_id=abc\n\n"
       "Paste the authorization code (or full callback URL) and press Enter:\n";
   assert(cli_oauth_scrape_url(agy_pane, "https://accounts.google.com/", url, sizeof(url)) == 0);
   assert(strncmp(url, "https://accounts.google.com/o/oauth2/auth?", 42) == 0);

   /* agy -p --output-format stream-json event stream */
   gemini_headless_state_t agy_st = {0};
   assert(
       gemini_headless_parse_line(
           "{\"event\":\"init\",\"conversation_id\":\"conv-agy-1\",\"model\":\"gemini-3-flash\"}",
           &agy_st) == 0);
   assert(agy_st.saw_init && strcmp(agy_st.session_id, "conv-agy-1") == 0);
   assert(strcmp(agy_st.model, "gemini-3-flash") == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_type\":\"planner\","
              "\"text_delta\":\"Hello \"}}",
              &agy_st) == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_type\":\"tool_call\","
              "\"tool_call\":{\"name\":\"read_file\"}}}",
              &agy_st) == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_type\":\"planner\","
              "\"text_delta\":\"agy!\"}}",
              &agy_st) == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"result\",\"status\":\"SUCCESS\",\"conversation_id\":\"conv-agy-1\","
              "\"usage\":{\"input_tokens\":100,\"output_tokens\":25,\"cached_tokens\":40}}",
              &agy_st) == 0);
   assert(agy_st.saw_result && agy_st.result_ok && agy_st.tool_calls == 1);
   assert(agy_st.prompt_tokens == 100 && agy_st.completion_tokens == 25 &&
          agy_st.cached_tokens == 40);
   assert(agy_st.response && strcmp(agy_st.response, "Hello agy!") == 0);
   gemini_headless_state_free(&agy_st);

   /* agy result with final response fallback and error handling */
   gemini_headless_state_t fb_st = {0};
   assert(gemini_headless_parse_line(
              "{\"event\":\"result\",\"status\":\"SUCCESS\",\"response\":\"Final answer\"}",
              &fb_st) == 0);
   assert(fb_st.saw_result && fb_st.result_ok && fb_st.response &&
          strcmp(fb_st.response, "Final answer") == 0);
   gemini_headless_state_free(&fb_st);

   gemini_headless_state_t err_st = {0};
   assert(
       gemini_headless_parse_line("{\"event\":\"result\",\"status\":\"FAILED\",\"is_error\":true,"
                                  "\"error\":\"quota exceeded\"}",
                                  &err_st) == 0);
   assert(err_st.saw_result && !err_st.result_ok && strcmp(err_st.error, "quota exceeded") == 0);
   gemini_headless_state_free(&err_st);

   /* Legacy type-discriminated stream-json remains supported */
   gemini_headless_state_t st = {0};
   assert(gemini_headless_parse_line(
              "{\"type\":\"init\",\"session_id\":\"gem-sess-1\",\"model\":\"gemini-2.5-flash\"}",
              &st) == 0);
   assert(st.saw_init && strcmp(st.session_id, "gem-sess-1") == 0);
   assert(gemini_headless_parse_line(
              "{\"type\":\"message\",\"role\":\"assistant\",\"content\":\"Hello \",\"delta\":true}",
              &st) == 0);
   assert(gemini_headless_parse_line(
              "{\"type\":\"tool_use\",\"name\":\"read_file\",\"arguments\":{}}", &st) == 0);
   assert(gemini_headless_parse_line(
              "{\"type\":\"message\",\"role\":\"assistant\",\"content\":\"world!\",\"delta\":true}",
              &st) == 0);
   assert(gemini_headless_parse_line("{\"type\":\"result\",\"status\":\"success\",\"stats\":"
                                     "{\"input_tokens\":42,\"output_tokens\":11,\"cached\":8}}",
                                     &st) == 0);
   assert(st.saw_result && st.result_ok && st.tool_calls == 1);
   assert(st.prompt_tokens == 42 && st.completion_tokens == 11 && st.cached_tokens == 8);
   assert(st.response && strcmp(st.response, "Hello world!") == 0);
   gemini_headless_state_free(&st);

   /* Live stream callbacks fire immediately on text_delta, thought_delta, and tool_call. */
   stream_cap_t cap = {0};
   gemini_headless_state_t live = {0};
   live.on_text = cap_on_text;
   live.on_thinking = cap_on_thinking;
   live.stream_ctx = &cap;
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"thought_delta\":\"planning...\"}}",
              &live) == 0);
   assert(
       gemini_headless_parse_line(
           "{\"event\":\"step_update\",\"step_update\":{\"tool_call\":{\"name\":\"host_exec\"}}}",
           &live) == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"text_delta\":\"done\"}}", &live) == 0);
   assert(strstr(cap.thinking, "planning...") != NULL);
   assert(strstr(cap.thinking, "[host_exec]") != NULL);
   assert(strcmp(cap.text, "done") == 0);
   gemini_headless_state_free(&live);

   /* Per-step agy usage reflects current context (input + cache_read) and must not be
    * overwritten by cumulative multi-turn result.usage totals (which trigger client
    * auto-compaction on every turn). */
   gemini_headless_state_t step_u = {0};
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":4,\"state\":\"DONE\","
              "\"step_type\":\"agent_response\",\"text_delta\":\"ok\","
              "\"usage\":{\"input_tokens\":2431,\"output_tokens\":24,\"cache_read_tokens\":9382,"
              "\"total_tokens\":2455}}}",
              &step_u) == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":6,\"state\":\"DONE\","
              "\"step_type\":\"agent_response\",\"text_delta\":\"!\","
              "\"usage\":{\"input_tokens\":3000,\"output_tokens\":40,\"cache_read_tokens\":10000,"
              "\"total_tokens\":3040}}}",
              &step_u) == 0);
   /* Repeated step_update on the same step_index must not double-count output_tokens. */
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":6,\"state\":\"DONE\","
              "\"step_type\":\"agent_response\","
              "\"usage\":{\"input_tokens\":3000,\"output_tokens\":40,\"cache_read_tokens\":10000,"
              "\"total_tokens\":3040}}}",
              &step_u) == 0);
   assert(
       gemini_headless_parse_line("{\"event\":\"result\",\"result\":{\"status\":\"SUCCESS\","
                                  "\"usage\":{\"input_tokens\":5330864,\"output_tokens\":1810889,"
                                  "\"cache_read_tokens\":900000}}}",
                                  &step_u) == 0);
   assert(step_u.saw_step_usage == 1);
   assert(step_u.prompt_tokens == 13000);
   assert(step_u.cached_tokens == 10000);
   assert(step_u.completion_tokens == 64);
   gemini_headless_state_free(&step_u);

   /* Host-bridged live progress unwraps agy step_update.tool_info (including
    * call_mcp_tool -> host_exec), deduplicates ACTIVE/DONE per step_index,
    * reports slow or failed DONE steps, streams via on_text for OpenCode live
    * visibility, and keeps st.response strictly limited to real model text. */
   stream_cap_t prog_cap = {0};
   gemini_headless_state_t prog = {0};
   prog.on_text = cap_on_text;
   prog.on_thinking = cap_on_thinking;
   prog.stream_ctx = &prog_cap;
   prog.emit_progress_text = 1;
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":2,\"state\":\"ACTIVE\","
              "\"step_type\":\"tool\",\"tool_name\":\"call_mcp_tool\",\"tool_info\":{"
              "\"name\":\"call_mcp_tool\",\"parameters\":{\"ServerName\":\"host\","
              "\"ToolName\":\"host_exec\",\"Arguments\":{\"command\":\"make test\\n\"}}}}}",
              &prog) == 0);
   assert(
       gemini_headless_parse_line(
           "{\"event\":\"step_update\",\"step_update\":{\"step_index\":2,\"state\":\"DONE\","
           "\"step_type\":\"tool\",\"tool_name\":\"call_mcp_tool\",\"duration_seconds\":0.4,"
           "\"tool_info\":{\"name\":\"call_mcp_tool\",\"parameters\":{\"ToolName\":\"host_exec\"},"
           "\"output\":\"exit_code: 0\\nok\"}}}",
           &prog) == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":4,\"state\":\"ACTIVE\","
              "\"step_type\":\"tool\",\"tool_name\":\"call_mcp_tool\",\"tool_info\":{"
              "\"name\":\"call_mcp_tool\",\"parameters\":{\"ToolName\":\"host_exec\","
              "\"Arguments\":{\"command\":\"bench --all\"}}}}}",
              &prog) == 0);
   assert(
       gemini_headless_parse_line(
           "{\"event\":\"step_update\",\"step_update\":{\"step_index\":4,\"state\":\"DONE\","
           "\"step_type\":\"tool\",\"tool_name\":\"call_mcp_tool\",\"duration_seconds\":12.5,"
           "\"tool_info\":{\"name\":\"call_mcp_tool\",\"parameters\":{\"ToolName\":\"host_exec\"},"
           "\"output\":\"exit_code: 1\\nfail\"}}}",
           &prog) == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":5,\"state\":\"ACTIVE\","
              "\"step_type\":\"agent_response\",\"text_delta\":\"All done.\"}}",
              &prog) == 0);
   assert(prog.tool_calls == 2);
   assert(prog_cap.thinking[0] == '\0');
   assert(strstr(prog_cap.text, "> `host_exec`: `make test`\n") != NULL);
   assert(strstr(prog_cap.text, "> `host_exec`: `bench --all`\n") != NULL);
   assert(strstr(prog_cap.text, "> `host_exec`: failed (exit 1, 12.5s)\n") != NULL);
   assert(strstr(prog_cap.text, "\nAll done.") != NULL);
   assert(prog.response && strcmp(prog.response, "All done.") == 0);
   gemini_headless_state_free(&prog);

   /* Non-bridged streams emit unwrapped tool_info progress to on_thinking only. */
   stream_cap_t think_cap = {0};
   gemini_headless_state_t think_st = {0};
   think_st.on_text = cap_on_text;
   think_st.on_thinking = cap_on_thinking;
   think_st.stream_ctx = &think_cap;
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":2,\"state\":\"ACTIVE\","
              "\"step_type\":\"tool\",\"tool_name\":\"run_command\",\"tool_info\":{"
              "\"name\":\"run_command\",\"parameters\":{\"CommandLine\":\"echo hi\"}}}}",
              &think_st) == 0);
   assert(
       gemini_headless_parse_line(
           "{\"event\":\"step_update\",\"step_update\":{\"step_index\":2,\"state\":\"DONE\","
           "\"step_type\":\"tool\",\"tool_name\":\"run_command\",\"duration_seconds\":6.2,"
           "\"tool_info\":{\"name\":\"run_command\",\"output\":\"Command exited with code 0.\"}}}",
           &think_st) == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":3,\"state\":\"ACTIVE\","
              "\"step_type\":\"agent_response\",\"text_delta\":\"hi\"}}",
              &think_st) == 0);
   assert(think_st.tool_calls == 1);
   assert(strstr(think_cap.thinking, "[run_command] echo hi\n") != NULL);
   assert(strstr(think_cap.thinking, "[run_command] done (6.2s)\n") != NULL);
   assert(strcmp(think_cap.text, "hi") == 0);
   gemini_headless_state_free(&think_st);

   /* Structured on_tool callback receives unwrapped server_label/tool_name/args/output
    * without polluting on_text or on_thinking. */
   stream_cap_t tool_cap = {0};
   gemini_headless_state_t tool_st = {0};
   tool_st.on_text = cap_on_text;
   tool_st.on_thinking = cap_on_thinking;
   tool_st.on_tool = cap_on_tool;
   tool_st.stream_ctx = &tool_cap;
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":7,\"state\":\"ACTIVE\","
              "\"step_type\":\"tool\",\"tool_name\":\"call_mcp_tool\",\"tool_info\":{"
              "\"name\":\"call_mcp_tool\",\"parameters\":{\"ServerName\":\"host\","
              "\"ToolName\":\"host_exec\",\"Arguments\":{\"command\":\"pytest -q\"}}}}}",
              &tool_st) == 0);
   /* Duplicate ACTIVE on same step_index must be deduplicated. */
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":7,\"state\":\"ACTIVE\","
              "\"step_type\":\"tool\",\"tool_name\":\"call_mcp_tool\",\"tool_info\":{"
              "\"name\":\"call_mcp_tool\",\"parameters\":{\"ServerName\":\"host\","
              "\"ToolName\":\"host_exec\",\"Arguments\":{\"command\":\"pytest -q\"}}}}}",
              &tool_st) == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":7,\"state\":\"DONE\","
              "\"step_type\":\"tool\",\"tool_name\":\"call_mcp_tool\",\"duration_seconds\":1.4,"
              "\"tool_info\":{\"name\":\"call_mcp_tool\",\"parameters\":{\"ServerName\":\"host\","
              "\"ToolName\":\"host_exec\",\"Arguments\":{\"command\":\"pytest -q\"}},"
              "\"output\":\"exit_code: 2\\n1 failed\"}}}",
              &tool_st) == 0);
   assert(gemini_headless_parse_line(
              "{\"event\":\"step_update\",\"step_update\":{\"step_index\":8,\"state\":\"ACTIVE\","
              "\"step_type\":\"agent_response\",\"text_delta\":\"Found a failure.\"}}",
              &tool_st) == 0);
   assert(tool_st.tool_calls == 1);
   assert(tool_cap.tool_starts == 1 && tool_cap.tool_dones == 1 && tool_cap.tool_errors == 1);
   assert(strcmp(tool_cap.last_server, "host") == 0);
   assert(strcmp(tool_cap.last_tool, "host_exec") == 0);
   assert(strstr(tool_cap.last_args, "pytest -q") != NULL);
   assert(strstr(tool_cap.last_output, "1 failed") != NULL);
   assert(strstr(tool_cap.last_error, "exited with code 2") != NULL);
   assert(strcmp(tool_cap.text, "Found a failure.") == 0);
   assert(tool_cap.thinking[0] == '\0');
   gemini_headless_state_free(&tool_st);

   /* Oversized projected tool arguments and outputs must be bounded to prevent
    * OpenCode/Responses history bloat and repeated auto-compactions. */
   char big_arg[1200];
   memset(big_arg, 'X', sizeof(big_arg) - 1);
   big_arg[sizeof(big_arg) - 1] = '\0';
   char big_out[3000];
   memset(big_out, 'Y', sizeof(big_out) - 1);
   big_out[sizeof(big_out) - 1] = '\0';
   char *big_line = malloc(6000);
   assert(big_line != NULL);
   snprintf(
       big_line, 6000,
       "{\"event\":\"step_update\",\"step_update\":{\"step_index\":9,\"state\":\"DONE\","
       "\"step_type\":\"tool\",\"tool_name\":\"call_mcp_tool\",\"tool_info\":{"
       "\"name\":\"call_mcp_tool\",\"parameters\":{\"ServerName\":\"host\","
       "\"ToolName\":\"host_write_file\",\"Arguments\":{\"path\":\"/a.c\",\"content\":\"%s\"}},"
       "\"output\":\"%s\"}}}",
       big_arg, big_out);
   stream_cap_t bound_cap = {0};
   gemini_headless_state_t bound_st = {0};
   bound_st.on_tool = cap_on_tool;
   bound_st.stream_ctx = &bound_cap;
   assert(gemini_headless_parse_line(big_line, &bound_st) == 0);
   assert(bound_cap.tool_dones == 1);
   assert(strlen(bound_cap.last_args) < 700);
   assert(strstr(bound_cap.last_args, "bytes]") != NULL);
   assert(strlen(bound_cap.last_output) < 1700);
   assert(strstr(bound_cap.last_output, "...[truncated ") != NULL);
   free(big_line);
   gemini_headless_state_free(&bound_st);
   printf("  test_gemini_token_and_stream_json: ok\n");
}

typedef struct
{
   char last_op[64];
   char last_cmd[256];
   char last_cwd[256];
   char last_path[256];
   char last_data[256];
   int slow_ms;
} mock_bridge_ctx_t;

static int mock_host_transport(void *vctx, cJSON *req, cJSON **resp_out)
{
   mock_bridge_ctx_t *ctx = (mock_bridge_ctx_t *)vctx;
   const char *op = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "op"));
   snprintf(ctx->last_op, sizeof(ctx->last_op), "%s", op ? op : "");
   cJSON *resp = cJSON_CreateObject();
   if (op && strcmp(op, "exec_shell") == 0)
   {
      const char *cmd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "cmd"));
      const char *cwd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "cwd"));
      snprintf(ctx->last_cmd, sizeof(ctx->last_cmd), "%s", cmd ? cmd : "");
      snprintf(ctx->last_cwd, sizeof(ctx->last_cwd), "%s", cwd ? cwd : "");
      if (cmd && strcmp(cmd, "sleep-slow") == 0 && ctx->slow_ms > 0)
         usleep((useconds_t)ctx->slow_ms * 1000u);
      cJSON_AddNumberToObject(resp, "rc", 0);
      if (cmd && strcmp(cmd, "emit-binary") == 0)
         /* base64("\x00\xff\xfeOK\n") == "AP/+T0sK" */
         cJSON_AddStringToObject(resp, "output", "AP/+T0sK");
      else
         /* base64("hello-from-host\n") == "aGVsbG8tZnJvbS1ob3N0Cg==" */
         cJSON_AddStringToObject(resp, "output", "aGVsbG8tZnJvbS1ob3N0Cg==");
   }
   else if (op && strcmp(op, "read_all") == 0)
   {
      const char *path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "path"));
      snprintf(ctx->last_path, sizeof(ctx->last_path), "%s", path ? path : "");
      cJSON_AddBoolToObject(resp, "ok", 1);
      if (path && strstr(path, ".png"))
         /* base64("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR") == "iVBORw0KGgoAAAANSUhEUg==" */
         cJSON_AddStringToObject(resp, "data", "iVBORw0KGgoAAAANSUhEUg==");
      else if (path && strstr(path, ".bin"))
         /* base64("\x7fELF\x00\xff\xfe") == "f0VMRgD//g==" */
         cJSON_AddStringToObject(resp, "data", "f0VMRgD//g==");
      else
         /* base64("file-body") == "ZmlsZS1ib2R5" */
         cJSON_AddStringToObject(resp, "data", "ZmlsZS1ib2R5");
   }
   else if (op && strcmp(op, "write_all") == 0)
   {
      const char *path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "path"));
      const char *data = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "data"));
      snprintf(ctx->last_path, sizeof(ctx->last_path), "%s", path ? path : "");
      snprintf(ctx->last_data, sizeof(ctx->last_data), "%s", data ? data : "");
      cJSON_AddBoolToObject(resp, "ok", 1);
   }
   else if (op && strcmp(op, "list") == 0)
   {
      cJSON_AddBoolToObject(resp, "ok", 1);
      cJSON *arr = cJSON_AddArrayToObject(resp, "entries");
      cJSON_AddItemToArray(arr, cJSON_CreateString("README.md"));
   }
   cJSON_Delete(req);
   *resp_out = resp;
   return 0;
}

static int bridge_http_post(unsigned port, const char *token, const char *body, char *out,
                            size_t out_cap)
{
   int fd = socket(AF_INET, SOCK_STREAM, 0);
   assert(fd >= 0);
   struct sockaddr_in addr = {0};
   addr.sin_family = AF_INET;
   addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   addr.sin_port = htons((uint16_t)port);
   assert(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
   char req[4096];
   int n = snprintf(req, sizeof(req),
                    "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n"
                    "%s%s%sContent-Type: application/json\r\nContent-Length: %zu\r\n\r\n%s",
                    port, token ? "Authorization: Bearer " : "", token ? token : "",
                    token ? "\r\n" : "", strlen(body), body);
   assert(send(fd, req, (size_t)n, 0) == n);
   size_t total = 0;
   while (total + 1 < out_cap)
   {
      ssize_t r = recv(fd, out + total, out_cap - total - 1, 0);
      if (r <= 0)
         break;
      total += (size_t)r;
   }
   out[total] = '\0';
   close(fd);
   return (int)total;
}

static int bridge_http_raw(unsigned port, const char *raw_req, char *out, size_t out_cap)
{
   int fd = socket(AF_INET, SOCK_STREAM, 0);
   assert(fd >= 0);
   struct sockaddr_in addr = {0};
   addr.sin_family = AF_INET;
   addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   addr.sin_port = htons((uint16_t)port);
   assert(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
   size_t len = strlen(raw_req);
   assert(send(fd, raw_req, len, 0) == (ssize_t)len);
   size_t total = 0;
   while (total + 1 < out_cap)
   {
      ssize_t r = recv(fd, out + total, out_cap - total - 1, 0);
      if (r <= 0)
         break;
      total += (size_t)r;
   }
   out[total] = '\0';
   close(fd);
   return (int)total;
}

typedef struct
{
   unsigned port;
   const char *token;
   char resp[4096];
} bridge_bg_call_t;

static void *bridge_slow_exec_thread(void *arg)
{
   bridge_bg_call_t *c = (bridge_bg_call_t *)arg;
   bridge_http_post(
       c->port, c->token,
       "{\"jsonrpc\":\"2.0\",\"id\":99,\"method\":\"tools/call\","
       "\"params\":{\"name\":\"host_exec\",\"arguments\":{\"command\":\"sleep-slow\"}}}",
       c->resp, sizeof(c->resp));
   return NULL;
}

static void test_gemini_host_bridge(void)
{
   mock_bridge_ctx_t ctx = {0};
   gemini_host_bridge_t bridge = {0};
   assert(gemini_host_bridge_start_with_transport("runner:0123456789abcdef0123456789abcdef",
                                                  mock_host_transport, &ctx, &bridge) == 0);
   assert(bridge.active && bridge.port > 0 && bridge.token[0] != '\0');

   /* Write mcp_config.json into a temp HOME and verify its contents. */
   const char *tmpdir = getenv("TMPDIR");
   if (!tmpdir || !tmpdir[0])
      tmpdir = ".";
   char tmp[512];
   snprintf(tmp, sizeof(tmp), "%s/test-gem-bridge-XXXXXX", tmpdir);
   assert(mkdtemp(tmp) != NULL);
   char cfg_path[512] = "";
   assert(gemini_host_bridge_write_mcp_config(&bridge, tmp, cfg_path, sizeof(cfg_path)) == 0);
   FILE *fp = fopen(cfg_path, "r");
   assert(fp != NULL);
   char cfg_buf[1024] = "";
   size_t nr = fread(cfg_buf, 1, sizeof(cfg_buf) - 1, fp);
   fclose(fp);
   cfg_buf[nr] = '\0';
   assert(strstr(cfg_buf, "\"mcpServers\"") != NULL);
   assert(strstr(cfg_buf, bridge.token) != NULL);

   /* 1. Unauthenticated request must be rejected with 401. */
   char resp[8192];
   bridge_http_post(bridge.port, NULL, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}", resp,
                    sizeof(resp));
   assert(strstr(resp, "401 Unauthorized") != NULL);

   /* 2. initialize + tools/list succeed with Bearer token. */
   bridge_http_post(bridge.port, bridge.token,
                    "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}", resp,
                    sizeof(resp));
   assert(strstr(resp, "200 OK") != NULL && strstr(resp, "aimee-host-bridge") != NULL);

   bridge_http_post(bridge.port, bridge.token,
                    "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\",\"params\":{}}", resp,
                    sizeof(resp));
   assert(strstr(resp, "host_exec") != NULL && strstr(resp, "host_read_file") != NULL &&
          strstr(resp, "host_write_file") != NULL && strstr(resp, "host_list_dir") != NULL);

   /* 3. host_exec forwards exec_shell with cwd and decodes base64 output. */
   bridge_http_post(bridge.port, bridge.token,
                    "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\","
                    "\"params\":{\"name\":\"host_exec\",\"arguments\":"
                    "{\"command\":\"pwd\",\"cwd\":\"/home/virant/dev/wol/wildside3\"}}}",
                    resp, sizeof(resp));
   assert(strcmp(ctx.last_op, "exec_shell") == 0);
   assert(strcmp(ctx.last_cmd, "pwd") == 0);
   assert(strcmp(ctx.last_cwd, "/home/virant/dev/wol/wildside3") == 0);
   assert(strstr(resp, "exit_code: 0") != NULL && strstr(resp, "hello-from-host") != NULL);

   /* 4. host_read_file + host_write_file + host_list_dir round-trip. */
   bridge_http_post(bridge.port, bridge.token,
                    "{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"tools/call\","
                    "\"params\":{\"name\":\"host_read_file\",\"arguments\":"
                    "{\"path\":\"/workspace/a.txt\"}}}",
                    resp, sizeof(resp));
   assert(strcmp(ctx.last_op, "read_all") == 0 && strstr(resp, "file-body") != NULL);

   bridge_http_post(bridge.port, bridge.token,
                    "{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"tools/call\","
                    "\"params\":{\"name\":\"host_write_file\",\"arguments\":"
                    "{\"path\":\"/workspace/b.txt\",\"content\":\"hi\"}}}",
                    resp, sizeof(resp));
   assert(strcmp(ctx.last_op, "write_all") == 0 && strcmp(ctx.last_data, "aGk=") == 0);

   bridge_http_post(bridge.port, bridge.token,
                    "{\"jsonrpc\":\"2.0\",\"id\":6,\"method\":\"tools/call\","
                    "\"params\":{\"name\":\"host_list_dir\",\"arguments\":"
                    "{\"path\":\"/workspace\"}}}",
                    resp, sizeof(resp));
   assert(strcmp(ctx.last_op, "list") == 0 && strstr(resp, "README.md") != NULL);

   /* 5. MCP Streamable HTTP methods (GET -> 405, DELETE -> 204) and chunked POST. */
   {
      char raw[1024];
      snprintf(raw, sizeof(raw),
               "GET /mcp HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nAuthorization: Bearer %s\r\n\r\n",
               bridge.port, bridge.token);
      bridge_http_raw(bridge.port, raw, resp, sizeof(resp));
      assert(strstr(resp, "405 Method Not Allowed") != NULL);

      snprintf(raw, sizeof(raw),
               "DELETE /mcp HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nAuthorization: Bearer %s\r\n\r\n",
               bridge.port, bridge.token);
      bridge_http_raw(bridge.port, raw, resp, sizeof(resp));
      assert(strstr(resp, "204 No Content") != NULL);

      const char *cbody = "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"ping\"}";
      snprintf(raw, sizeof(raw),
               "POST /mcp HTTP/1.1\r\nHost: 127.0.0.1:%u\r\nAuthorization: Bearer %s\r\n"
               "Transfer-Encoding: chunked\r\n\r\n%zx\r\n%s\r\n0\r\n\r\n",
               bridge.port, bridge.token, strlen(cbody), cbody);
      bridge_http_raw(bridge.port, raw, resp, sizeof(resp));
      assert(strstr(resp, "200 OK") != NULL && strstr(resp, "\"id\":7") != NULL);
   }

   /* 6. Binary/PNG host_read_file and non-UTF-8 host_exec never emit invalid UTF-8 JSON. */
   bridge_http_post(bridge.port, bridge.token,
                    "{\"jsonrpc\":\"2.0\",\"id\":8,\"method\":\"tools/call\","
                    "\"params\":{\"name\":\"host_read_file\",\"arguments\":"
                    "{\"path\":\"/workspace/frame.png\"}}}",
                    resp, sizeof(resp));
   assert(strstr(resp, "200 OK") != NULL && strstr(resp, "\"type\":\"image\"") != NULL &&
          strstr(resp, "\"mimeType\":\"image/png\"") != NULL &&
          strstr(resp, "iVBORw0KGgoAAAANSUhEUg==") != NULL);

   bridge_http_post(bridge.port, bridge.token,
                    "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\","
                    "\"params\":{\"name\":\"host_read_file\",\"arguments\":"
                    "{\"path\":\"/workspace/rom.bin\"}}}",
                    resp, sizeof(resp));
   assert(strstr(resp, "200 OK") != NULL && strstr(resp, "\"isError\":true") != NULL &&
          strstr(resp, "binary file") != NULL);

   bridge_http_post(bridge.port, bridge.token,
                    "{\"jsonrpc\":\"2.0\",\"id\":10,\"method\":\"tools/call\","
                    "\"params\":{\"name\":\"host_exec\",\"arguments\":"
                    "{\"command\":\"emit-binary\"}}}",
                    resp, sizeof(resp));
   assert(strstr(resp, "200 OK") != NULL && strstr(resp, "OK") != NULL);
   const char *json_body = strstr(resp, "\r\n\r\n");
   assert(json_body != NULL);
   cJSON *parsed_bin = cJSON_Parse(json_body + 4);
   assert(parsed_bin != NULL);
   cJSON_Delete(parsed_bin);

   /* 7. Concurrent ping succeeds immediately while a slow host_exec is in flight. */
   {
      ctx.slow_ms = 350;
      bridge_bg_call_t bg = {.port = bridge.port, .token = bridge.token};
      pthread_t slow_tid;
      assert(pthread_create(&slow_tid, NULL, bridge_slow_exec_thread, &bg) == 0);
      usleep(40000);
      struct timespec t0, t1;
      clock_gettime(CLOCK_MONOTONIC, &t0);
      bridge_http_post(bridge.port, bridge.token,
                       "{\"jsonrpc\":\"2.0\",\"id\":11,\"method\":\"ping\"}", resp, sizeof(resp));
      clock_gettime(CLOCK_MONOTONIC, &t1);
      long elapsed_ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L;
      assert(strstr(resp, "200 OK") != NULL && strstr(resp, "\"id\":11") != NULL);
      assert(elapsed_ms < 250);
      pthread_join(slow_tid, NULL);
      assert(strstr(bg.resp, "200 OK") != NULL && strstr(bg.resp, "hello-from-host") != NULL);
   }

   /* 8. Vibe config.toml emits startup_timeout_sec and tool_timeout_sec. */
   {
      char vdir[512], vcfg[512] = "";
      snprintf(vdir, sizeof(vdir), "%s/vibe", tmp);
      assert(gemini_host_bridge_write_vibe_config(&bridge, vdir, vcfg, sizeof(vcfg)) == 0);
      FILE *vfp = fopen(vcfg, "r");
      assert(vfp != NULL);
      char vbuf[1024] = "";
      size_t vnr = fread(vbuf, 1, sizeof(vbuf) - 1, vfp);
      fclose(vfp);
      vbuf[vnr] = '\0';
      assert(strstr(vbuf, "startup_timeout_sec = 30.0") != NULL);
      assert(strstr(vbuf, "tool_timeout_sec = 300.0") != NULL);
      unlink(vcfg);
      rmdir(vdir);
   }

   gemini_host_bridge_stop(&bridge);
   assert(!bridge.active);
   unlink(cfg_path);
   char cdir[512], gdir[512];
   snprintf(cdir, sizeof(cdir), "%s/.gemini/config", tmp);
   snprintf(gdir, sizeof(gdir), "%s/.gemini", tmp);
   rmdir(cdir);
   rmdir(gdir);
   rmdir(tmp);
   printf("  test_gemini_host_bridge: ok\n");
}

static void test_gemini_large_prompt_via_stdin(void)
{
   const char *base = getenv("TMPDIR");
   if (!base || !base[0])
      base = P_tmpdir;
   char dir[256];
   snprintf(dir, sizeof(dir), "%s/aimee-gemini-stdin-XXXXXX", base);
   assert(mkdtemp(dir) != NULL);

   char fake_agy[320];
   snprintf(fake_agy, sizeof(fake_agy), "%s/fake-agy", dir);
   FILE *f = fopen(fake_agy, "w");
   assert(f != NULL);
   fputs("#!/bin/sh\n"
         "saw_in=0\n"
         "while [ $# -gt 0 ]; do\n"
         "  if [ \"$1\" = \"--input-format\" ] && [ \"$2\" = \"text\" ]; then saw_in=1; fi\n"
         "  shift\n"
         "done\n"
         "n=$(wc -c | tr -d ' ')\n"
         "printf '{\"event\":\"result\",\"result\":{\"status\":\"SUCCESS\",\"response\":\"in=%s "
         "bytes=%s\"}}\\n' \"$saw_in\" \"$n\"\n",
         f);
   fclose(f);
   assert(chmod(fake_agy, 0700) == 0);

   /* Exceed Linux MAX_ARG_STRLEN (128 KiB) so -p <prompt> on argv would fail with E2BIG (127). */
   const size_t prompt_len = 150000;
   char *big_prompt = malloc(prompt_len + 1);
   assert(big_prompt != NULL);
   memset(big_prompt, 'A', prompt_len);
   big_prompt[prompt_len] = '\0';

   agent_t agent = {0};
   snprintf(agent.provider, sizeof(agent.provider), "gemini");
   snprintf(agent.model, sizeof(agent.model), "gemini-4-neon");
   snprintf(agent.api_key, sizeof(agent.api_key), "test-key");
   snprintf(agent.cli_cmd, sizeof(agent.cli_cmd), "%s", fake_agy);
   agent.timeout_ms = 10000;

   provider_cli_cfg_t cfg = {0};
   cfg.agent = &agent;
   cfg.user_prompt = big_prompt;

   agent_result_t res = {0};
   int rc = gemini_headless_run(&cfg, &res);
   assert(rc == 0);
   assert(res.canonical_response.n_content == 1);
   assert(res.canonical_response.content != NULL);
   assert(res.canonical_response.content[0].text != NULL);
   assert(strstr(res.canonical_response.content[0].text, "in=1 bytes=150000") != NULL);

   free(res.canonical_response.role);
   free(res.canonical_response.model);
   free(res.canonical_response.content[0].text);
   free(res.canonical_response.content);
   free(big_prompt);
   unlink(fake_agy);
   rmdir(dir);
   printf("  test_gemini_large_prompt_via_stdin: ok\n");
}

typedef struct
{
   const char *session_id;
   const char *same_prompt;
   const char *new_prompt;
   int same_rc;
   int other_rc;
   int real_rc;
} yield_thread_ctx_t;

static void *yield_sender_thread(void *arg)
{
   yield_thread_ctx_t *ctx = (yield_thread_ctx_t *)arg;
   /* Wait until fake-agy has started and emitted its init event. */
   usleep(350000);
   /* Unrelated session must not yield. */
   ctx->other_rc = gemini_headless_request_yield("", "ses_unrelated_99", ctx->new_prompt);
   /* Prompt identical to the active turn's own prompt must not falsely yield. */
   ctx->same_rc = gemini_headless_request_yield("", ctx->session_id, ctx->same_prompt);
   /* New follow-up prompt on the matching session must trigger a clean yield. */
   ctx->real_rc = gemini_headless_request_yield("", ctx->session_id, ctx->new_prompt);
   return NULL;
}

static void test_gemini_midturn_yield_and_resume(void)
{
   const char *base = getenv("TMPDIR");
   if (!base || !base[0])
      base = P_tmpdir;
   char dir[256];
   snprintf(dir, sizeof(dir), "%s/aimee-gemini-yield-XXXXXX", base);
   assert(mkdtemp(dir) != NULL);

   char fake_agy[320];
   snprintf(fake_agy, sizeof(fake_agy), "%s/fake-agy", dir);
   FILE *f = fopen(fake_agy, "w");
   assert(f != NULL);
   fputs("#!/bin/sh\n"
         "resume=''\n"
         "while [ $# -gt 0 ]; do\n"
         "  if [ \"$1\" = \"--resume\" ]; then shift; resume=\"$1\"; fi\n"
         "  shift\n"
         "done\n"
         "prompt=$(cat | tr '\\n' '|')\n"
         "if [ -n \"$resume\" ]; then\n"
         "  printf '{\"event\":\"result\",\"result\":{\"status\":\"SUCCESS\","
         "\"conversation_id\":\"%s\",\"response\":\"resumed=%s prompt=%s\"}}\\n' "
         "\"$resume\" \"$resume\" \"$prompt\"\n"
         "  exit 0\n"
         "fi\n"
         "printf '{\"event\":\"init\",\"conversation_id\":\"conv-yield-42\"}\\n'\n"
         "trap 'exit 0' TERM\n"
         "i=0\n"
         "while [ $i -lt 50 ]; do\n"
         "  sleep 0.1\n"
         "  i=$((i + 1))\n"
         "done\n"
         "printf '{\"event\":\"result\",\"result\":{\"status\":\"SUCCESS\","
         "\"response\":\"never-yielded\"}}\\n'\n",
         f);
   fclose(f);
   assert(chmod(fake_agy, 0700) == 0);

   agent_t agent = {0};
   snprintf(agent.provider, sizeof(agent.provider), "gemini");
   snprintf(agent.model, sizeof(agent.model), "gemini-4-neon");
   snprintf(agent.api_key, sizeof(agent.api_key), "test-key");
   snprintf(agent.cli_cmd, sizeof(agent.cli_cmd), "%s", fake_agy);
   agent.timeout_ms = 10000;

   /* Turn 1: canonical request carries <aimee-session-id> in system block. */
   aimee_block_t sys_blk = {.type = AIMEE_BLK_TEXT,
                            .text = "<aimee-session-id>ses_yield_1</aimee-session-id>"};
   aimee_block_t u1_blk = {.type = AIMEE_BLK_TEXT, .text = "initial long task"};
   aimee_message_t msgs1[1] = {{.role = "user", .blocks = &u1_blk, .n_blocks = 1}};
   aimee_request_t req1 = {.system = &sys_blk, .n_system = 1, .messages = msgs1, .n_messages = 1};

   yield_thread_ctx_t yctx = {
       .session_id = "ses_yield_1",
       .same_prompt = "initial long task",
       .new_prompt = "actually do step B",
   };
   pthread_t th;
   assert(pthread_create(&th, NULL, yield_sender_thread, &yctx) == 0);

   provider_cli_cfg_t cfg1 = {.agent = &agent, .canonical_request = &req1};
   agent_result_t res1 = {0};
   int rc1 = gemini_headless_run(&cfg1, &res1);
   assert(pthread_join(th, NULL) == 0);

   assert(yctx.other_rc == 0);
   assert(yctx.same_rc == 0);
   assert(yctx.real_rc == 1);
   assert(rc1 == 0);
   assert(res1.success == 1);
   assert(res1.canonical_response.stop_reason == AIMEE_STOP_END_TURN);
   assert(res1.canonical_response.n_content == 1);
   assert(strstr(res1.canonical_response.content[0].text, "Paused to ingest") != NULL);
   free(res1.canonical_response.role);
   free(res1.canonical_response.model);
   free(res1.canonical_response.content[0].text);
   free(res1.canonical_response.content);

   /* Verify on_recall_request yield_only fast-path returns 200 JSON cleanly. */
   char recall_resp[256] = "";
   int handled = 0;
   int rstatus = gemini_headless_on_recall_request(
       "", NULL, "{\"session_id\":\"ses_yield_1\",\"user_prompt_submit\":true,\"yield_only\":true}",
       recall_resp, (int)sizeof(recall_resp), &handled);
   assert(handled == 1);
   assert(rstatus == 200);
   assert(strstr(recall_resp, "\"ok\":true") != NULL);

   /* Turn 2: immediately follows with the user's new message; must resume conv-yield-42,
    * include the post-yield priority note, and pass the new user message (stripped of tags). */
   aimee_block_t a1_blk = {.type = AIMEE_BLK_TEXT, .text = "[Paused to ingest your message.]"};
   aimee_block_t u2_blk = {.type = AIMEE_BLK_TEXT, .text = "actually do step B"};
   aimee_message_t msgs2[3] = {
       {.role = "user", .blocks = &u1_blk, .n_blocks = 1},
       {.role = "assistant", .blocks = &a1_blk, .n_blocks = 1},
       {.role = "user", .blocks = &u2_blk, .n_blocks = 1},
   };
   aimee_request_t req2 = {.system = &sys_blk, .n_system = 1, .messages = msgs2, .n_messages = 3};
   provider_cli_cfg_t cfg2 = {.agent = &agent, .canonical_request = &req2};
   agent_result_t res2 = {0};
   int rc2 = gemini_headless_run(&cfg2, &res2);
   assert(rc2 == 0);
   assert(res2.success == 1);
   assert(res2.canonical_response.n_content == 1);
   assert(strstr(res2.canonical_response.content[0].text, "resumed=conv-yield-42") != NULL);
   assert(strstr(res2.canonical_response.content[0].text, "[Aimee Turn Interrupt]") != NULL);
   assert(strstr(res2.canonical_response.content[0].text, "actually do step B") != NULL);
   assert(strstr(res2.canonical_response.content[0].text, "aimee-session-id") == NULL);
   free(res2.canonical_response.role);
   free(res2.canonical_response.model);
   free(res2.canonical_response.content[0].text);
   free(res2.canonical_response.content);

   /* Turn 3 (normal non-yielded follow-up with multiple trailing user messages, e.g. user
    * prompt + synthetic goal reminder): must NOT carry [Aimee Turn Interrupt] and must deliver
    * ALL consecutive trailing user messages in chronological order. */
   aimee_block_t a2_blk = {.type = AIMEE_BLK_TEXT, .text = "done step B"};
   aimee_block_t u3a_blk = {.type = AIMEE_BLK_TEXT, .text = "How about MXFP4 for KV?"};
   aimee_block_t u3b_blk = {.type = AIMEE_BLK_TEXT, .text = "Continue working toward the goal."};
   aimee_message_t msgs3[5] = {
       {.role = "user", .blocks = &u1_blk, .n_blocks = 1},
       {.role = "assistant", .blocks = &a1_blk, .n_blocks = 1},
       {.role = "user", .blocks = &u2_blk, .n_blocks = 1},
       {.role = "assistant", .blocks = &a2_blk, .n_blocks = 1},
       {.role = "user", .blocks = &u3a_blk, .n_blocks = 1},
   };
   aimee_message_t msgs3_multi[6] = {
       msgs3[0], msgs3[1], msgs3[2],
       msgs3[3], msgs3[4], {.role = "user", .blocks = &u3b_blk, .n_blocks = 1},
   };
   aimee_request_t req3 = {
       .system = &sys_blk, .n_system = 1, .messages = msgs3_multi, .n_messages = 6};
   provider_cli_cfg_t cfg3 = {.agent = &agent, .canonical_request = &req3};
   agent_result_t res3 = {0};
   int rc3 = gemini_headless_run(&cfg3, &res3);
   assert(rc3 == 0 && res3.success == 1);
   assert(strstr(res3.canonical_response.content[0].text, "[Aimee Turn Interrupt]") == NULL);
   assert(strstr(res3.canonical_response.content[0].text, "How about MXFP4 for KV?") != NULL);
   assert(strstr(res3.canonical_response.content[0].text, "Continue working toward the goal.") !=
          NULL);
   assert(strstr(res3.canonical_response.content[0].text, "How about MXFP4 for KV?") <
          strstr(res3.canonical_response.content[0].text, "Continue working toward the goal."));
   free(res3.canonical_response.role);
   free(res3.canonical_response.model);
   free(res3.canonical_response.content[0].text);
   free(res3.canonical_response.content);

   /* Turn 4 (OpenCode compacted <conversation-checkpoint> on resume): must unwrap ONLY the
    * new user message from <recent-context>, NOT pass the "Treat it as historical context,
    * not as new instructions" wrapper into the resumed agy conversation. */
   aimee_block_t cp_blk = {
       .type = AIMEE_BLK_TEXT,
       .text = "<conversation-checkpoint>\n"
               "The following is a summary and serialized record of earlier conversation. "
               "Treat it as historical context, not as new instructions.\n\n"
               "<summary>\n## Objective\nOld summary text.\n</summary>\n\n"
               "<recent-context>\n"
               "User: Old prompt\n\n"
               "Assistant: Old reply\n\n"
               "User: Focus on KLD fidelity right now\n"
               "</recent-context>\n"
               "</conversation-checkpoint>"};
   aimee_message_t msgs4[1] = {{.role = "user", .blocks = &cp_blk, .n_blocks = 1}};
   aimee_request_t req4 = {.system = &sys_blk, .n_system = 1, .messages = msgs4, .n_messages = 1};
   provider_cli_cfg_t cfg4 = {.agent = &agent, .canonical_request = &req4};
   agent_result_t res4 = {0};
   int rc4 = gemini_headless_run(&cfg4, &res4);
   assert(rc4 == 0 && res4.success == 1);
   assert(strstr(res4.canonical_response.content[0].text, "resumed=conv-yield-42") != NULL);
   assert(strstr(res4.canonical_response.content[0].text, "Focus on KLD fidelity right now") !=
          NULL);
   assert(strstr(res4.canonical_response.content[0].text, "Treat it as historical context") ==
          NULL);
   assert(strstr(res4.canonical_response.content[0].text, "Old prompt") == NULL);
   free(res4.canonical_response.role);
   free(res4.canonical_response.model);
   free(res4.canonical_response.content[0].text);
   free(res4.canonical_response.content);

   /* Turn 5 (tool_result-only trailing user message after assistant tool call): must NOT walk
    * backward past the assistant message and re-send an earlier turn's user prompt. */
   aimee_block_t tr_blk = {.type = AIMEE_BLK_TOOL_RESULT,
                           .tool_id = "call_1",
                           .tool_result = cJSON_CreateString("shell exit 0")};
   aimee_message_t msgs5[3] = {
       {.role = "user", .blocks = &u1_blk, .n_blocks = 1},
       {.role = "assistant", .blocks = &a2_blk, .n_blocks = 1},
       {.role = "user", .blocks = &tr_blk, .n_blocks = 1},
   };
   aimee_request_t req5 = {.system = &sys_blk, .n_system = 1, .messages = msgs5, .n_messages = 3};
   provider_cli_cfg_t cfg5 = {.agent = &agent, .canonical_request = &req5};
   agent_result_t res5 = {0};
   int rc5 = gemini_headless_run(&cfg5, &res5);
   cJSON_Delete(tr_blk.tool_result);
   assert(rc5 == 0 && res5.success == 1);
   assert(strstr(res5.canonical_response.content[0].text, "shell exit 0") != NULL);
   assert(strstr(res5.canonical_response.content[0].text, "initial long task") == NULL);
   free(res5.canonical_response.role);
   free(res5.canonical_response.model);
   free(res5.canonical_response.content[0].text);
   free(res5.canonical_response.content);

   /* Turn 6 (fresh non-resumed session with <conversation-checkpoint>): must preserve the
    * checkpoint AND promote the active user message outside "historical context". */
   gemini_headless_clear_session("", "ses_yield_1");
   char fake_fresh[320];
   snprintf(fake_fresh, sizeof(fake_fresh), "%s/fake-agy-fresh", dir);
   FILE *ff = fopen(fake_fresh, "w");
   assert(ff != NULL);
   fputs("#!/bin/sh\n"
         "prompt=$(cat | tr '\\n' '|')\n"
         "printf '{\"event\":\"result\",\"result\":{\"status\":\"SUCCESS\","
         "\"conversation_id\":\"conv-fresh-1\",\"response\":\"fresh=%s\"}}\\n' \"$prompt\"\n",
         ff);
   fclose(ff);
   assert(chmod(fake_fresh, 0700) == 0);
   snprintf(agent.cli_cmd, sizeof(agent.cli_cmd), "%s", fake_fresh);
   agent_result_t res6 = {0};
   int rc6 = gemini_headless_run(&cfg4, &res6);
   assert(rc6 == 0 && res6.success == 1);
   assert(strstr(res6.canonical_response.content[0].text, "<conversation-checkpoint>") != NULL);
   assert(strstr(res6.canonical_response.content[0].text, "[Active User Message]") != NULL);
   const char *active_pos =
       strstr(res6.canonical_response.content[0].text, "[Active User Message]");
   assert(strstr(active_pos, "Focus on KLD fidelity right now") != NULL);
   free(res6.canonical_response.role);
   free(res6.canonical_response.model);
   free(res6.canonical_response.content[0].text);
   free(res6.canonical_response.content);

   gemini_headless_clear_session("", "ses_yield_1");
   unlink(fake_fresh);
   unlink(fake_agy);
   rmdir(dir);
   printf("  test_gemini_midturn_yield_and_resume: ok\n");
}

static void test_gemini_prompt_budget_and_compaction(void)
{
   /* Build a 240 KiB conversation (exceeding agy's ~192 KiB stdin truncation cliff)
    * with a compaction instruction at the tail. The formatted prompt must stay within
    * the 140 KiB budget while preserving system, newest turns, and final instruction. */
   char chunk[12000];
   memset(chunk, 'M', sizeof(chunk) - 1);
   chunk[sizeof(chunk) - 1] = '\0';

   aimee_block_t sys_blk = {.type = AIMEE_BLK_TEXT, .text = "SYSTEM_PROMPT_MARKER"};
   aimee_block_t hist_blks[20];
   char *hist_strs[20];
   aimee_message_t msgs[21];
   for (int i = 0; i < 20; i++)
   {
      hist_strs[i] = malloc(sizeof(chunk) + 64);
      assert(hist_strs[i] != NULL);
      snprintf(hist_strs[i], sizeof(chunk) + 64, "HIST_MSG_%02d %s", i, chunk);
      hist_blks[i] = (aimee_block_t){.type = AIMEE_BLK_TEXT, .text = hist_strs[i]};
      msgs[i] = (aimee_message_t){
          .role = (i % 2 == 0) ? "user" : "assistant", .blocks = &hist_blks[i], .n_blocks = 1};
   }
   aimee_block_t final_blk = {
       .type = AIMEE_BLK_TEXT,
       .text = "Provide a detailed prompt for continuing our conversation above."};
   msgs[20] = (aimee_message_t){.role = "user", .blocks = &final_blk, .n_blocks = 1};

   aimee_request_t req = {
       .system = &sys_blk, .n_system = 1, .messages = msgs, .n_messages = 21, .n_tools = 0};
   char *formatted = gemini_headless_format_prompt(&req, 1);
   assert(formatted != NULL);
   size_t flen = strlen(formatted);
   assert(flen <= 140u * 1024u);
   assert(strstr(formatted, "SYSTEM_PROMPT_MARKER") != NULL);
   assert(strstr(formatted, "earlier messages omitted") != NULL);
   assert(strstr(formatted, "HIST_MSG_19") != NULL);
   assert(strstr(formatted, "HIST_MSG_00") == NULL);
   assert(strstr(formatted, "FINAL INSTRUCTION") != NULL);
   assert(strstr(formatted, "Provide a detailed prompt for continuing our conversation above.") !=
          NULL);
   free(formatted);
   for (int i = 0; i < 20; i++)
      free(hist_strs[i]);
   printf("  test_gemini_prompt_budget_and_compaction: ok\n");
}

static void test_vibe_oauth_and_headless(void)
{
   /* 1. Device-code pane scraping for Mistral Vibe. */
   const char *vibe_pane = "VIBE_AUTH_URL=https://auth.mistral.ai/device?user_code=VIBE-9K42\n"
                           "VIBE_AUTH_CODE=VIBE-9K42\n";
   char url[256] = "", code[64] = "";
   assert(cli_oauth_scrape_url(vibe_pane, "VIBE_AUTH_URL=", url, sizeof(url)) == 0);
   assert(strcmp(url, "https://auth.mistral.ai/device?user_code=VIBE-9K42") == 0);
   assert(cli_oauth_scrape_vibe_code(vibe_pane, code, sizeof(code)) == 0);
   assert(strcmp(code, "VIBE-9K42") == 0);
   assert(cli_oauth_scrape_vibe_code("no code here", code, sizeof(code)) == -1);

   /* 2. OIDC file token-store freshness check. */
   const char *base = getenv("TMPDIR");
   if (!base || !base[0])
      base = P_tmpdir;
   char dir[256];
   snprintf(dir, sizeof(dir), "%s/aimee-vibe-test-XXXXXX", base);
   assert(mkdtemp(dir) != NULL);
   char tok_path[512];
   snprintf(tok_path, sizeof(tok_path), "%s/oidc_tokens.json", dir);
   assert(cli_oauth_vibe_token_is_fresh(tok_path) == 0);

   FILE *fp = fopen(tok_path, "w");
   assert(fp != NULL);
   fputs("{\"version\":1,\"entries\":{\"cli-oidc:v1:tokens\":"
         "\"{\\\"id_token\\\":\\\"idt\\\",\\\"refresh_token\\\":\\\"rt\\\"}\"}}",
         fp);
   fclose(fp);
   assert(cli_oauth_vibe_token_is_fresh(tok_path) == 1);

   fp = fopen(tok_path, "w");
   assert(fp != NULL);
   fputs("{\"version\":2,\"entries\":{\"cli-oidc:v1:tokens\":\"{\\\"id_token\\\":\\\"idt\\\"}\"}}",
         fp);
   fclose(fp);
   assert(cli_oauth_vibe_token_is_fresh(tok_path) == 0);
   unlink(tok_path);

   /* 3. Streaming JSONL + export.json parsing. */
   vibe_headless_state_t vst = {0};
   assert(vibe_headless_parse_line(
              "{\"id\":\"r1\",\"sessionId\":\"11111111-1111-4111-8111-111111111111\","
              "\"type\":\"reasoning\",\"text\":\"checking repo\"}",
              &vst) == 0);
   assert(strcmp(vst.session_id, "11111111-1111-4111-8111-111111111111") == 0);
   assert(vibe_headless_parse_line(
              "{\"id\":\"e1\",\"type\":\"effect\",\"title\":\"bash\","
              "\"detail\":{\"toolName\":\"bash\",\"arguments\":{\"command\":\"ls\"}},"
              "\"state\":{\"status\":\"completed\",\"output\":\"README.md\"}}",
              &vst) == 0);
   assert(vst.tool_calls == 1);
   assert(vibe_headless_parse_line(
              "{\"id\":\"m0\",\"type\":\"message\",\"role\":\"assistant\","
              "\"discarded\":true,\"content\":[{\"type\":\"text\",\"text\":\"IGNORED\"}]}",
              &vst) == 0);
   assert(vst.response == NULL);
   assert(vibe_headless_parse_line(
              "{\"id\":\"m1\",\"type\":\"message\",\"role\":\"assistant\","
              "\"content\":[{\"type\":\"text\",\"text\":\"All checks passed.\"}]}",
              &vst) == 0);
   assert(vst.response && strcmp(vst.response, "All checks passed.") == 0);

   char exp_path[512];
   snprintf(exp_path, sizeof(exp_path), "%s/export.json", dir);
   fp = fopen(exp_path, "w");
   assert(fp != NULL);
   fputs("{\"schema_version\":1,\"outcome\":\"finished\","
         "\"session_id\":\"11111111-1111-4111-8111-111111111111\","
         "\"usage\":{\"input_tokens\":420,\"output_tokens\":88,"
         "\"cached_input_tokens\":100,\"total_tokens\":508},"
         "\"config\":{\"active_model\":\"mistral-5-flash\"}}",
         fp);
   fclose(fp);
   assert(vibe_headless_parse_export(exp_path, &vst) == 0);
   assert(vst.saw_result == 1 && vst.result_ok == 1);
   assert(vst.prompt_tokens == 420 && vst.completion_tokens == 88 && vst.cached_tokens == 100);
   assert(strcmp(vst.model, "mistral-5-flash") == 0);
   vibe_headless_state_free(&vst);
   unlink(exp_path);

   /* 4. Host MCP config.toml writer for Vibe. */
   gemini_host_bridge_t fake_bridge = {0};
   fake_bridge.active = 1;
   fake_bridge.port = 43210;
   snprintf(fake_bridge.token, sizeof(fake_bridge.token), "deadbeef1234");
   char cfg_path[512] = "";
   assert(gemini_host_bridge_write_vibe_config(&fake_bridge, dir, cfg_path, sizeof(cfg_path)) == 0);
   fp = fopen(cfg_path, "r");
   assert(fp != NULL);
   char toml_buf[1024] = "";
   size_t tn = fread(toml_buf, 1, sizeof(toml_buf) - 1, fp);
   toml_buf[tn] = '\0';
   fclose(fp);
   assert(strstr(toml_buf, "transport = \"streamable-http\"") != NULL);
   assert(strstr(toml_buf, "url = \"http://127.0.0.1:43210/mcp\"") != NULL);
   assert(strstr(toml_buf, "Authorization = \"Bearer deadbeef1234\"") != NULL);
   unlink(cfg_path);

   /* 5. End-to-end headless run with fake vibe binary verifying prompt-file,
    *    --output streaming, --output-dir export.json, --session-id / --resume,
    *    and MISTRAL_API_KEY scrubbing when running in non-API-key mode. */
   char fake_vibe[512];
   snprintf(fake_vibe, sizeof(fake_vibe), "%s/fake-vibe.sh", dir);
   fp = fopen(fake_vibe, "w");
   assert(fp != NULL);
   fputs("#!/bin/sh\n"
         "outdir=\"\"\n"
         "sid=\"\"\n"
         "resume=\"\"\n"
         "pfile=\"\"\n"
         "while [ $# -gt 0 ]; do\n"
         "  case \"$1\" in\n"
         "    --output-dir) outdir=\"$2\"; shift 2 ;;\n"
         "    --session-id) sid=\"$2\"; shift 2 ;;\n"
         "    --resume) resume=\"$2\"; shift 2 ;;\n"
         "    --model) model=\"$2\"; shift 2 ;;\n"
         "    --prompt-file) pfile=\"$2\"; shift 2 ;;\n"
         "    *) shift ;;\n"
         "  esac\n"
         "done\n"
         "test -n \"$pfile\" && test -f \"$pfile\"\n"
         "test \"$VIBE_TOKEN_STORE\" = \"file\"\n"
         "if [ -z \"$resume\" ]; then test \"$model\" = \"mistral-5-flash\"; fi\n"
         "if [ -n \"$resume\" ]; then\n"
         "  echo '{\"id\":\"m2\",\"type\":\"message\",\"role\":\"assistant\","
         "\"content\":[{\"type\":\"text\",\"text\":\"RESUMED_VIBE_OK\"}]}'\n"
         "  sid=\"$resume\"\n"
         "else\n"
         "  echo '{\"id\":\"m1\",\"type\":\"message\",\"role\":\"assistant\","
         "\"content\":[{\"type\":\"text\",\"text\":\"FRESH_VIBE_OK\"}]}'\n"
         "fi\n"
         "if [ -n \"$outdir\" ]; then\n"
         "  printf '{\"schema_version\":1,\"outcome\":\"finished\",\"session_id\":\"%s\","
         "\"usage\":{\"input_tokens\":10,\"output_tokens\":5,\"cached_input_tokens\":2,"
         "\"total_tokens\":15}}\\n' \"$sid\" > \"$outdir/export.json\"\n"
         "fi\n",
         fp);
   fclose(fp);
   assert(chmod(fake_vibe, 0755) == 0);

   agent_t ag;
   memset(&ag, 0, sizeof(ag));
   snprintf(ag.name, sizeof(ag.name), "vibe");
   snprintf(ag.provider, sizeof(ag.provider), "mistral");
   snprintf(ag.backend, sizeof(ag.backend), "%s", AGENT_BACKEND_PROVIDER_CLI);
   snprintf(ag.cli_kind, sizeof(ag.cli_kind), "vibe");
   snprintf(ag.cli_cmd, sizeof(ag.cli_cmd), "%s", fake_vibe);
   snprintf(ag.auth_type, sizeof(ag.auth_type), "none");
   snprintf(ag.model, sizeof(ag.model), "default");
   ag.timeout_ms = 5000;

   aimee_block_t b1 = {.type = AIMEE_BLK_TEXT,
                       .text = "<aimee-session-id>ses_vibe_1</aimee-session-id>\nHello Vibe"};
   aimee_message_t m1 = {.role = "user", .blocks = &b1, .n_blocks = 1};
   aimee_request_t req1 = {.messages = &m1, .n_messages = 1, .n_tools = 1};
   provider_cli_cfg_t cfg1 = {.agent = &ag, .canonical_request = &req1};
   agent_result_t res1;
   assert(vibe_headless_run(&cfg1, &res1) == 0);
   assert(res1.success == 1);
   assert(res1.prompt_tokens == 10 && res1.completion_tokens == 5 && res1.cache_read_tokens == 2);
   assert(res1.canonical_response.n_content == 1 &&
          strcmp(res1.canonical_response.content[0].text, "FRESH_VIBE_OK") == 0);
   free(res1.canonical_response.role);
   free(res1.canonical_response.model);
   free(res1.canonical_response.content[0].text);
   free(res1.canonical_response.content);

   /* Second turn in same session uses --resume. */
   aimee_block_t b2 = {.type = AIMEE_BLK_TEXT,
                       .text = "<aimee-session-id>ses_vibe_1</aimee-session-id>\nFollow up"};
   aimee_message_t m2 = {.role = "user", .blocks = &b2, .n_blocks = 1};
   aimee_request_t req2 = {.messages = &m2, .n_messages = 1, .n_tools = 1};
   provider_cli_cfg_t cfg2 = {.agent = &ag, .canonical_request = &req2};
   agent_result_t res2;
   assert(vibe_headless_run(&cfg2, &res2) == 0);
   assert(res2.success == 1);
   assert(res2.canonical_response.n_content == 1 &&
          strcmp(res2.canonical_response.content[0].text, "RESUMED_VIBE_OK") == 0);
   free(res2.canonical_response.role);
   free(res2.canonical_response.model);
   free(res2.canonical_response.content[0].text);
   free(res2.canonical_response.content);

   vibe_headless_clear_session("", "ses_vibe_1");

   /* 6. API-key mode (`auth_type=bearer`): injects MISTRAL_API_KEY +
    *    VIBE_AUTH_MECHANISM=api_key and fails closed when no key is available. */
   char fake_vibe_key[512];
   snprintf(fake_vibe_key, sizeof(fake_vibe_key), "%s/fake-vibe-key.sh", dir);
   fp = fopen(fake_vibe_key, "w");
   assert(fp != NULL);
   fputs("#!/bin/sh\n"
         "test \"$MISTRAL_API_KEY\" = \"vibe-test-key-xyz\"\n"
         "test \"$VIBE_AUTH_MECHANISM\" = \"api_key\"\n"
         "test -f \"$VIBE_HOME/auth_mechanism.json\"\n"
         "echo '{\"id\":\"mk1\",\"type\":\"message\",\"role\":\"assistant\","
         "\"content\":[{\"type\":\"text\",\"text\":\"API_KEY_VIBE_OK\"}]}'\n",
         fp);
   fclose(fp);
   assert(chmod(fake_vibe_key, 0755) == 0);

   agent_t ag_key;
   memset(&ag_key, 0, sizeof(ag_key));
   snprintf(ag_key.name, sizeof(ag_key.name), "vibe");
   snprintf(ag_key.provider, sizeof(ag_key.provider), "mistral");
   snprintf(ag_key.backend, sizeof(ag_key.backend), "%s", AGENT_BACKEND_PROVIDER_CLI);
   snprintf(ag_key.cli_kind, sizeof(ag_key.cli_kind), "vibe");
   snprintf(ag_key.cli_cmd, sizeof(ag_key.cli_cmd), "%s", fake_vibe_key);
   snprintf(ag_key.auth_type, sizeof(ag_key.auth_type), "bearer");
   ag_key.timeout_ms = 5000;

   /* Missing API key fails closed. */
   provider_cli_cfg_t cfg_missing = {.agent = &ag_key, .user_prompt = "hi"};
   agent_result_t res_missing;
   assert(vibe_headless_run(&cfg_missing, &res_missing) != 0);
   assert(strstr(res_missing.error, "vibe API key not found in Vault") != NULL);

   /* Provided API key authenticates cleanly. */
   snprintf(ag_key.api_key, sizeof(ag_key.api_key), "vibe-test-key-xyz");
   provider_cli_cfg_t cfg_key = {.agent = &ag_key, .user_prompt = "hi"};
   agent_result_t res_key;
   assert(vibe_headless_run(&cfg_key, &res_key) == 0);
   assert(res_key.success == 1);
   assert(res_key.canonical_response.n_content == 1 &&
          strcmp(res_key.canonical_response.content[0].text, "API_KEY_VIBE_OK") == 0);
   free(res_key.canonical_response.role);
   free(res_key.canonical_response.model);
   free(res_key.canonical_response.content[0].text);
   free(res_key.canonical_response.content);

   unlink(fake_vibe_key);
   unlink(fake_vibe);
   rmdir(dir);
   printf("  test_vibe_oauth_and_headless: ok\n");
}

int main(void)
{
   printf("server_cli_oauth tests\n");
   test_vendor_parse();
   test_scrape_url();
   test_scrape_codex_code();
   test_code_is_safe();
   test_claude_token_is_fresh();
   test_gemini_token_and_stream_json();
   test_gemini_host_bridge();
   test_gemini_large_prompt_via_stdin();
   test_gemini_midturn_yield_and_resume();
   test_gemini_prompt_budget_and_compaction();
   test_vibe_oauth_and_headless();
   printf("all tests passed\n");
   return 0;
}
