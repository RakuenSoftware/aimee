/* test_delegate_liveness.c: unit tests for delegate liveness detection utilities.
 *
 * Tests semantic response checks, repeat-loop tracking,
 * and liveness_circuit_breaker_tripped(). */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "liveness.h"
#include <aimee/delegates/module_api.h>

static int fake_liveness_provider(const char *content, size_t len, unsigned *verdict_out)
{
   (void)len;
   unsigned v = 0;
   if (strstr(content, "<tool_call>"))
      v |= LIVENESS_VERDICT_DEGENERATE;
   if (strstr(content, "```") && strstr(content, "make test"))
      v |= LIVENESS_VERDICT_UNEXECUTED_PLAN | LIVENESS_VERDICT_PREMATURE_STOP;
   if (strstr(content, "Would you like me to continue"))
      v |= LIVENESS_VERDICT_PREMATURE_STOP;
   *verdict_out = v;
   return 0;
}

static int failing_liveness_provider(const char *content, size_t len, unsigned *verdict_out)
{
   (void)content;
   (void)len;
   (void)verdict_out;
   return -1;
}

/* --- liveness_is_empty_response --- */

static void test_empty_null(void)
{
   assert(liveness_is_empty_response(NULL) == 1);
   printf("  PASS: NULL input is empty\n");
}

static void test_empty_empty_string(void)
{
   assert(liveness_is_empty_response("") == 1);
   printf("  PASS: empty string is empty\n");
}

static void test_empty_whitespace_only(void)
{
   assert(liveness_is_empty_response("   ") == 1);
   assert(liveness_is_empty_response("\t\n\r") == 1);
   assert(liveness_is_empty_response("  \n  ") == 1);
   printf("  PASS: whitespace-only strings are empty\n");
}

static void test_empty_normal_content(void)
{
   assert(liveness_is_empty_response("hello") == 0);
   assert(liveness_is_empty_response("  hello  ") == 0);
   assert(liveness_is_empty_response("done.") == 0);
   printf("  PASS: normal content is not empty\n");
}

static void test_liveness_provider_and_wire_codec(void)
{
   /* Empty / whitespace is always classified locally even with no provider. */
   liveness_register_classifier_provider(NULL);
   assert(liveness_classify_response(NULL) ==
          (LIVENESS_VERDICT_EMPTY | LIVENESS_VERDICT_DEGENERATE));
   assert(liveness_classify_response("  \t\n") ==
          (LIVENESS_VERDICT_EMPTY | LIVENESS_VERDICT_DEGENERATE));
   assert(liveness_is_degenerate_response("   ") == 1);
   assert(liveness_is_unexecuted_tool_plan_response("   ") == 0);
   assert(liveness_is_premature_stop_response("   ") == 0);

   /* Fail-open when no provider is registered or provider errors on non-empty text. */
   assert(liveness_classify_response("<tool_call>{\"name\":\"x\"}</tool_call>") == 0);
   liveness_register_classifier_provider(failing_liveness_provider);
   assert(liveness_classify_response("<tool_call>{\"name\":\"x\"}</tool_call>") == 0);

   /* Registered provider drives all response classification helpers. */
   liveness_register_classifier_provider(fake_liveness_provider);
   assert(liveness_is_degenerate_response("<tool_call>{\"name\":\"x\"}</tool_call>") == 1);
   assert(liveness_is_degenerate_response("All 14 tests pass.") == 0);
   assert(liveness_is_unexecuted_tool_plan_response("I'll run:\n```\nmake test\n```") == 1);
   assert(liveness_is_premature_stop_response("Done part 1. Would you like me to continue?") == 1);
   liveness_register_classifier_provider(NULL);

   /* Wire codec roundtrip for Go delegates StageLiveness. */
   const char *payload = "hello";
   uint8_t req[64];
   size_t n = aimee_delegates_liveness_request_encode(payload, strlen(payload), req, sizeof req);
   assert(n == AIMEE_DELEGATES_LIVENESS_HEADER_LEN + 5);
   assert(aimee_delegates_get_u32(req) == AIMEE_DELEGATES_LIVENESS_REQUEST_MAGIC);
   assert(req[4] == AIMEE_DELEGATES_WIRE_VERSION);
   assert(memcmp(req + AIMEE_DELEGATES_LIVENESS_HEADER_LEN, payload, 5) == 0);
   assert(aimee_delegates_liveness_request_encode(payload, 5, req, 4) == 0);

   uint8_t resp[AIMEE_DELEGATES_LIVENESS_RESPONSE_LEN];
   aimee_delegates_put_u32(resp, AIMEE_DELEGATES_LIVENESS_RESPONSE_MAGIC);
   aimee_delegates_put_u32(resp + 4, AIMEE_DELEGATES_LIVENESS_DEGENERATE |
                                         AIMEE_DELEGATES_LIVENESS_PREMATURE_STOP);
   unsigned decoded = 0;
   assert(aimee_delegates_liveness_response_decode(resp, sizeof resp, &decoded) == 0);
   assert(decoded == (LIVENESS_VERDICT_DEGENERATE | LIVENESS_VERDICT_PREMATURE_STOP));
   resp[0] ^= 0xff;
   assert(aimee_delegates_liveness_response_decode(resp, sizeof resp, &decoded) == -1);
   printf("  PASS: liveness Go-module provider adapter and wire codec\n");
}

/* --- liveness_circuit_breaker_tripped --- */

static void test_circuit_breaker_below_threshold(void)
{
   for (int i = 1; i < LIVENESS_REPEAT_ABORT_THRESHOLD; i++)
      assert(liveness_circuit_breaker_tripped(i) == 0);
   printf("  PASS: circuit breaker does not trip below threshold\n");
}

static void test_circuit_breaker_at_threshold(void)
{
   assert(liveness_circuit_breaker_tripped(LIVENESS_REPEAT_ABORT_THRESHOLD) == 1);
   printf("  PASS: circuit breaker trips at threshold\n");
}

static void test_circuit_breaker_above_threshold(void)
{
   assert(liveness_circuit_breaker_tripped(LIVENESS_REPEAT_ABORT_THRESHOLD + 1) == 1);
   assert(liveness_circuit_breaker_tripped(100) == 1);
   printf("  PASS: circuit breaker trips above threshold\n");
}

static void test_circuit_breaker_zero(void)
{
   assert(liveness_circuit_breaker_tripped(0) == 0);
   printf("  PASS: circuit breaker does not trip at zero\n");
}

static void test_circuit_breaker_negative(void)
{
   assert(liveness_circuit_breaker_tripped(-1) == 0);
   printf("  PASS: circuit breaker does not trip on negative input\n");
}

/* --- sliding-window write progress --- */

static void test_progress_unique_retrieval_checkpoint(void)
{
   liveness_progress_state_t state;
   liveness_progress_init(&state);
   for (int i = 0; i < LIVENESS_PROGRESS_INITIAL_CALLS - 1; i++)
   {
      char target[32];
      snprintf(target, sizeof(target), "file-%d.c", i);
      assert(liveness_progress_observe(&state, "read_file", target, 0, 99, 1, 1, 0) ==
             LIVENESS_PROGRESS_NONE);
   }
   assert(liveness_progress_observe(&state, "read_file", "last.c", 0, 99, 1, 1, 0) ==
          LIVENESS_PROGRESS_CHECKPOINT);
   assert(state.calls_since_mutation == LIVENESS_PROGRESS_INITIAL_CALLS);
   printf("  PASS: unique retrievals eventually require an action checkpoint\n");
}

static void test_progress_detects_nonconsecutive_overlap(void)
{
   liveness_progress_state_t state;
   liveness_progress_init(&state);
   assert(liveness_progress_observe(&state, "read_file", "src/a.c", 1, 100, 1, 1, 0) ==
          LIVENESS_PROGRESS_NONE);
   assert(liveness_progress_observe(&state, "read_file", "src/b.c", 1, 100, 1, 1, 0) ==
          LIVENESS_PROGRESS_NONE);
   assert(liveness_progress_observe(&state, "read_file", "src/a.c", 90, 150, 1, 1, 0) ==
          LIVENESS_PROGRESS_NONE);
   assert(liveness_progress_observe(&state, "grep", "src:trust_bundle", 0, 0, 0, 1, 0) ==
          LIVENESS_PROGRESS_NONE);
   assert(liveness_progress_observe(&state, "read_file", "src/a.c", 20, 40, 1, 1, 0) ==
          LIVENESS_PROGRESS_CHECKPOINT);
   assert(state.duplicate_hits == 2);
   printf("  PASS: nonconsecutive overlapping reads bring the checkpoint forward\n");
}

static void test_progress_disjoint_ranges_are_unique(void)
{
   liveness_progress_state_t state;
   liveness_progress_init(&state);
   assert(liveness_progress_observe(&state, "read_file", "src/a.c", 1, 100, 1, 1, 0) ==
          LIVENESS_PROGRESS_NONE);
   assert(liveness_progress_observe(&state, "read_file", "src/a.c", 101, 200, 1, 1, 0) ==
          LIVENESS_PROGRESS_NONE);
   assert(state.duplicate_hits == 0);
   printf("  PASS: disjoint file ranges do not count as repeated retrieval\n");
}

static void test_progress_mutation_resets_guard(void)
{
   liveness_progress_state_t state;
   liveness_progress_init(&state);
   for (int i = 0; i < 7; i++)
      assert(liveness_progress_observe(&state, "grep", "same query", 0, 0, 0, 1, 0) !=
             LIVENESS_PROGRESS_ABORT);
   assert(liveness_progress_observe(&state, "edit_file", "src/a.c", 0, 0, 0, 1, 1) ==
          LIVENESS_PROGRESS_NONE);
   assert(state.calls_since_mutation == 0);
   assert(state.duplicate_hits == 0);
   assert(state.checkpoints == 0);
   assert(state.successful_mutations == 1);
   printf("  PASS: successful mutation clears no-progress evidence\n");
}

static void test_progress_unsuccessful_calls_do_not_advance(void)
{
   liveness_progress_state_t state;
   liveness_progress_init(&state);
   for (int i = 0; i < 20; i++)
      assert(liveness_progress_observe(&state, "read_file", "missing.c", 0, 0, 0, 0, 0) ==
             LIVENESS_PROGRESS_NONE);
   assert(state.calls_since_mutation == 0);
   printf("  PASS: failed tools do not fabricate no-progress evidence\n");
}

static void test_progress_escalates_then_aborts(void)
{
   liveness_progress_state_t state;
   liveness_progress_init(&state);
   liveness_progress_action_t action = LIVENESS_PROGRESS_NONE;
   for (int i = 0; i < LIVENESS_PROGRESS_INITIAL_CALLS; i++)
   {
      char target[32];
      snprintf(target, sizeof(target), "first-%d", i);
      action = liveness_progress_observe(&state, "grep", target, 0, 0, 0, 1, 0);
   }
   assert(action == LIVENESS_PROGRESS_CHECKPOINT);
   for (int i = 0; i < LIVENESS_PROGRESS_FOLLOWUP_CALLS; i++)
   {
      char target[32];
      snprintf(target, sizeof(target), "second-%d", i);
      action = liveness_progress_observe(&state, "grep", target, 0, 0, 0, 1, 0);
   }
   assert(action == LIVENESS_PROGRESS_ESCALATE);
   for (int i = 0; i < LIVENESS_PROGRESS_FOLLOWUP_CALLS; i++)
   {
      char target[32];
      snprintf(target, sizeof(target), "third-%d", i);
      action = liveness_progress_observe(&state, "grep", target, 0, 0, 0, 1, 0);
   }
   assert(action == LIVENESS_PROGRESS_ABORT);
   printf("  PASS: ignored checkpoints escalate and eventually terminate\n");
}

static void test_progress_hint_is_actionable(void)
{
   liveness_progress_state_t state;
   liveness_progress_init(&state);
   state.calls_since_mutation = 12;
   state.duplicate_hits = 3;
   char hint[768];
   liveness_format_progress_hint(&state, LIVENESS_PROGRESS_CHECKPOINT, hint, sizeof(hint));
   assert(strstr(hint, "concrete defect hypothesis") != NULL);
   assert(strstr(hint, "12 successful tool calls") != NULL);
   liveness_format_progress_hint(&state, LIVENESS_PROGRESS_ESCALATE, hint, sizeof(hint));
   assert(strstr(hint, "specific blocker") != NULL);
   printf("  PASS: progress hints require an edit, decisive test, or blocker\n");
}

/* --- liveness_final_response_mode --- */

static void test_final_response_mode_requires_tools(void)
{
   assert(liveness_final_response_mode(8, 12, 0, 8) == LIVENESS_FINAL_RESPONSE_NONE);
   printf("  PASS: final response mode requires prior tool use\n");
}

static void test_final_response_mode_before_policy(void)
{
   assert(liveness_final_response_mode(7, 12, 3, 8) == LIVENESS_FINAL_RESPONSE_NONE);
   printf("  PASS: final response mode stays off before policy turn\n");
}

static void test_final_response_mode_soft_policy(void)
{
   assert(liveness_final_response_mode(8, 12, 3, 8) == LIVENESS_FINAL_RESPONSE_SOFT);
   assert(liveness_final_response_mode(10, 12, 3, 8) == LIVENESS_FINAL_RESPONSE_SOFT);
   printf("  PASS: final response mode marks role-policy turns soft\n");
}

static void test_final_response_mode_hard_last_turn(void)
{
   assert(liveness_final_response_mode(11, 12, 3, 8) == LIVENESS_FINAL_RESPONSE_HARD);
   assert(liveness_final_response_mode(4, 5, 1, -1) == LIVENESS_FINAL_RESPONSE_HARD);
   /* No call ever landed. That is precisely the delegate that needs the last
    * turn taken away from tools: every attempt was denied or emptied, so the
    * count is zero while the whole budget went on calling. Without this it
    * returned nothing at all. */
   assert(liveness_final_response_mode(11, 12, 0, 8) == LIVENESS_FINAL_RESPONSE_HARD);
   assert(liveness_final_response_mode(23, 24, 0, -1) == LIVENESS_FINAL_RESPONSE_HARD);
   printf("  PASS: final response mode marks max-turn boundary hard\n");
}

static void test_final_response_tool_policy(void)
{
   assert(liveness_final_response_allows_tools(LIVENESS_FINAL_RESPONSE_NONE) == 1);
   assert(liveness_final_response_allows_tools(LIVENESS_FINAL_RESPONSE_SOFT) == 0);
   assert(liveness_final_response_allows_tools(LIVENESS_FINAL_RESPONSE_HARD) == 0);
   printf("  PASS: final response soft and hard modes disable tools\n");
}

static void test_final_response_mode_primary_session_never_hard(void)
{
   /* Primary sessions pass max_turns=0 — HARD must never fire regardless of turn. */
   assert(liveness_final_response_mode(0, 0, 5, -1) == LIVENESS_FINAL_RESPONSE_NONE);
   assert(liveness_final_response_mode(999, 0, 5, -1) == LIVENESS_FINAL_RESPONSE_NONE);
   assert(liveness_final_response_mode(1000, 0, 5, -1) == LIVENESS_FINAL_RESPONSE_NONE);
   printf("  PASS: primary session (max_turns=0) never closes tool budget\n");
}

static int same_call(const char *a, const char *b)
{
   char x[256], y[256];
   liveness_tool_signature("grep", a, x, sizeof x);
   liveness_tool_signature("grep", b, y, sizeof y);
   return !strcmp(x, y);
}

static void test_tool_signature_ignores_result_limit(void)
{
   /* The loop seen live: one search, a new limit every turn. */
   assert(same_call("{\"path\":\"a.c\",\"pattern\":\".\",\"max_results\":182}",
                    "{\"path\":\"a.c\",\"pattern\":\".\",\"max_results\":3000}"));
   assert(same_call("{\"max_results\":5,\"path\":\"a.c\"}", "{\"path\":\"a.c\"}"));
   assert(same_call("{\"path\":\"a.c\",\"max_results\":5,\"pattern\":\"x\"}",
                    "{\"path\":\"a.c\",\"pattern\":\"x\"}"));
   assert(same_call("{\"max_results\":5}", "{}"));
   /* Different work stays different. */
   assert(
       !same_call("{\"path\":\"a.c\",\"max_results\":5}", "{\"path\":\"b.c\",\"max_results\":5}"));
   assert(!same_call("{\"path\":\"a.c\",\"offset\":1}", "{\"path\":\"a.c\",\"offset\":200}"));
   /* Text that merely mentions the key is an argument value, not a limit. */
   assert(!same_call("{\"pattern\":\"\\\"max_results\\\":1\"}",
                     "{\"pattern\":\"\\\"max_results\\\":2\"}"));
   char sig[256];
   liveness_tool_signature(NULL, NULL, sig, sizeof sig);
   assert(!strcmp(sig, ":"));
   printf("  PASS: a changed result limit is the same call\n");
}

int main(void)
{
   printf("test_delegate_liveness\n");
   test_tool_signature_ignores_result_limit();

   test_empty_null();
   test_empty_empty_string();
   test_empty_whitespace_only();
   test_empty_normal_content();
   test_liveness_provider_and_wire_codec();

   test_circuit_breaker_below_threshold();
   test_circuit_breaker_at_threshold();
   test_circuit_breaker_above_threshold();
   test_circuit_breaker_zero();
   test_circuit_breaker_negative();
   test_progress_unique_retrieval_checkpoint();
   test_progress_detects_nonconsecutive_overlap();
   test_progress_disjoint_ranges_are_unique();
   test_progress_mutation_resets_guard();
   test_progress_unsuccessful_calls_do_not_advance();
   test_progress_escalates_then_aborts();
   test_progress_hint_is_actionable();

   test_final_response_mode_requires_tools();
   test_final_response_mode_before_policy();
   test_final_response_mode_soft_policy();
   test_final_response_mode_hard_last_turn();
   test_final_response_tool_policy();
   test_final_response_mode_primary_session_never_hard();

   printf("  all tests passed\n");
   return 0;
}
