/* liveness.c: delegate liveness detection utilities and Go-module adapter.
 *
 * Response quality classification (degenerate markup, unexecuted tool plans,
 * premature stops) lives in the Go delegates module (`server-go/modules/delegates/liveness.go`)
 * and is invoked through the registered ring-bus provider. This file keeps the
 * sliding-window progress tracker, tool signature normalizer, turn-budget mode,
 * and thin C provider bridge. See headers/liveness.h for the public API. */

#include "liveness.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void liveness_progress_init(liveness_progress_state_t *state)
{
   if (state)
      memset(state, 0, sizeof(*state));
}

static int progress_retrieval_matches(const liveness_progress_retrieval_t *prior, const char *tool,
                                      const char *target, int range_start, int range_end,
                                      int has_range)
{
   if (!prior || !tool || !target || strcmp(prior->tool, tool) != 0 ||
       strcmp(prior->target, target) != 0)
      return 0;
   if (!prior->has_range || !has_range)
      return 1;
   return range_start <= prior->range_end && prior->range_start <= range_end;
}

liveness_progress_action_t liveness_progress_observe(liveness_progress_state_t *state,
                                                     const char *tool, const char *target,
                                                     int range_start, int range_end, int has_range,
                                                     int successful, int mutation)
{
   if (!state || !successful)
      return LIVENESS_PROGRESS_NONE;

   if (mutation)
   {
      int successful_mutations = state->successful_mutations + 1;
      memset(state, 0, sizeof(*state));
      state->successful_mutations = successful_mutations;
      return LIVENESS_PROGRESS_NONE;
   }

   state->calls_since_mutation++;
   if (state->checkpoints > 0)
      state->calls_since_checkpoint++;

   if (tool && tool[0] && target && target[0])
   {
      int duplicate = 0;
      for (int i = 0; i < state->window_count; i++)
      {
         if (progress_retrieval_matches(&state->window[i], tool, target, range_start, range_end,
                                        has_range))
         {
            duplicate = 1;
            break;
         }
      }
      if (duplicate)
         state->duplicate_hits++;

      liveness_progress_retrieval_t *slot = &state->window[state->window_next];
      memset(slot, 0, sizeof(*slot));
      snprintf(slot->tool, sizeof(slot->tool), "%s", tool);
      snprintf(slot->target, sizeof(slot->target), "%s", target);
      slot->range_start = range_start;
      slot->range_end = range_end;
      slot->has_range = has_range != 0;
      state->window_next = (state->window_next + 1) % LIVENESS_PROGRESS_WINDOW;
      if (state->window_count < LIVENESS_PROGRESS_WINDOW)
         state->window_count++;
   }

   if (state->checkpoints == 0 && (state->calls_since_mutation >= LIVENESS_PROGRESS_INITIAL_CALLS ||
                                   state->duplicate_hits >= LIVENESS_PROGRESS_DUPLICATE_HITS))
   {
      state->checkpoints = 1;
      state->calls_since_checkpoint = 0;
      return LIVENESS_PROGRESS_CHECKPOINT;
   }
   if (state->checkpoints > 0 && state->calls_since_checkpoint >= LIVENESS_PROGRESS_FOLLOWUP_CALLS)
   {
      state->checkpoints++;
      state->calls_since_checkpoint = 0;
      return state->checkpoints >= 3 ? LIVENESS_PROGRESS_ABORT : LIVENESS_PROGRESS_ESCALATE;
   }
   return LIVENESS_PROGRESS_NONE;
}

void liveness_format_progress_hint(const liveness_progress_state_t *state,
                                   liveness_progress_action_t action, char *buf, size_t bufsz)
{
   if (!buf || bufsz == 0)
      return;
   int calls = state ? state->calls_since_mutation : 0;
   int duplicates = state ? state->duplicate_hits : 0;
   if (action == LIVENESS_PROGRESS_ESCALATE)
   {
      snprintf(buf, bufsz,
               "No-progress escalation: this write-capable task has completed %d successful "
               "tool calls without an edit (%d repeated or overlapping retrievals). You must "
               "now make the smallest justified edit and run focused verification, or return "
               "a specific blocker. Do not spend more calls on broad repository exploration or "
               "reread ranges already present in the transcript.",
               calls, duplicates);
      return;
   }
   snprintf(buf, bufsz,
            "Progress checkpoint: this write-capable task has completed %d successful tool "
            "calls without an edit (%d repeated or overlapping retrievals). Stop gathering "
            "broadly. State a concrete defect hypothesis, then make the smallest justified edit "
            "or run the decisive test. If blocked, return the blocker explicitly. Reuse earlier "
            "results instead of rereading them.",
            calls, duplicates);
}

static liveness_classifier_fn g_liveness_classifier;

void liveness_register_classifier_provider(liveness_classifier_fn provider)
{
   g_liveness_classifier = provider;
}

int liveness_is_empty_response(const char *content)
{
   if (!content)
      return 1;
   for (const char *p = content; *p; p++)
      if (!isspace((unsigned char)*p))
         return 0;
   return 1; /* all whitespace (or empty string) */
}

unsigned liveness_classify_response(const char *content)
{
   if (liveness_is_empty_response(content))
      return LIVENESS_VERDICT_EMPTY | LIVENESS_VERDICT_DEGENERATE;
   if (!g_liveness_classifier)
      return 0;
   unsigned verdict = 0;
   if (g_liveness_classifier(content, strlen(content), &verdict) != 0)
      return 0;
   return verdict;
}

int liveness_is_degenerate_response(const char *content)
{
   return (liveness_classify_response(content) & LIVENESS_VERDICT_DEGENERATE) != 0;
}

int liveness_is_unexecuted_tool_plan_response(const char *content)
{
   return (liveness_classify_response(content) & LIVENESS_VERDICT_UNEXECUTED_PLAN) != 0;
}

int liveness_is_premature_stop_response(const char *content)
{
   return (liveness_classify_response(content) & LIVENESS_VERDICT_PREMATURE_STOP) != 0;
}

void liveness_tool_signature(const char *tool, const char *args, char *out, size_t cap)
{
   static const char key[] = "\"max_results\":";
   const char *a = args ? args : "";
   const char *hit = strstr(a, key);
   /* A real key follows '{' or ','; inside a string value the quote is escaped. */
   while (hit && (hit == a || (hit[-1] != '{' && hit[-1] != ',')))
      hit = strstr(hit + 1, key);
   size_t head = hit ? (size_t)(hit - a) : strlen(a);
   const char *tail = hit ? hit + strcspn(hit, ",}") : "";
   if (hit && a[head - 1] == ',')
      head--; /* drop the separator before the key, or the one after it */
   else if (*tail == ',')
      tail++;
   char args_sig[201];
   snprintf(args_sig, sizeof args_sig, "%.*s%s", (int)(head > 200 ? 200 : head), a, tail);
   snprintf(out, cap, "%s:%s", tool ? tool : "", args_sig);
}

int liveness_circuit_breaker_tripped(int total_triggers)
{
   return total_triggers >= LIVENESS_REPEAT_ABORT_THRESHOLD;
}

liveness_final_response_mode_t
liveness_final_response_mode(int turn, int max_turns, int total_tool_calls, int final_after_turns)
{
   /* The hard boundary does not depend on prior tool use. The budget is ending
    * either way, and total_tool_calls counts calls that LANDED: a delegate
    * whose every attempt was denied by policy or emptied by compaction has done
    * nothing but call tools while this count stayed at zero. Gating the hard
    * turn on it let exactly that delegate spend all its turns and return
    * nothing, which is what "max turns exhausted without final response" is. */
   if (max_turns > 1 && turn >= max_turns - 1)
      return LIVENESS_FINAL_RESPONSE_HARD;

   /* The soft, role-policy threshold still does: nudging an agent that has not
    * done anything yet, while turns remain, is just noise. */
   if (total_tool_calls <= 0)
      return LIVENESS_FINAL_RESPONSE_NONE;

   if (final_after_turns > 0 && turn >= final_after_turns)
      return LIVENESS_FINAL_RESPONSE_SOFT;

   return LIVENESS_FINAL_RESPONSE_NONE;
}

int liveness_final_response_allows_tools(liveness_final_response_mode_t mode)
{
   return mode == LIVENESS_FINAL_RESPONSE_NONE;
}
