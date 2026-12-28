/* liveness.c: delegate liveness detection utilities.
 *
 * Pure helper functions; no I/O, no database access, no LLM calls.
 * See headers/liveness.h for the public API. */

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

static int tool_markup_line(const char *start, const char *end)
{
   const size_t tool_close_len = sizeof("</tool_call>") - 1;
   const size_t fn_close_len = sizeof("</function>") - 1;
   const size_t param_close_len = sizeof("</parameter>") - 1;
   const size_t tool_open_len = sizeof("<tool_call") - 1;
   const size_t fn_open_len = sizeof("<function=") - 1;
   const size_t param_open_len = sizeof("<parameter") - 1;
   const size_t invoke_open_len = sizeof("<invoke") - 1;
   const size_t invoke_close_len = sizeof("</invoke>") - 1;
   const size_t channel_call_len = sizeof("<|channel>call:") - 1;
   const size_t bracket_tool_open_len = sizeof("[TOOL_CALL]") - 1;
   const size_t bracket_tools_open_len = sizeof("[TOOL_CALLS]") - 1;
   const size_t bracket_tool_close_len = sizeof("[/TOOL_CALL]") - 1;

   while (start < end && isspace((unsigned char)*start))
      start++;
   while (end > start && isspace((unsigned char)end[-1]))
      end--;

   size_t len = (size_t)(end - start);
   if (len == 0)
      return 0;

   return (len == tool_close_len && strncmp(start, "</tool_call>", tool_close_len) == 0) ||
          (len == fn_close_len && strncmp(start, "</function>", fn_close_len) == 0) ||
          (len == param_close_len && strncmp(start, "</parameter>", param_close_len) == 0) ||
          (len >= tool_open_len && strncmp(start, "<tool_call", tool_open_len) == 0) ||
          (len >= fn_open_len && strncmp(start, "<function=", fn_open_len) == 0) ||
          (len >= param_open_len && strncmp(start, "<parameter", param_open_len) == 0) ||
          (len >= invoke_open_len && strncmp(start, "<invoke", invoke_open_len) == 0) ||
          (len == invoke_close_len && strncmp(start, "</invoke>", invoke_close_len) == 0) ||
          (len >= channel_call_len && strncmp(start, "<|channel>call:", channel_call_len) == 0) ||
          (len == bracket_tool_open_len &&
           strncmp(start, "[TOOL_CALL]", bracket_tool_open_len) == 0) ||
          (len >= bracket_tools_open_len &&
           strncmp(start, "[TOOL_CALLS]", bracket_tools_open_len) == 0) ||
          (len == bracket_tool_close_len &&
           strncmp(start, "[/TOOL_CALL]", bracket_tool_close_len) == 0);
}

static int diff_fragment_line(const char *start, const char *end)
{
   while (start < end && isspace((unsigned char)*start))
      start++;
   while (end > start && isspace((unsigned char)end[-1]))
      end--;
   if (end <= start)
      return 0;
   return (*start == '+' || *start == '-') && end - start > 1;
}

static int prose_line(const char *start, const char *end)
{
   int words = 0;
   int in_word = 0;
   int word_len = 0;
   int has_space = 0;

   for (const char *p = start; p < end; p++)
   {
      unsigned char ch = (unsigned char)*p;
      if (isspace(ch))
         has_space = 1;
      if (isalpha(ch))
      {
         if (!in_word)
         {
            in_word = 1;
            word_len = 0;
         }
         word_len++;
      }
      else
      {
         if (in_word && word_len >= 2)
            words++;
         in_word = 0;
         word_len = 0;
      }
   }
   if (in_word && word_len >= 2)
      words++;
   return has_space && words >= 3;
}

static int line_starts_with_any(const char *start, const char *end, const char *const *prefixes)
{
   while (start < end && isspace((unsigned char)*start))
      start++;
   for (int i = 0; prefixes[i]; i++)
   {
      size_t n = strlen(prefixes[i]);
      if ((size_t)(end - start) >= n && strncmp(start, prefixes[i], n) == 0)
         return 1;
   }
   return 0;
}

static int line_contains_ci(const char *start, const char *end, const char *needle)
{
   size_t needle_len = strlen(needle);
   if (needle_len == 0)
      return 1;
   int c0 = tolower((unsigned char)needle[0]);
   for (const char *p = start; p + needle_len <= end; p++)
   {
      if (tolower((unsigned char)*p) != c0)
         continue;
      size_t i = 1;
      for (; i < needle_len; i++)
      {
         if (tolower((unsigned char)p[i]) != tolower((unsigned char)needle[i]))
            break;
      }
      if (i == needle_len)
         return 1;
   }
   return 0;
}

static int line_contains_any_ci(const char *start, const char *end, const char *const *needles)
{
   for (int i = 0; needles[i]; i++)
      if (line_contains_ci(start, end, needles[i]))
         return 1;
   return 0;
}

static int line_starts_with_any_ci(const char *start, const char *end, const char *const *prefixes)
{
   while (start < end && isspace((unsigned char)*start))
      start++;
   for (int i = 0; prefixes[i]; i++)
   {
      size_t n = strlen(prefixes[i]);
      if ((size_t)(end - start) >= n)
      {
         size_t j = 0;
         for (; j < n; j++)
            if (tolower((unsigned char)start[j]) != tolower((unsigned char)prefixes[i][j]))
               break;
         if (j == n)
            return 1;
      }
   }
   return 0;
}

static int line_has_future_tool_intent(const char *start, const char *end)
{
   static const char *const intents[] = {"I'll ", "I will ", "I am going to ", "I'm going to ",
                                         NULL};
   static const char *const verbs[] = {"inspect", "read",   "check", "explore",
                                       "run",     "search", NULL};
   return line_starts_with_any(start, end, intents) && line_contains_any_ci(start, end, verbs);
}

static int line_has_action_verb(const char *start, const char *end)
{
   static const char *const verbs[] = {"inspect",  "read",    "check",     "explore",     "run",
                                       "search",   "edit",    "update",    "fix",         "test",
                                       "verify",   "build",   "write",     "create",      "modify",
                                       "refactor", "debug",   "implement", "investigate", "apply",
                                       "patch",    "execute", "add",       "remove",      NULL};
   return line_contains_any_ci(start, end, verbs);
}

static int text_declares_blocker(const char *content)
{
   static const char *const blockers[] = {
       "blocked by",          "i am blocked",       "i'm blocked",
       "cannot proceed",      "can't proceed",      "permission denied",
       "unable to access",    "unable to run",      "not authorized",
       "missing credentials", "requires human",     "human approval",
       "needs your input",    "need your decision", NULL};
   return line_contains_any_ci(content, content + strlen(content), blockers);
}

static int line_has_trailing_next_step(const char *start, const char *end)
{
   static const char *const prefixes[] = {
       "i'll now ",     "i will now ",   "next, i'll ",  "next i'll ",  "next, i will ",
       "next i will ",  "now i'll ",     "now, i'll ",   "now i will ", "now, i will ",
       "let me now ",   "next, let me ", "next let me ", "now let me ", "i am going to ",
       "i'm going to ", "first, i'll ",  "first i'll ",  NULL};
   return line_starts_with_any_ci(start, end, prefixes) && line_has_action_verb(start, end);
}

static int line_has_user_punt(const char *start, const char *end)
{
   static const char *const punts[] = {"next, you can run",
                                       "next you can run",
                                       "you can now run",
                                       "you should now run",
                                       "you will need to finish",
                                       "you'll need to finish",
                                       "you will need to implement",
                                       "you'll need to implement",
                                       "you will need to update",
                                       "you'll need to update",
                                       "remaining steps to complete",
                                       "left as an exercise",
                                       "to finish this, you",
                                       "to complete this, you",
                                       "please run the tests to verify",
                                       "would you like me to continue",
                                       "would you like me to proceed",
                                       "want me to continue",
                                       "want me to proceed",
                                       "shall i continue",
                                       "shall i proceed",
                                       "let me know if you want me to",
                                       "let me know if you'd like me to",
                                       "if you'd like me to continue",
                                       "if you want me to continue",
                                       NULL};
   return line_contains_any_ci(start, end, punts);
}

static int line_looks_like_shell_command(const char *start, const char *end)
{
   static const char *const commands[] = {
       "aimee ",   "./aimee ", "rg ",  "grep ",    "find ", "fd ",    "ls ",
       "sed ",     "cat ",     "git ", "sqlite3 ", "make ", "cmake ", "python ",
       "python3 ", "dd ",      "awk ", "jq ",      "head ", "tail ",  NULL};
   return line_starts_with_any(start, end, commands);
}

int liveness_is_empty_response(const char *content)
{
   if (!content)
      return 1;
   const char *p = content;
   while (*p)
   {
      if (!isspace((unsigned char)*p))
         return 0;
      p++;
   }
   return 1; /* all whitespace (or empty string) */
}

int liveness_is_degenerate_response(const char *content)
{
   if (liveness_is_empty_response(content))
      return 1;

   const char *trimmed = content;
   while (isspace((unsigned char)*trimmed))
      trimmed++;
   if (*trimmed == '$')
   {
      const char *p = trimmed + 1;
      while (isalnum((unsigned char)*p) || *p == '_' || *p == '-')
         p++;
      if (p > trimmed + 1 && *p == '{' && strchr(p + 1, '}'))
      {
         const char *end = strrchr(p + 1, '}') + 1;
         while (isspace((unsigned char)*end))
            end++;
         if (*end == '\0')
            return 1;
      }
   }
   if (strstr(trimmed, "[TOOL_CALL]") && strstr(trimmed, "[/TOOL_CALL]"))
      return 1;
   /* A complete <tool_call> block whose body carries JSON is a real, unexecuted
    * tool call leaked into the final answer (weak models sometimes narrate then
    * emit one). An *empty* <tool_call></tool_call> merely mentioned in prose is
    * fine, so require a "{" in the body to distinguish a leaked call from a
    * mention. For code roles the real calls were already executed upstream. */
   {
      const char *tc = strstr(trimmed, "<tool_call>");
      const char *tce = tc ? strstr(tc, "</tool_call>") : NULL;
      if (tce && memchr(tc, '{', (size_t)(tce - tc)))
         return 1;
      /* The XML form carries <function=name> instead of JSON. Like the JSON rule,
       * this needs the opening tag directly inside the block; the closing tag may
       * be missing when the model stopped mid-call. */
      const char *fn = tc ? tc + sizeof("<tool_call>") - 1 : NULL;
      while (fn && isspace((unsigned char)*fn))
         fn++;
      if (fn && strncmp(fn, "<function=", sizeof("<function=") - 1) == 0)
         return 1;
   }

   int signal = 0;
   int alpha = 0;
   int digit = 0;
   int punctuation = 0;
   int nonspace = 0;
   unsigned char seen[256] = {0};
   int unique_nonspace = 0;
   int repeated_quote_lines = 0;
   int tool_markup_lines = 0;
   int diff_fragment_lines = 0;
   int prose_lines = 0;
   const char *line = content;
   for (const char *p = content;; p++)
   {
      unsigned char ch = (unsigned char)*p;
      if (isalnum(ch))
      {
         signal++;
         if (isalpha(ch))
            alpha++;
         else if (isdigit(ch))
            digit++;
      }
      else if (!isspace(ch))
         punctuation++;
      if (*p && !isspace(ch))
      {
         nonspace++;
         if (!seen[ch])
         {
            seen[ch] = 1;
            unique_nonspace++;
         }
      }

      if (*p == '\n' || *p == '\0')
      {
         const char *start = line;
         const char *end = p;
         while (start < end && isspace((unsigned char)*start))
            start++;
         while (end > start && isspace((unsigned char)end[-1]))
            end--;
         int is_tool_markup = tool_markup_line(start, end);
         int is_diff_fragment = diff_fragment_line(start, end);
         if (is_tool_markup)
            tool_markup_lines++;
         if (is_diff_fragment)
            diff_fragment_lines++;
         if (!is_tool_markup && !is_diff_fragment && prose_line(start, end))
            prose_lines++;
         if (end - start == 1 && (*start == '"' || *start == '\'' || *start == '`'))
            repeated_quote_lines++;
         line = p + 1;
      }
      if (*p == '\0')
         break;
   }

   if (signal == 0 && punctuation > 0)
      return 1;
   if (tool_markup_lines >= 2 && prose_lines == 0)
      return 1;
   if (diff_fragment_lines >= 2 && prose_lines == 0)
      return 1;
   if (repeated_quote_lines >= 8 && signal < 8)
      return 1;
   if (alpha == 0 && digit > 0 && punctuation > 0 && nonspace >= 32)
      return 1;
   if (nonspace >= 64 && unique_nonspace <= 4)
      return 1;
   return 0;
}

int liveness_is_unexecuted_tool_plan_response(const char *content)
{
   if (liveness_is_empty_response(content))
      return 0;

   int future_intent = 0;
   int fenced = 0;
   int in_fence = 0;
   int command_lines = 0;
   int prose_lines = 0;
   const char *line = content;
   for (const char *p = content;; p++)
   {
      if (*p == '\n' || *p == '\0')
      {
         const char *start = line;
         const char *end = p;
         while (start < end && isspace((unsigned char)*start))
            start++;
         while (end > start && isspace((unsigned char)end[-1]))
            end--;

         if ((end - start) >= 3 && strncmp(start, "```", 3) == 0)
         {
            in_fence = !in_fence;
            if (in_fence)
               fenced++;
         }
         else if (in_fence)
         {
            if (line_looks_like_shell_command(start, end))
               command_lines++;
         }
         else
         {
            if (line_has_future_tool_intent(start, end))
               future_intent = 1;
            if (prose_line(start, end))
               prose_lines++;
         }

         line = p + 1;
      }
      if (*p == '\0')
         break;
   }

   return future_intent && fenced > 0 && command_lines > 0 && prose_lines <= 2;
}

int liveness_is_premature_stop_response(const char *content)
{
   if (liveness_is_empty_response(content))
      return 0;
   int blocked = text_declares_blocker(content);

   int future_intent = 0;
   int fenced = 0;
   int in_fence = 0;
   int command_lines = 0;
   int prose_lines = 0;
   int has_user_punt = 0;
   const char *last_prose_start = NULL;
   const char *last_prose_end = NULL;
   const char *line = content;
   for (const char *p = content;; p++)
   {
      if (*p == '\n' || *p == '\0')
      {
         const char *start = line;
         const char *end = p;
         while (start < end && isspace((unsigned char)*start))
            start++;
         while (end > start && isspace((unsigned char)end[-1]))
            end--;

         if ((end - start) >= 3 && strncmp(start, "```", 3) == 0)
         {
            in_fence = !in_fence;
            if (in_fence)
               fenced++;
         }
         else if (in_fence)
         {
            if (line_looks_like_shell_command(start, end))
               command_lines++;
         }
         else if (start < end)
         {
            if (line_has_future_tool_intent(start, end))
               future_intent = 1;
            if (!blocked && line_has_user_punt(start, end))
               has_user_punt = 1;
            if (prose_line(start, end))
            {
               prose_lines++;
               last_prose_start = start;
               last_prose_end = end;
            }
         }
         line = p + 1;
      }
      if (*p == '\0')
         break;
   }

   if (future_intent && fenced > 0 && command_lines > 0 && prose_lines <= 2)
      return 1;
   if (blocked)
      return 0;
   if (has_user_punt)
      return 1;
   return last_prose_start && line_has_trailing_next_step(last_prose_start, last_prose_end);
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
