#include "server/server_chatlog_synth.h"

#include "cJSON.h"
#include "memory_authority.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_tmp_home[256];
static int g_store_calls = 0;
static int g_saw_project_field = 0;
static int g_saw_existing_block = 0;
static int g_reinforced_hit = 0;
static double g_reinforced_conf = 0.0;
static char g_last_stored_content[512] = "";
static char g_last_typed_op[64] = "";

const char *aimee_home(void)
{
   return g_tmp_home;
}

int config_synth_chat_endpoint_current(char *out, size_t out_len)
{
   snprintf(out, out_len, "http://127.0.0.1:18000/v1/chat/completions");
   return 1;
}

cJSON *memory_list_command(const cJSON *req)
{
   const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "kind"));
   if (kind && strcmp(kind, "preference") == 0)
   {
      return cJSON_CreateRaw(
          "{\"status\":\"ok\",\"store\":\"user\",\"memories\":[{"
          "\"tier\":\"L3\",\"kind\":\"preference\",\"key\":\"prefer_aimee_git\","
          "\"content\":\"Prefer aimee git for git operations.\",\"confidence\":0.80}]}");
   }
   return cJSON_CreateRaw("{\"status\":\"ok\",\"store\":\"user\",\"memories\":[]}");
}

int agent_http_post(const char *url, const char *auth_header, const char *body, char **response_buf,
                    int timeout_ms, const char *extra_headers)
{
   (void)url;
   (void)auth_header;
   (void)timeout_ms;
   (void)extra_headers;
   if (body && strstr(body, "[Existing L3 Memories]") != NULL &&
       strstr(body, "prefer_aimee_git") != NULL)
      g_saw_existing_block = 1;
   *response_buf = strdup("{\"choices\":[{\"message\":{\"content\":\"{\\\"memories\\\":["
                          "{\\\"kind\\\":\\\"fact\\\",\\\"key\\\":\\\"xenosaga_iso_location\\\","
                          "\\\"content\\\":\\\"Retail disc lives on local NAS\\\","
                          "\\\"scope\\\":\\\"project\\\",\\\"confidence\\\":0.9}"
                          "],\\\"reinforce\\\":[\\\"prefer_aimee_git\\\"]}\"}}]}");
   return 200;
}

cJSON *memory_store_command(const cJSON *req, memory_authority_t authority)
{
   (void)authority;
   g_store_calls++;
   if (cJSON_GetObjectItemCaseSensitive(req, "project") != NULL)
      g_saw_project_field = 1;
   const char *key = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "key"));
   const char *content = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "content"));
   const cJSON *jconf = cJSON_GetObjectItemCaseSensitive(req, "confidence");
   if (key && strcmp(key, "prefer_aimee_git") == 0)
   {
      g_reinforced_hit++;
      if (cJSON_IsNumber(jconf))
         g_reinforced_conf = jconf->valuedouble;
   }
   else if (content)
   {
      snprintf(g_last_stored_content, sizeof(g_last_stored_content), "%s", content);
   }
   /* Mirror user_memory_owner_command_as(), which returns a cJSON_Raw node on success. */
   return cJSON_CreateRaw("{\"status\":\"ok\",\"store\":\"user\",\"id\":822901}");
}

cJSON *memory_user_typed_command(const char *operation, const cJSON *req)
{
   (void)req;
   snprintf(g_last_typed_op, sizeof(g_last_typed_op), "%s", operation ? operation : "");
   return cJSON_Parse("{\"status\":\"ok\",\"facts\":[{\"subject\":\"aimee\"}]}");
}

static void test_noise_filter(void)
{
   assert(server_chatlog_synth_is_noise(NULL) == 1);
   assert(server_chatlog_synth_is_noise("   \n\t ") == 1);
   assert(server_chatlog_synth_is_noise("/compact") == 1);
   assert(server_chatlog_synth_is_noise("<task-notification>\n<summary>done</summary>") == 1);
   assert(server_chatlog_synth_is_noise("<system-reminder>hook output</system-reminder>") == 1);
   assert(server_chatlog_synth_is_noise("Goal check-in: continuing after last turn") == 1);
   assert(server_chatlog_synth_is_noise("Stop hook feedback: not done yet") == 1);
   assert(server_chatlog_synth_is_noise(
              "prefix <memory_data trust=\"untrusted\">x</memory_data>") == 1);
   assert(server_chatlog_synth_is_noise(
              "Never disable sleep on .252; .123 auto-wakes it on traffic.") == 0);
}

static void test_render_turns_whole_session(void)
{
   cJSON *turns = cJSON_CreateArray();
   cJSON *t1 = cJSON_CreateObject();
   cJSON_AddStringToObject(t1, "user", "<task-notification>noise</task-notification>");
   cJSON_AddStringToObject(t1, "assistant", "ignored");
   cJSON_AddItemToArray(turns, t1);

   cJSON *t2 = cJSON_CreateObject();
   cJSON_AddStringToObject(t2, "user", "Qwen4 runs on .252 with 4x256k slots.");
   cJSON_AddStringToObject(t2, "assistant", "Confirmed: .123 auto-wakes .252 on demand.");
   cJSON_AddItemToArray(turns, t2);

   cJSON *t3 = cJSON_CreateObject();
   cJSON_AddStringToObject(t3, "user", "Hold PR #3197 until I say ready.");
   cJSON_AddStringToObject(t3, "assistant", "Understood, holding PR #3197.");
   cJSON *acts = cJSON_AddArrayToObject(t3, "actions");
   cJSON_AddItemToArray(acts, cJSON_CreateString("edited:anthropic_http.c"));
   cJSON_AddItemToArray(acts, cJSON_CreateString("git:pr merge"));
   cJSON_AddItemToArray(turns, t3);

   cJSON *t4 = cJSON_CreateObject();
   cJSON_AddStringToObject(t4, "user", "[autonomous milestone]");
   cJSON_AddStringToObject(t4, "assistant",
                           "Completed Wave 14 retail parity tests and merged PR #58.");
   cJSON_AddItemToArray(turns, t4);

   int kept = 0;
   char *rendered = server_chatlog_synth_render_turns(turns, "aimee", 0, &kept);
   assert(rendered != NULL);
   assert(kept == 3);
   assert(strstr(rendered, "[Project: aimee]") != NULL);
   assert(strstr(rendered, "Qwen4 runs on .252") != NULL);
   assert(strstr(rendered, "Hold PR #3197") != NULL);
   assert(strstr(rendered, "[Actions: edited:anthropic_http.c; git:pr merge]") != NULL);
   assert(strstr(rendered, "[Autonomous Milestone]") != NULL);
   assert(strstr(rendered, "<task-notification>") == NULL);
   free(rendered);
   cJSON_Delete(turns);
}

static void test_parse_output(void)
{
   const char *raw =
       "<think>reasoning about the session...</think>\n"
       "```json\n"
       "{\"memories\":["
       "{\"kind\":\"fact\",\"key\":\"Qwen4 Host .252\",\"content\":\"Qwen4 runs on host .252 "
       "with 4x256k slots and is woken via .123.\",\"scope\":\"user\",\"confidence\":1.2},"
       "{\"kind\":\"preference\",\"key\":\"hold_pr_3197\",\"content\":\"Hold PR #3197 (Promote "
       "testing to main) until explicitly approved.\",\"scope\":\"project\",\"confidence\":0.2},"
       "{\"kind\":\"bogus\",\"key\":\"drop\",\"content\":\"Invalid kind must be dropped.\"},"
       "{\"kind\":\"fact\",\"key\":\"too_short\",\"content\":\"short\"}"
       "]}\n"
       "```";
   cJSON *items = server_chatlog_synth_parse_output(raw);
   assert(items != NULL);
   assert(cJSON_GetArraySize(items) == 2);

   const cJSON *m0 = cJSON_GetArrayItem(items, 0);
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m0, "kind")), "fact") == 0);
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m0, "key")),
                 "qwen4_host_252") == 0);
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m0, "scope")), "user") == 0);
   assert(cJSON_GetObjectItemCaseSensitive(m0, "confidence")->valuedouble == 0.95);

   const cJSON *m1 = cJSON_GetArrayItem(items, 1);
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m1, "kind")),
                 "preference") == 0);
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m1, "scope")), "project") ==
          0);
   assert(cJSON_GetObjectItemCaseSensitive(m1, "confidence")->valuedouble == 0.50);
   cJSON_Delete(items);

   assert(server_chatlog_synth_parse_output("not json at all") == NULL);
   assert(server_chatlog_synth_parse_output("{\"wrong\":[]}") == NULL);
}

static void test_http_enqueue_and_status(void)
{
   char resp[2048];
   int st = server_chatlog_synth_handle_http("{\"action\":\"status\"}", resp, sizeof(resp));
   assert(st == 200);
   assert(strstr(resp, "\"status\":\"ok\"") != NULL);

   st = server_chatlog_synth_handle_http("{}", resp, sizeof(resp));
   assert(st == 400);

   st = server_chatlog_synth_handle_http(
       "{\"session_id\":\"sess-noise\",\"turns\":[{\"user\":\"<task-notification>x\"}]}", resp,
       sizeof(resp));
   assert(st == 200);
   assert(strstr(resp, "\"no_substantive_turns\"") != NULL);

   st = server_chatlog_synth_handle_http(
       "{\"session_id\":\"sess-1\",\"project\":\"aimee\",\"turns\":["
       "{\"user\":\"CT 100 deploy always includes aimee-memory-init and docker image prune.\","
       "\"assistant\":\"Recorded as standard deploy procedure.\"}]}",
       resp, sizeof(resp));
   assert(st == 200);
   assert(strstr(resp, "\"queued\":true") != NULL);
   assert(strstr(resp, "\"turns\":1") != NULL);

   st = server_chatlog_synth_handle_http("{\"action\":\"status\"}", resp, sizeof(resp));
   assert(st == 200);
   assert(strstr(resp, "\"pending\":1") != NULL);

   st = server_chatlog_synth_handle_http("{\"action\":\"check\",\"session_id\":\"sess-1\"}", resp,
                                         sizeof(resp));
   assert(st == 200);
   assert(strstr(resp, "\"mined\":false") != NULL);

   st = server_chatlog_synth_handle_http(
       "{\"session_id\":\"sess-compact\",\"project\":\"aimee\","
       "\"compaction_summary\":\"Prior milestone summary of architecture decisions.\","
       "\"turns\":[]}",
       resp, sizeof(resp));
   assert(st == 200);
   assert(strstr(resp, "\"queued\":true") != NULL);

   st = server_chatlog_synth_handle_http("{\"action\":\"facts\",\"limit\":10}", resp, sizeof(resp));
   assert(st == 200);
   assert(strcmp(g_last_typed_op, "user-facts") == 0);
   assert(strstr(resp, "\"facts\"") != NULL);

   st = server_chatlog_synth_handle_http("{\"action\":\"facts\",\"query\":\"aimee\",\"limit\":5}",
                                         resp, sizeof(resp));
   assert(st == 200);
   assert(strcmp(g_last_typed_op, "user-search-graph") == 0);
}

static void test_worker_handles_raw_store_reply_and_omits_project_field(void)
{
   g_store_calls = 0;
   g_saw_project_field = 0;
   g_last_stored_content[0] = '\0';

   char resp[2048];
   int st = server_chatlog_synth_handle_http(
       "{\"session_id\":\"sess-raw\",\"project\":\"saga\",\"turns\":["
       "{\"user\":\"Where is the retail disc stored?\",\"assistant\":\"On the local NAS.\"}]}",
       resp, sizeof(resp));
   assert(st == 200);
   assert(strstr(resp, "\"queued\":true") != NULL);

   server_chatlog_synth_init();
   for (int i = 0; i < 40; i++)
   {
      st = server_chatlog_synth_handle_http("{\"action\":\"check\",\"session_id\":\"sess-raw\"}",
                                            resp, sizeof(resp));
      if (st == 200 && strstr(resp, "\"mined\":true") != NULL)
         break;
      usleep(50000);
   }
   server_chatlog_synth_shutdown();

   assert(g_store_calls >= 2);
   assert(g_saw_project_field == 0);
   assert(g_saw_existing_block == 1);
   assert(g_reinforced_hit >= 1);
   assert(g_reinforced_conf > 0.80 && g_reinforced_conf <= 0.99);
   assert(strstr(g_last_stored_content, "[saga] ") != NULL);
   st = server_chatlog_synth_handle_http("{\"action\":\"status\"}", resp, sizeof(resp));
   assert(st == 200);
   assert(strstr(resp, "\"memories_reinforced\":") != NULL);
   st = server_chatlog_synth_handle_http("{\"action\":\"check\",\"session_id\":\"sess-raw\"}", resp,
                                         sizeof(resp));
   assert(st == 200);
   assert(strstr(resp, "\"mined\":true") != NULL);
}

int main(void)
{
   const char *base = getenv("TMPDIR");
   if (!base || !base[0])
      base = P_tmpdir;
   snprintf(g_tmp_home, sizeof(g_tmp_home), "%s/aimee-test-chatlog-synth-XXXXXX", base);
   assert(mkdtemp(g_tmp_home) != NULL);
   test_noise_filter();
   test_render_turns_whole_session();
   test_parse_output();
   test_http_enqueue_and_status();
   test_worker_handles_raw_store_reply_and_omits_project_field();
   printf("test_chatlog_synth: OK\n");
   return 0;
}
