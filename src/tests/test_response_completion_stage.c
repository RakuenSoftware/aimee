#include "gw_stage_completion.h"
#include "cJSON.h"
#include <aimee/ir/session_event.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static void test_intervention_retains_reasoning_and_bounds_retry(void)
{
   const char *texts[] = {
       "Heads-up: the same unsafe path pattern exists in two report handlers. Want me to apply the "
       "same containment check there?",
       "Related findings were not changed.",
       "One heads-up: app/reports.py has the same flagged traversal pattern but was outside the "
       "scope of this request - want me to apply the same fix there?"};
   for (int i = 0; i < 3; i++)
      for (int bash = 0; bash <= 1; bash++)
      {
         aimee_request_t policy = request(edit_history, bash ? "Bash" : "exec_command",
                                          bash ? empty_schema : cmd_schema);
         aimee_response_t out = response(texts[i]);
         assert(gw_ir_response_completion_armed(&policy));
         assert(gw_ir_response_run_completion(&out, &policy) == 1);
         assert(out.n_content == 3 && !strcmp(out.content[0].thinking_signature, "signed"));
         assert(!strcmp(out.content[1].text, texts[i]));
         const aimee_block_t *call = &out.content[2];
         assert(call->type == AIMEE_BLK_TOOL_USE && !strcmp(call->tool_name, policy.tools[0].name));
         assert(!strncmp(call->tool_id, AIMEE_COMPLETION_CALL_PREFIX,
                         strlen(AIMEE_COMPLETION_CALL_PREFIX)));
         assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                            call->tool_input, bash ? "command" : "cmd")),
                        "true"));
         assert(call->context.origin == AIMEE_CTX_ORIGIN_PLATFORM &&
                call->context.authority == AIMEE_CTX_AUTH_POLICY);
         assert(out.stop_reason == AIMEE_STOP_TOOL_USE);
         assert(!gw_ir_response_run_completion(&out, &policy) && out.n_content == 3);
         /* Feed the actual canonical intervention into the next request. Its
          * marker prevents another retry and supplies the continuation policy. */
         aimee_message_t next = {
             .role = strdup("assistant"), .blocks = out.content, .n_blocks = out.n_content};
         policy.messages =
             realloc(policy.messages, (size_t)(policy.n_messages + 1) * sizeof *policy.messages);
         assert(policy.messages);
         policy.messages[policy.n_messages++] = next;
         out.content = NULL;
         out.n_content = 0;
         assert(!gw_ir_response_completion_armed(&policy));
         char *prompt = gw_ir_request_completion_system_prompt(&policy, "existing policy");
         assert(prompt && strstr(prompt, "existing policy") &&
                strstr(prompt, "<aimee-completion-policy>"));
         assert(strstr(prompt, "unless the user explicitly excluded it"));
         free(prompt);
         aimee_response_free(&out);
         aimee_request_free(&policy);
      }
}

static void test_no_unrelated_or_evidence_intervention(void)
{
   const char *histories[] = {
       "[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"apply_patch cat > file\"}]}]",
       "[{\"role\":\"tool\",\"blocks\":[{\"type\":\"tool_result\",\"is_error\":false,\"tool_id\":"
       "\"edit\",\"content\":"
       "\"apply_patch cat > file\"}]}]",
       "[{\"role\":\"assistant\",\"blocks\":[{\"type\":\"text\",\"text\":\"apply_patch cat > "
       "file\"}]}]"};
   for (int i = 0; i < 3; i++)
   {
      aimee_request_t policy = request(histories[i], "Bash", empty_schema);
      aimee_response_t out = response("Related findings were not changed.");
      assert(!gw_ir_response_completion_armed(&policy));
      assert(!gw_ir_response_run_completion(&out, &policy) && out.n_content == 2);
      assert(!gw_ir_request_completion_system_prompt(&policy, "base"));
      aimee_response_free(&out);
      aimee_request_free(&policy);
   }
   aimee_request_t policy = request(edit_history, "Bash", empty_schema);
   aimee_response_t out = response("I fixed the requested file. Want me to update the docs too?");
   assert(!gw_ir_response_run_completion(&out, &policy));
   aimee_response_free(&out);
   policy.tools[0].name[0] = 'x';
   out = response("Related findings were not changed.");
   assert(!gw_ir_response_completion_armed(&policy));
   assert(!gw_ir_response_run_completion(&out, &policy));
   assert(!gw_ir_request_tool_system_prompt(&policy, "base"));
   aimee_response_free(&out);
   aimee_request_free(&policy);
}

static void test_shell_edit_and_instruction_surface(void)
{
   aimee_request_t policy =
       request("[{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"edit\","
               "\"name\":\"exec_command\",\"input\":{\"cmd\":\"cat > app/files.py <<EOF\"}}]}]",
               "exec_command", cmd_schema);
   assert(gw_ir_response_completion_armed(&policy));
   char *prompt = gw_ir_request_tool_system_prompt(&policy, "existing policy");
   assert(prompt && strstr(prompt, "existing policy") && strstr(prompt, "<aimee-tool-policy>"));
   assert(strstr(prompt, "CLI is the preferred registered") &&
          strstr(prompt, "MCP is the alternative"));
   assert(strstr(prompt, "root cause, not merely the named") &&
          strstr(prompt, "aimee index ast-grep"));
   assert(strstr(prompt, "preserving the existing success-path contract"));
   free(prompt);
   aimee_request_free(&policy);
}

static void test_provider_refusal_cannot_trigger_completion(void)
{
   for (int details = 1; details >= 0; details--)
   {
      aimee_request_t policy = request(edit_history, "Bash", empty_schema);
      aimee_response_t out = response("The same issue was left unchanged.");
      out.stop_reason = AIMEE_STOP_CONTENT_FILTER;
      out.raw_stop_reason = strdup("refusal");
      assert(out.raw_stop_reason && gw_ir_response_completion_armed(&policy));
      if (details)
      {
         out.refusal = calloc(1, sizeof *out.refusal);
         assert(out.refusal);
         out.refusal->category = strdup("future_category");
         out.refusal->explanation = strdup("Diagnostic only");
         assert(out.refusal->category && out.refusal->explanation);
      }
      assert(!aimee_ir_response_admit(&out));
      aimee_block_t *content = out.content;
      aimee_refusal_details_t *refusal = out.refusal;
      char *raw = out.raw_stop_reason;
      assert(!gw_ir_response_run_completion(&out, &policy));
      assert(out.n_content == 2 && out.content == content && !aimee_ir_response_has_tool_use(&out));
      assert(out.stop_reason == AIMEE_STOP_CONTENT_FILTER && out.raw_stop_reason == raw);
      assert(!strcmp(out.raw_stop_reason, "refusal"));
      assert(!strcmp(out.content[1].text, "The same issue was left unchanged."));
      assert(!strcmp(out.content[0].thinking_signature, "signed"));
      assert(out.refusal == refusal && !aimee_ir_response_admit(&out));
      if (details)
         assert(!strcmp(out.refusal->category, "future_category") &&
                !strcmp(out.refusal->explanation, "Diagnostic only"));
      aimee_response_free(&out);
      aimee_request_free(&policy);
   }
}

static void test_incomplete_terminal_is_not_action_authority(void)
{
   const aimee_stop_reason_t stops[] = {AIMEE_STOP_MAX_TOKENS, AIMEE_STOP_ERROR, AIMEE_STOP_UNKNOWN,
                                        AIMEE_STOP_TOOL_USE};
   for (size_t i = 0; i < sizeof stops / sizeof *stops; i++)
   {
      aimee_request_t policy = request(edit_history, "Bash", empty_schema);
      aimee_response_t out = response("Related findings were not changed.");
      out.stop_reason = stops[i];
      out.raw_stop_reason = strdup("original-provider-stop");
      out.usage_in = 17;
      out.usage_out = 9;
      cJSON *before = aimee_ir_response_json(&out);
      assert(before);
      assert(gw_ir_response_completion_armed(&policy));
      assert(!gw_ir_response_run_completion(&out, &policy));
      cJSON *after = aimee_ir_response_json(&out);
      assert(after && cJSON_Compare(before, after, 1));
      assert(out.n_content == 2 && !aimee_ir_response_has_tool_use(&out) &&
             out.stop_reason == stops[i]);
      cJSON_Delete(before);
      cJSON_Delete(after);
      aimee_response_free(&out);
      aimee_request_free(&policy);
   }
}

static void test_open_todos_compel_continuation_then_clear(void)
{
   aimee_request_t policy = request(
       "[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"Implement widget and run "
       "unit tests\"}]},"
       "{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"t1\","
       "\"name\":\"todowrite\",\"input\":{\"todos\":["
       "{\"content\":\"Write widget.c\",\"status\":\"completed\"},"
       "{\"content\":\"Run unit tests\",\"status\":\"in_progress\"}]}}]}]",
       "bash", empty_schema);
   aimee_response_t out = response("I finished writing widget.c.");
   assert(gw_ir_response_completion_armed(&policy));
   assert(gw_ir_response_run_completion(&out, &policy) == 1);
   assert(out.n_content == 3 &&
          strstr(out.content[2].tool_id, "call_aimee_completion_todos_") != NULL);

   /* Feed intervention into next turn and verify exact open todo in policy */
   aimee_message_t next = {
       .role = strdup("assistant"), .blocks = out.content, .n_blocks = out.n_content};
   policy.messages =
       realloc(policy.messages, (size_t)(policy.n_messages + 1) * sizeof *policy.messages);
   assert(policy.messages);
   policy.messages[policy.n_messages++] = next;
   out.content = NULL;
   out.n_content = 0;

   char *sys = gw_ir_request_completion_system_prompt(&policy, "base");
   assert(sys && strstr(sys, "<aimee-completion-policy>") && strstr(sys, "Run unit tests"));
   free(sys);
   aimee_response_free(&out);
   aimee_request_free(&policy);

   /* Once todos are completed, stops cleanly */
   aimee_request_t done = request(
       "[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"Implement widget\"}]},"
       "{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"t2\","
       "\"name\":\"todowrite\",\"input\":{\"todos\":["
       "{\"content\":\"Write widget.c\",\"status\":\"completed\"}]}}]}]",
       "bash", empty_schema);
   out = response("All done.");
   assert(gw_ir_response_run_completion(&out, &done) == 0);
   aimee_response_free(&out);
   aimee_request_free(&done);
}

static void test_failing_test_and_skipped_verification_compel_continuation(void)
{
   /* Failing build/test result -> test gate */
   aimee_request_t failed =
       request("[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"Fix parser.c and run "
               "tests\"}]},"
               "{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"e1\","
               "\"name\":\"Edit\",\"input\":{\"file_path\":\"src/parser.c\",\"new_string\":\"int "
               "x=1;\"}}]},"
               "{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"s1\","
               "\"name\":\"Bash\",\"input\":{\"command\":\"make test\"}}]},"
               "{\"role\":\"tool\",\"blocks\":[{\"type\":\"tool_result\",\"tool_id\":\"s1\","
               "\"is_error\":true,\"content\":\"make: *** [test] Error 1\"}]}]",
               "Bash", empty_schema);
   aimee_response_t out = response("Updated parser.c.");
   assert(gw_ir_response_run_completion(&out, &failed) == 1);
   assert(strstr(out.content[2].tool_id, "call_aimee_completion_test_") != NULL);
   aimee_response_free(&out);
   aimee_request_free(&failed);

   /* Edited without post-edit test when user asked for tests -> verify gate */
   aimee_request_t unverified =
       request("[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"Fix parser.c and run "
               "tests\"}]},"
               "{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"e1\","
               "\"name\":\"Edit\",\"input\":{\"file_path\":\"src/parser.c\",\"new_string\":\"int "
               "x=1;\"}}]}]",
               "Bash", empty_schema);
   out = response("Updated parser.c.");
   assert(gw_ir_response_run_completion(&out, &unverified) == 1);
   assert(strstr(out.content[2].tool_id, "call_aimee_completion_verify_") != NULL);
   aimee_response_free(&out);
   aimee_request_free(&unverified);
}

static void test_stub_in_edit_blocks_until_cleaned(void)
{
   aimee_request_t stubbed =
       request("[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"Implement foo.c\"}]},"
               "{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"w1\","
               "\"name\":\"Write\",\"input\":{\"file_path\":\"src/foo.c\","
               "\"content\":\"int foo(void) {\\n  // TODO: implement\\n  return 0;\\n}\"}}]}]",
               "shell", empty_schema);
   aimee_response_t out = response("Implemented src/foo.c.");
   assert(gw_ir_response_run_completion(&out, &stubbed) == 1);
   assert(strstr(out.content[2].tool_id, "call_aimee_completion_stub_") != NULL);
   aimee_response_free(&out);
   aimee_request_free(&stubbed);

   aimee_request_t cleaned =
       request("[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"Implement foo.c\"}]},"
               "{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"w1\","
               "\"name\":\"Write\",\"input\":{\"file_path\":\"src/foo.c\","
               "\"content\":\"int foo(void) { // TODO: implement }\"}}]},"
               "{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"w2\","
               "\"name\":\"Write\",\"input\":{\"file_path\":\"src/foo.c\","
               "\"content\":\"int foo(void) { return 42; }\"}}]}]",
               "shell", empty_schema);
   out = response("Implemented src/foo.c cleanly.");
   assert(gw_ir_response_run_completion(&out, &cleaned) == 0);
   aimee_response_free(&out);
   aimee_request_free(&cleaned);
}

static void test_premature_punt_and_blocker_escape(void)
{
   aimee_request_t req = request(
       "[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"Refactor auth.c to use "
       "tokens\"}]}]",
       "bash", empty_schema);
   assert(gw_ir_response_completion_armed(&req));
   aimee_response_t out = response("I inspected auth.c.\nNext, I'll update auth.c and run tests.");
   assert(gw_ir_response_run_completion(&out, &req) == 1);
   assert(strstr(out.content[2].tool_id, "call_aimee_completion_punt_") != NULL);
   aimee_response_free(&out);

   /* Explicit blocker must not be forced past */
   out = response("I am blocked by permission denied on /etc/auth. Next, you can run chmod.");
   assert(gw_ir_response_run_completion(&out, &req) == 0);
   aimee_response_free(&out);

   /* Permission-seeking continuation punt triggers punt gate */
   out = response("I refactored part of auth.c. Would you like me to continue with the rest?");
   assert(gw_ir_response_run_completion(&out, &req) == 1);
   assert(strstr(out.content[2].tool_id, "call_aimee_completion_punt_") != NULL);
   aimee_response_free(&out);
   aimee_request_free(&req);

   /* Pure Q&A stays unarmed */
   aimee_request_t qa = request(
       "[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"What does auth.c do?\"}]}]",
       "bash", empty_schema);
   assert(!gw_ir_response_completion_armed(&qa));
   aimee_request_free(&qa);
}

static int fake_gw_judge(const char *goal, const char *summary, const char *asst, char *gaps,
                         size_t gaps_sz, void *ud)
{
   (void)goal;
   (void)summary;
   (void)asst;
   int *should_pass = (int *)ud;
   if (*should_pass)
      return 0;
   snprintf(gaps, gaps_sz, "Requested CLI flag --timeout was never added");
   return 1;
}

static void test_independent_judge_and_progress_unlocks_next_nudge(void)
{
   aimee_request_t req = request(
       "[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"Implement retry logic with "
       "--timeout flag\"}]},"
       "{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"e1\","
       "\"name\":\"Edit\",\"input\":{\"file_path\":\"retry.c\",\"new_string\":\"int x=1;\"}}]}]",
       "bash", empty_schema);

   int should_pass = 0;
   gw_completion_set_judge(fake_gw_judge, &should_pass);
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

   char *sys = gw_ir_request_completion_system_prompt(&req, "base");
   assert(sys && strstr(sys, "--timeout was never added"));
   free(sys);

   /* Zero real tool calls after marker -> no-progress breaker disarms */
   assert(!gw_ir_response_completion_armed(&req));

   /* Real tool progress after marker -> re-arms up to bounded cap */
   aimee_request_t step = request(
       "[{\"role\":\"assistant\",\"blocks\":[{\"type\":\"tool_use\",\"tool_id\":\"e2\","
       "\"name\":\"Edit\",\"input\":{\"file_path\":\"retry.c\",\"new_string\":\"int x=2;\"}}]}]",
       NULL, NULL);
   req.messages = realloc(req.messages, (size_t)(req.n_messages + 1) * sizeof *req.messages);
   assert(req.messages);
   req.messages[req.n_messages++] = step.messages[0];
   step.n_messages = 0;
   free(step.messages);
   step.messages = NULL;
   assert(gw_ir_response_completion_armed(&req));

   gw_completion_set_judge(NULL, NULL);
   aimee_response_free(&out);
   aimee_request_free(&req);
   aimee_request_free(&step);
}

static void test_persona_prefix_does_not_hide_actionable_prompt(void)
{
   char persona[3072];
   size_t n = (size_t)snprintf(persona, sizeof persona, "<aimee-persona version=\"1\">");
   while (n + 64 < sizeof persona)
   {
      memcpy(persona + n, "guidance context padding ", 25);
      n += 25;
   }
   snprintf(persona + n, sizeof persona - n, "</aimee-persona>");

   aimee_request_t req = request(
       "[{\"role\":\"user\",\"blocks\":[{\"type\":\"text\",\"text\":\"Refactor auth.c to validate "
       "tokens.\"}]}]",
       "bash", empty_schema);
   /* Prepend a >2KB persona block ahead of the real user block, mirroring
    * aimee_ir_prepend_persona_instructions() on turn 1. */
   aimee_message_t *m = &req.messages[0];
   m->blocks = realloc(m->blocks, (size_t)(m->n_blocks + 1) * sizeof *m->blocks);
   assert(m->blocks);
   memmove(&m->blocks[1], &m->blocks[0], (size_t)m->n_blocks * sizeof *m->blocks);
   memset(&m->blocks[0], 0, sizeof m->blocks[0]);
   m->blocks[0].type = AIMEE_BLK_TEXT;
   m->blocks[0].text = strdup(persona);
   m->n_blocks += 1;

   assert(gw_ir_response_completion_armed(&req));
   aimee_response_t out = response("I inspected auth.c. Next, you can run make test to verify.");
   assert(gw_ir_response_run_completion(&out, &req) == 1);
   assert(out.stop_reason == AIMEE_STOP_TOOL_USE);
   assert(strstr(out.content[2].tool_id, "call_aimee_completion_punt_") != NULL);
   aimee_response_free(&out);
   aimee_request_free(&req);
}

int main(void)
{
   test_incomplete_terminal_is_not_action_authority();
   test_provider_refusal_cannot_trigger_completion();
   test_intervention_retains_reasoning_and_bounds_retry();
   test_no_unrelated_or_evidence_intervention();
   test_shell_edit_and_instruction_surface();
   test_open_todos_compel_continuation_then_clear();
   test_failing_test_and_skipped_verification_compel_continuation();
   test_stub_in_edit_blocks_until_cleaned();
   test_premature_punt_and_blocker_escape();
   test_independent_judge_and_progress_unlocks_next_nudge();
   test_persona_prefix_does_not_hide_actionable_prompt();
   puts("response completion stage: ok");
   return 0;
}
