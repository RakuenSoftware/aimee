#include "server/server_chatlog_synth.h"

#include "cJSON.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_tmp_home[256];

const char *aimee_home(void)
{
   return g_tmp_home;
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
}

int main(void)
{
   const char *base = getenv("TMPDIR");
   if (!base || !base[0])
      base = P_tmpdir;
   snprintf(g_tmp_home, sizeof(g_tmp_home), "%s/aimee-test-chatlog-synth-%d", base, (int)getpid());
   mkdir(g_tmp_home, 0700);
   test_noise_filter();
   test_render_turns_whole_session();
   test_parse_output();
   test_http_enqueue_and_status();
   printf("test_chatlog_synth: OK\n");
   return 0;
}
