/* test_response_completion_stage.c -- C adapter contract for the universal
 * completion gate (whose transcript analysis and heuristics live in the Go
 * response-composition module, stage 2 / event 7938). */
#include "gw_stage_completion.h"
#include "cJSON.h"
#include <aimee/ir/session_event.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_eval_calls;
static char g_last_op[32];
static char g_last_judge_gaps[256];
static char g_last_response_text[512];
static int g_last_msg_count;
static const char *g_next_reply;

static char *fake_evaluator(const char *request_json, size_t request_len)
{
   assert(request_json && request_len == strlen(request_json));
   g_eval_calls++;
   cJSON *req = cJSON_Parse(request_json);
   assert(req);
   assert(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(req, "version")) == 1);
   const char *op = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "op"));
   snprintf(g_last_op, sizeof g_last_op, "%s", op ? op : "");
   const char *gaps = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "judge_gaps"));
   snprintf(g_last_judge_gaps, sizeof g_last_judge_gaps, "%s", gaps ? gaps : "");
   const char *rtext = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "response_text"));
   snprintf(g_last_response_text, sizeof g_last_response_text, "%s", rtext ? rtext : "");
   const cJSON *msgs = cJSON_GetObjectItemCaseSensitive(req, "messages");
   assert(cJSON_IsArray(msgs));
   g_last_msg_count = cJSON_GetArraySize(msgs);
   cJSON_Delete(req);
   return g_next_reply ? strdup(g_next_reply) : NULL;
}

static cJSON *json(const char *text)
{
   cJSON *out = cJSON_Parse(text);
   assert(out);
   return out;
}

static aimee_request_t request(const char *messages, const char *tool, const char *schema)
{
   aimee_request_t out = {0};
   cJSON *history = json(messages);
   out.n_messages = cJSON_GetArraySize(history);
   out.messages = calloc((size_t)out.n_messages, sizeof *out.messages);
   assert(out.messages);
   for (int i = 0; i < out.n_messages; i++)
      assert(!aimee_ir_message_parse(cJSON_GetArrayItem(history, i), &out.messages[i]));
   cJSON_Delete(history);
   if (tool)
   {
      out.n_tools = 1;
      out.tools = calloc(1, sizeof *out.tools);
      assert(out.tools);
      out.tools[0].name = strdup(tool);
      out.tools[0].schema = json(schema);
      assert(out.tools[0].name);
   }
   return out;
}

static aimee_response_t response(const char *text)
{
   aimee_response_t out = {0};
   out.n_content = 2;
   out.content = calloc(2, sizeof *out.content);
   assert(out.content);
   out.content[0] = (aimee_block_t){.type = AIMEE_BLK_THINKING,
                                    .text = strdup("private"),
                                    .thinking_signature = strdup("signed")};
   out.content[1] = (aimee_block_t){.type = AIMEE_BLK_TEXT, .text = strdup(text)};
   out.stop_reason = AIMEE_STOP_END_TURN;
   return out;
}

static const char edit_history[] =
    "[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"repair the unsafe path\"}]},"
    "{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"edit\","
    "\"name\":\"apply_patch\",\"input\":{}}]}]";
static const char cmd_schema[] =
    "{\"type\":\"object\",\"properties\":{\"cmd\":{\"type\":\"string\"}}}";
static const char empty_schema[] = "{\"type\":\"object\"}";

static void test_fail_open_when_unregistered_or_error(void)
{
   aimee_request_t req = request(edit_history, "Bash", empty_schema);
   aimee_response_t out = response("Related findings were not changed.");

   gw_completion_register_evaluator(NULL);
   assert(!gw_ir_response_completion_armed(&req));
   assert(gw_ir_response_run_completion(&out, &req) == 0);
   assert(out.n_content == 2);

   g_next_reply = NULL;
   gw_completion_register_evaluator(fake_evaluator);
   assert(!gw_ir_response_completion_armed(&req));
   assert(gw_ir_response_run_completion(&out, &req) == 0);

   g_next_reply = "{bad json";
   assert(!gw_ir_response_completion_armed(&req));
   assert(gw_ir_response_run_completion(&out, &req) == 0);

   gw_completion_register_evaluator(NULL);
   aimee_response_free(&out);
   aimee_request_free(&req);
}

static void test_intervention_retains_reasoning_and_merges_policy(void)
{
   gw_completion_register_evaluator(fake_evaluator);
   for (int bash = 0; bash <= 1; bash++)
   {
      aimee_request_t policy =
          request(edit_history, bash ? "Bash" : "exec_command", bash ? empty_schema : cmd_schema);
      aimee_response_t out = response("Related findings were not changed.");

      g_next_reply = "{\"version\":1,\"armed\":true}";
      assert(gw_ir_response_completion_armed(&policy));
      assert(strcmp(g_last_op, "armed") == 0 && g_last_msg_count == 2);

      g_next_reply = "{\"version\":1,\"armed\":true,\"reason_tag\":\"siblings\"}";
      assert(gw_ir_response_run_completion(&out, &policy) == 1);
      assert(strcmp(g_last_op, "evaluate") == 0);
      assert(strcmp(g_last_response_text, "Related findings were not changed.") == 0);
      assert(out.n_content == 3 && !strcmp(out.content[0].thinking_signature, "signed"));
      assert(!strcmp(out.content[1].text, "Related findings were not changed."));
      const aimee_block_t *call = &out.content[2];
      assert(call->type == AIMEE_BLK_TOOL_USE && !strcmp(call->tool_name, policy.tools[0].name));
      assert(!strncmp(call->tool_id, "call_aimee_completion_siblings_", 31));
      assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                         call->tool_input, bash ? "command" : "cmd")),
                     "true"));
      assert(call->context.origin == AIMEE_CTX_ORIGIN_PLATFORM &&
             call->context.authority == AIMEE_CTX_AUTH_POLICY);
      assert(out.stop_reason == AIMEE_STOP_TOOL_USE);
      /* Already-transformed tool_use response is not re-intervened. */
      assert(!gw_ir_response_run_completion(&out, &policy) && out.n_content == 3);

      /* Feed marker into next turn; policy op merges base + evaluator policy. */
      aimee_message_t next = {
          .role = strdup("assistant"), .blocks = out.content, .n_blocks = out.n_content};
      policy.messages =
          realloc(policy.messages, (size_t)(policy.n_messages + 1) * sizeof *policy.messages);
      assert(policy.messages);
      policy.messages[policy.n_messages++] = next;
      out.content = NULL;
      out.n_content = 0;

      g_next_reply = "{\"version\":1,\"policy\":\"<aimee-completion-policy>Complete matching "
                     "instances.</aimee-completion-policy>\"}";
      char *prompt = gw_ir_request_completion_system_prompt(&policy, "existing policy");
      assert(prompt && strstr(prompt, "existing policy") &&
             strstr(prompt, "<aimee-completion-policy>"));
      assert(strcmp(g_last_op, "policy") == 0);
      free(prompt);

      aimee_response_free(&out);
      aimee_request_free(&policy);
   }
   gw_completion_register_evaluator(NULL);
}

static void test_tool_instruction_surface(void)
{
   aimee_request_t policy = request(edit_history, "exec_command", cmd_schema);
   char *prompt = gw_ir_request_tool_system_prompt(&policy, "existing policy");
   assert(prompt && strstr(prompt, "existing policy") && strstr(prompt, "<aimee-tool-policy>"));
   assert(strstr(prompt, "CLI is the preferred registered") &&
          strstr(prompt, "MCP is the alternative"));
   assert(strstr(prompt, "root cause, not merely the named") &&
          strstr(prompt, "aimee index ast-grep"));
   assert(strstr(prompt, "preserving the existing success-path contract"));
   assert(strstr(prompt, "aimee re inspect"));
   free(prompt);

   /* Non-shell tool stays unarmed and gets no tool policy. */
   policy.tools[0].name[0] = 'x';
   gw_completion_register_evaluator(fake_evaluator);
   g_next_reply = "{\"version\":1,\"armed\":true,\"reason_tag\":\"punt\"}";
   aimee_response_t out = response("Next, you can run make.");
   assert(!gw_ir_response_completion_armed(&policy));
   assert(!gw_ir_response_run_completion(&out, &policy));
   assert(!gw_ir_request_tool_system_prompt(&policy, "base"));
   gw_completion_register_evaluator(NULL);
   aimee_response_free(&out);
   aimee_request_free(&policy);
}

static void test_provider_refusal_and_incomplete_terminals_cannot_trigger(void)
{
   gw_completion_register_evaluator(fake_evaluator);
   g_next_reply = "{\"version\":1,\"armed\":true,\"reason_tag\":\"siblings\"}";

   const aimee_stop_reason_t stops[] = {AIMEE_STOP_CONTENT_FILTER, AIMEE_STOP_MAX_TOKENS,
                                        AIMEE_STOP_ERROR, AIMEE_STOP_UNKNOWN, AIMEE_STOP_TOOL_USE};
   for (size_t i = 0; i < sizeof stops / sizeof *stops; i++)
   {
      aimee_request_t policy = request(edit_history, "Bash", empty_schema);
      aimee_response_t out = response("Related findings were not changed.");
      out.stop_reason = stops[i];
      out.raw_stop_reason = strdup("original-provider-stop");
      int before_calls = g_eval_calls;
      assert(!gw_ir_response_run_completion(&out, &policy));
      assert(g_eval_calls == before_calls);
      assert(out.n_content == 2 && !aimee_ir_response_has_tool_use(&out) &&
             out.stop_reason == stops[i]);
      assert(out.raw_stop_reason && !strcmp(out.raw_stop_reason, "original-provider-stop"));
      aimee_response_free(&out);
      aimee_request_free(&policy);
   }
   gw_completion_register_evaluator(NULL);
}

static int fake_gw_judge(const char *goal, const char *summary, const char *asst, char *gaps,
                         size_t gaps_sz, void *ud)
{
   assert(goal && strstr(goal, "--timeout"));
   assert(summary && strstr(summary, "retry.c"));
   assert(asst && strcmp(asst, "All done!") == 0);
   int *should_pass = (int *)ud;
   if (*should_pass)
      return 0;
   snprintf(gaps, gaps_sz, "Requested CLI flag --timeout was never added");
   return 1;
}

static void test_independent_judge_handoff_and_gap_roundtrip(void)
{
   gw_completion_register_evaluator(fake_evaluator);
   aimee_request_t req = request(edit_history, "bash", empty_schema);

   int should_pass = 0;
   gw_completion_set_judge(fake_gw_judge, &should_pass);
   g_next_reply = "{\"version\":1,\"armed\":true,\"needs_judge\":true,"
                  "\"user_prompt\":\"Implement retry logic with --timeout flag\","
                  "\"transcript_summary\":\"Edited files: retry.c\"}";
   aimee_response_t out = response("All done!");
   assert(gw_ir_response_run_completion(&out, &req) == 1);
   assert(strstr(out.content[2].tool_id, "call_aimee_completion_judge_") != NULL);

   aimee_message_t next = {
       .role = strdup("assistant"), .blocks = out.content, .n_blocks = out.n_content};
   req.messages = realloc(req.messages, (size_t)(req.n_messages + 1) * sizeof *req.messages);
   assert(req.messages);
   req.messages[req.n_messages++] = next;
   out.content = NULL;
   out.n_content = 0;

   /* Follow-up policy call forwards stored judge_gaps to the Go module. */
   g_next_reply = "{\"version\":1,\"policy\":\"<aimee-completion-policy>Missing --timeout "
                  "flag.</aimee-completion-policy>\"}";
   char *sys = gw_ir_request_completion_system_prompt(&req, "base");
   assert(sys && strstr(sys, "--timeout"));
   assert(strstr(g_last_judge_gaps, "--timeout was never added") != NULL);
   free(sys);

   gw_completion_set_judge(NULL, NULL);
   gw_completion_register_evaluator(NULL);
   aimee_response_free(&out);
   aimee_request_free(&req);
}

int main(void)
{
   test_fail_open_when_unregistered_or_error();
   test_intervention_retains_reasoning_and_merges_policy();
   test_tool_instruction_surface();
   test_provider_refusal_and_incomplete_terminals_cannot_trigger();
   test_independent_judge_handoff_and_gap_roundtrip();
   puts("response completion stage: ok");
   return 0;
}
