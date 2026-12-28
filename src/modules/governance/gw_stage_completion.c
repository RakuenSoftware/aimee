/* gw_stage_completion.c -- universal, TUI-agnostic completion-quality gateway stage.
 *
 * Operates on Aimee's canonical IR (`aimee_request_t` / `aimee_response_t`) so
 * every TUI routed through Aimee's OpenAI Chat, OpenAI Responses, or Anthropic
 * Messages ingress gets automatic pseudo-completion enforcement with zero
 * plugins and zero client-specific hooks. */
#include "gw_stage_completion.h"

#include "cJSON.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GW_COMPLETION_DEFAULT_MAX 3
#define GW_COMPLETION_HARD_MAX    6
#define GW_MAX_TODOS              16
#define GW_TODO_LEN               200
#define GW_MAX_EDITED_FILES       24
#define GW_MAX_VERIFY_CALLS       32
#define GW_JUDGE_RING_SIZE        32
#define GW_JUDGE_GAPS_LEN         1024

static atomic_ulong g_completion_call_seq = 1;

static atomic_flag g_judge_lock = ATOMIC_FLAG_INIT;
static gw_completion_judge_fn g_judge_fn = NULL;
static void *g_judge_ud = NULL;

typedef struct
{
   char call_id[80];
   char gaps[GW_JUDGE_GAPS_LEN];
} gw_judge_note_t;

static gw_judge_note_t g_judge_ring[GW_JUDGE_RING_SIZE];
static size_t g_judge_ring_next = 0;

static void judge_lock(void)
{
   while (atomic_flag_test_and_set_explicit(&g_judge_lock, memory_order_acquire))
   {
   }
}

static void judge_unlock(void)
{
   atomic_flag_clear_explicit(&g_judge_lock, memory_order_release);
}

void gw_completion_set_judge(gw_completion_judge_fn fn, void *ud)
{
   judge_lock();
   g_judge_fn = fn;
   g_judge_ud = ud;
   judge_unlock();
}

static void judge_note_store(const char *call_id, const char *gaps)
{
   if (!call_id || !call_id[0] || !gaps || !gaps[0])
      return;
   judge_lock();
   gw_judge_note_t *slot = &g_judge_ring[g_judge_ring_next % GW_JUDGE_RING_SIZE];
   g_judge_ring_next++;
   snprintf(slot->call_id, sizeof slot->call_id, "%s", call_id);
   snprintf(slot->gaps, sizeof slot->gaps, "%s", gaps);
   judge_unlock();
}

static int judge_note_lookup(const char *call_id, char *out, size_t out_sz)
{
   if (!call_id || !call_id[0] || !out || out_sz == 0)
      return 0;
   out[0] = '\0';
   int found = 0;
   judge_lock();
   for (size_t i = 0; i < GW_JUDGE_RING_SIZE; i++)
   {
      if (strcmp(g_judge_ring[i].call_id, call_id) == 0 && g_judge_ring[i].gaps[0])
      {
         snprintf(out, out_sz, "%s", g_judge_ring[i].gaps);
         found = 1;
         break;
      }
   }
   judge_unlock();
   return found;
}

/* ── string / env helpers ────────────────────────────────────────────────── */

static int text_has_ci(const char *haystack, const char *needle)
{
   if (!haystack || !needle || !needle[0])
      return 0;
   int c0 = tolower((unsigned char)needle[0]);
   size_t nn = strlen(needle);
   for (const char *h = haystack; *h; h++)
   {
      if (tolower((unsigned char)*h) != c0)
         continue;
      size_t i = 1;
      while (i < nn && h[i] && tolower((unsigned char)h[i]) == tolower((unsigned char)needle[i]))
         i++;
      if (i == nn)
         return 1;
   }
   return 0;
}

static int text_has_any_ci(const char *haystack, const char *const *needles)
{
   if (!haystack || !haystack[0])
      return 0;
   for (int i = 0; needles[i]; i++)
      if (text_has_ci(haystack, needles[i]))
         return 1;
   return 0;
}

static int text_starts_with_ci(const char *s, const char *prefix)
{
   if (!s || !prefix)
      return 0;
   while (*s && isspace((unsigned char)*s))
      s++;
   while (*prefix)
   {
      if (!*s || tolower((unsigned char)*s) != tolower((unsigned char)*prefix))
         return 0;
      s++;
      prefix++;
   }
   return 1;
}

static int text_starts_with_any_ci(const char *s, const char *const *prefixes)
{
   if (!s || !s[0])
      return 0;
   for (int i = 0; prefixes[i]; i++)
      if (text_starts_with_ci(s, prefixes[i]))
         return 1;
   return 0;
}

static int text_eq_ci(const char *a, const char *b)
{
   if (!a || !b)
      return 0;
   while (*a && *b)
   {
      if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
         return 0;
      a++;
      b++;
   }
   return *a == '\0' && *b == '\0';
}

static int text_eq_any_ci(const char *s, const char *const *candidates)
{
   if (!s || !s[0])
      return 0;
   for (int i = 0; candidates[i]; i++)
      if (text_eq_ci(s, candidates[i]))
         return 1;
   return 0;
}

static int json_has_any_text_ci(const cJSON *node, const char *const *needles)
{
   if (!node)
      return 0;
   if (cJSON_IsString(node) && text_has_any_ci(node->valuestring, needles))
      return 1;
   const cJSON *child;
   cJSON_ArrayForEach(child, node) if (json_has_any_text_ci(child, needles)) return 1;
   return 0;
}

static const char *json_first_string(const cJSON *obj, const char *const *keys)
{
   if (!cJSON_IsObject(obj))
      return NULL;
   for (int i = 0; keys[i]; i++)
   {
      const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, keys[i]));
      if (v && v[0])
         return v;
   }
   return NULL;
}

static void append_str(char *buf, size_t cap, size_t *pos, const char *text)
{
   if (!buf || cap == 0 || !pos || !text || *pos >= cap - 1)
      return;
   size_t avail = cap - 1 - *pos;
   size_t n = strlen(text);
   if (n > avail)
      n = avail;
   memcpy(buf + *pos, text, n);
   *pos += n;
   buf[*pos] = '\0';
}

static int env_flag_enabled(const char *env_name)
{
   const char *v = getenv(env_name);
   if (!v || !v[0])
      return 1;
   return !(strcmp(v, "0") == 0 || text_eq_ci(v, "false") || text_eq_ci(v, "off"));
}

static int completion_max_continuations(void)
{
   if (!env_flag_enabled("AIMEE_COMPLETION_GATE"))
      return 0;
   const char *v = getenv("AIMEE_COMPLETION_MAX_CONTINUATIONS");
   if (v && v[0])
   {
      int n = atoi(v);
      if (n <= 0)
         return 0;
      return n > GW_COMPLETION_HARD_MAX ? GW_COMPLETION_HARD_MAX : n;
   }
   return GW_COMPLETION_DEFAULT_MAX;
}

/* ── tool classification ─────────────────────────────────────────────────── */

static int name_is_edit(const char *name)
{
   static const char *const sub[] = {"apply_patch", "edit_file", "write_file", "str_replace", NULL};
   static const char *const exact[] = {"edit",  "write",   "multiedit", "notebookedit",
                                       "patch", "replace", NULL};
   return text_has_any_ci(name, sub) || text_eq_any_ci(name, exact);
}

static int name_is_todo(const char *name)
{
   static const char *const exact[] = {"todowrite", "todo_write", "write_todos", NULL};
   return text_eq_any_ci(name, exact);
}

static int name_is_shell(const char *name)
{
   static const char *const exact[] = {"exec_command",      "bash",     "shell",
                                       "run_command",       "terminal", "execute_command",
                                       "run_shell_command", NULL};
   return text_eq_any_ci(name, exact);
}

static int block_is_edit(const aimee_block_t *block)
{
   static const char *const shell_edits[] = {"apply_patch", "sed -i", "perl -pi",
                                             "cat >",       "tee ",   NULL};
   return block &&
          (name_is_edit(block->tool_name) || json_has_any_text_ci(block->tool_input, shell_edits));
}

static int block_is_completion(const aimee_block_t *block)
{
   return block && block->tool_id &&
          strncmp(block->tool_id, AIMEE_COMPLETION_CALL_PREFIX,
                  strlen(AIMEE_COMPLETION_CALL_PREFIX)) == 0;
}

static int ir_shell_tool(const aimee_request_t *request, const char **name, const char **key)
{
   if (!request)
      return 0;
   static const char *const preferred[] = {
       "exec_command",      "Bash", "bash", "shell", "run_command", "terminal", "execute_command",
       "run_shell_command", NULL};
   for (int p = 0; preferred[p]; p++)
      for (int i = 0; i < request->n_tools; i++)
      {
         const aimee_tool_t *tool = &request->tools[i];
         if (!tool->name || strcmp(tool->name, preferred[p]))
            continue;
         const cJSON *properties = cJSON_GetObjectItemCaseSensitive(tool->schema, "properties");
         *name = tool->name;
         *key = cJSON_GetObjectItemCaseSensitive(properties, "cmd") ? "cmd" : "command";
         return 1;
      }
   return 0;
}

/* ── prompt / text classifiers ───────────────────────────────────────────── */

static int text_has_word_ci(const char *haystack, const char *needle)
{
   if (!haystack || !needle || !needle[0])
      return 0;
   int c0 = tolower((unsigned char)needle[0]);
   size_t nn = strlen(needle);
   for (const char *h = haystack; *h; h++)
   {
      if (tolower((unsigned char)*h) != c0)
         continue;
      if (h > haystack && (isalnum((unsigned char)h[-1]) || h[-1] == '_'))
         continue;
      size_t i = 1;
      while (i < nn && h[i] && tolower((unsigned char)h[i]) == tolower((unsigned char)needle[i]))
         i++;
      if (i == nn)
         return 1;
   }
   return 0;
}

static int prompt_is_actionable(const char *prompt)
{
   if (!prompt)
      return 0;
   while (*prompt && isspace((unsigned char)*prompt))
      prompt++;
   size_t len = strlen(prompt);
   while (len > 0 && isspace((unsigned char)prompt[len - 1]))
      len--;
   if (len < 6)
      return 0;

   static const char *const acks[] = {"thanks", "thank you", "looks good", "lgtm", "sounds good",
                                      "got it", "great",     "awesome",    NULL};
   if (len <= 20 && text_starts_with_any_ci(prompt, acks))
      return 0;

   static const char *const actions[] = {
       "implement", "fix ",     "fix\n",     "build ",   "refactor",  "add ",      "create ",
       "write ",    "edit ",    "update ",   "modify ",  "migrate",   "wire ",     "remove ",
       "delete ",   "replace ", "debug ",    "resolve ", "complete ", "finish ",   "do all",
       "do it",     "set up",   "configure", "convert ", "extract ",  "integrate", "enforce ",
       "make sure", "ensure ",  "clean up",  "rename ",  "split ",    "merge ",    "upgrade ",
       "patch ",    "repair ",  "run tests", "verify ",  "automate",  "make it ",  NULL};
   int has_action = 0;
   for (int i = 0; actions[i]; i++)
   {
      if (text_has_word_ci(prompt, actions[i]))
      {
         has_action = 1;
         break;
      }
   }

   static const char *const qstarts[] = {
       "what ",    "why ",    "how does ", "how do ",    "how can ",   "where ", "who ",
       "when ",    "which ",  "explain ",  "describe ",  "summarize ", "list ",  "show me ",
       "tell me ", "review ", "is there ", "are there ", "does ",      "do we ", NULL};
   if ((text_starts_with_any_ci(prompt, qstarts) || prompt[len - 1] == '?') && !has_action)
      return 0;
   if (has_action)
      return 1;
   if ((strstr(prompt, "\n1.") || strstr(prompt, "\n- ")) &&
       (strstr(prompt, "\n2.") || strstr(prompt, "\n- ") != strrchr(prompt, '-')))
      return 1;
   return 0;
}

static int prompt_requests_verification(const char *prompt)
{
   static const char *const cues[] = {"test",  "verify", "build", "compile", "lint",
                                      "ctest", "pytest", "pass",  NULL};
   return text_has_any_ci(prompt, cues);
}

static int cmd_is_verify_or_build(const char *cmd)
{
   static const char *const patterns[] = {
       "make",    "cmake",    "ctest",    "pytest",   "cargo test", "cargo build", "cargo check",
       "go test", "go build", "npm test", "npm run ", "bun test",   "vitest",      "jest",
       "mypy",    "ruff",     "eslint",   "tsc",      "unit-test",  "test_",       "./test",
       "gcc ",    "clang ",   "ninja",    NULL};
   return text_has_any_ci(cmd, patterns);
}

static int result_indicates_failure(const char *text, int is_error_flag)
{
   if (is_error_flag)
      return 1;
   if (!text || !text[0])
      return 0;
   const char *ec = strstr(text, "Exit code:");
   if (!ec)
      ec = strstr(text, "exit code:");
   if (!ec)
      ec = strstr(text, "exit status ");
   if (ec)
   {
      const char *p = ec;
      while (*p && !isdigit((unsigned char)*p) && *p != '-')
         p++;
      if (*p && atoi(p) != 0)
         return 1;
   }
   return strstr(text, "make: ***") != NULL || strstr(text, "Assertion `") != NULL ||
          strstr(text, "Assertion failed") != NULL || strstr(text, "FAILED (") != NULL ||
          strstr(text, "FAILED\n") != NULL || strstr(text, "--- FAIL:") != NULL ||
          strstr(text, "error[E") != NULL || strstr(text, "SyntaxError:") != NULL;
}

static int find_stub_in_text(const char *text, char *excerpt_out, size_t excerpt_sz)
{
   if (!text || !text[0])
      return 0;
   static const char *const markers[] = {"TODO:",
                                         "FIXME:",
                                         "NotImplementedError",
                                         "unimplemented!()",
                                         "todo!()",
                                         "raise NotImplementedError",
                                         "// ... rest of",
                                         "/* ... */",
                                         "/* TODO",
                                         "// TODO\n",
                                         "# TODO\n",
                                         "# FIXME",
                                         NULL};
   /* Fast reject: avoid line-splitting and copying clean files. */
   if (!text_has_any_ci(text, markers))
      return 0;
   const char *line = text;
   while (*line)
   {
      const char *nl = strchr(line, '\n');
      size_t len = nl ? (size_t)(nl - line) : strlen(line);
      char buf[256];
      size_t cpy = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
      memcpy(buf, line, cpy);
      buf[cpy] = '\0';
      const char *trim = buf;
      while (*trim && isspace((unsigned char)*trim))
         trim++;
      if (trim[0] != '-' && text_has_any_ci(buf, markers))
      {
         if (excerpt_out && excerpt_sz > 0)
            snprintf(excerpt_out, excerpt_sz, "%.140s", trim);
         return 1;
      }
      if (!nl)
         break;
      line = nl + 1;
   }
   return 0;
}

static int text_declares_blocker(const char *text)
{
   static const char *const blockers[] = {
       "blocked by",       "i am blocked",        "i'm blocked",         "cannot proceed",
       "can't proceed",    "permission denied",   "unable to access",    "unable to run",
       "not authorized",   "missing credentials", "requires human",      "human approval",
       "needs your input", "need your decision",  "which option do you", NULL};
   return text_has_any_ci(text, blockers);
}

static int line_has_action_verb(const char *start, const char *end)
{
   static const char *const verbs[] = {"inspect",  "read",    "check",     "explore",     "run",
                                       "search",   "edit",    "update",    "fix",         "test",
                                       "verify",   "build",   "write",     "create",      "modify",
                                       "refactor", "debug",   "implement", "investigate", "apply",
                                       "patch",    "execute", "add",       "remove",      NULL};
   size_t len = (size_t)(end - start);
   char buf[512];
   if (len >= sizeof(buf))
      len = sizeof(buf) - 1;
   memcpy(buf, start, len);
   buf[len] = '\0';
   return text_has_any_ci(buf, verbs);
}

static int response_is_premature_punt(const char *text, int allow_zero_edit_plan)
{
   if (!text || !text[0])
      return 0;

   static const char *const user_punts[] = {"next, you can run",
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
   if (text_has_any_ci(text, user_punts))
      return 1;

   static const char *const trailing_next[] = {
       "i'll now ",     "i will now ",   "next, i'll ",  "next i'll ",  "next, i will ",
       "next i will ",  "now i'll ",     "now, i'll ",   "now i will ", "now, i will ",
       "let me now ",   "next, let me ", "next let me ", "now let me ", "i am going to ",
       "i'm going to ", "first, i'll ",  "first i'll ",  NULL};
   static const char *const future_starts[] = {"i'll ", "i will ", "i'm going to ",
                                               "i am going to ", NULL};
   static const char *const cmds[] = {"make ", "cmake ",  "git ",   "rg ",     "grep ",
                                      "sed ",  "pytest ", "cargo ", "go test", "npm ",
                                      "bun ",  "python",  "./",     NULL};

   int in_fence = 0;
   int fenced_cmds = 0;
   int future_intent = 0;
   int prose_lines = 0;
   const char *last_prose_start = NULL;
   const char *last_prose_end = NULL;

   const char *line = text;
   for (const char *p = text;; p++)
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
            in_fence = !in_fence;
         else if (in_fence && start < end)
         {
            if (text_starts_with_any_ci(start, cmds))
               fenced_cmds++;
         }
         else if (!in_fence && start < end)
         {
            prose_lines++;
            last_prose_start = start;
            last_prose_end = end;
            if (text_starts_with_any_ci(start, future_starts) && line_has_action_verb(start, end))
               future_intent = 1;
         }
         line = p + 1;
      }
      if (*p == '\0')
         break;
   }

   if (future_intent && fenced_cmds > 0 && prose_lines <= 3)
      return 1;

   if (last_prose_start && line_has_action_verb(last_prose_start, last_prose_end) &&
       text_starts_with_any_ci(last_prose_start, trailing_next))
      return 1;

   if (allow_zero_edit_plan)
   {
      static const char *const plan_only[] = {"here is the plan",      "here's the plan",
                                              "implementation plan:",  "proposed plan:",
                                              "steps to implement:",   "i would recommend updating",
                                              "to implement this, we", NULL};
      if (text_has_any_ci(text, plan_only))
         return 1;
   }
   return 0;
}

static int response_confirms_related_defect(const char *text)
{
   static const char *const phrases[] = {
       "related finding",    "related issue",   "same issue",       "same defect", "same bug",
       "same vulnerability", "also vulnerable", "other vulnerable", NULL};
   return text_has_any_ci(text, phrases) ||
          (text_has_ci(text, "same") && text_has_ci(text, "pattern"));
}

static int response_defers_repair(const char *text)
{
   static const char *const phrases[] = {
       "not changed", "not touched",   "left unchanged",     "left unresolved", "want me to",
       "if you want", "if you'd like", "optional follow-up", "follow-up",       "follow up",
       NULL};
   return text_has_any_ci(text, phrases);
}

/* ── canonical IR transcript analysis ────────────────────────────────────── */

typedef struct
{
   const char *path;
   int has_stub;
   char stub_excerpt[160];
} gw_edited_file_t;

typedef struct
{
   const char *id;
   const char *cmd;
   int msg_idx;
} gw_verify_call_t;

typedef struct
{
   int last_user_idx;
   char user_prompt[2048];
   int user_prompt_actionable;
   int user_requests_verification;

   int has_edit_any;
   int has_edit_since_user;
   int last_edit_idx;

   int completion_calls_any;
   int completion_calls_since_user;
   int real_tool_calls_since_last_completion;
   const char *last_completion_id;

   char open_todos[GW_MAX_TODOS][GW_TODO_LEN];
   int open_todo_count;

   gw_edited_file_t edited_files[GW_MAX_EDITED_FILES];
   int edited_file_count;

   gw_verify_call_t verify_calls[GW_MAX_VERIFY_CALLS];
   int verify_call_count;
   int last_verify_idx;
   int last_verify_failed;
   const char *last_verify_cmd;
} gw_ir_state_t;

static void record_todo_block(gw_ir_state_t *st, const aimee_block_t *block)
{
   if (!cJSON_IsObject(block->tool_input))
      return;
   const cJSON *todos = cJSON_GetObjectItemCaseSensitive(block->tool_input, "todos");
   if (!cJSON_IsArray(todos))
      return;
   st->open_todo_count = 0;
   const cJSON *it;
   cJSON_ArrayForEach(it, todos)
   {
      if (!cJSON_IsObject(it) || st->open_todo_count >= GW_MAX_TODOS)
         continue;
      const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "status"));
      if (status && (text_eq_ci(status, "completed") || text_eq_ci(status, "done") ||
                     text_eq_ci(status, "cancelled") || text_eq_ci(status, "canceled")))
         continue;
      const char *content = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "content"));
      if (!content || !content[0])
         content = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "title"));
      if (!content || !content[0])
         continue;
      snprintf(st->open_todos[st->open_todo_count++], GW_TODO_LEN, "%s%s%s%.160s",
               (status && status[0]) ? "[" : "", (status && status[0]) ? status : "",
               (status && status[0]) ? "] " : "", content);
   }
}

static void record_edit_block(gw_ir_state_t *st, const aimee_block_t *block, int msg_idx)
{
   st->has_edit_since_user = 1;
   st->last_edit_idx = msg_idx;
   if (!cJSON_IsObject(block->tool_input))
      return;

   static const char *const pkeys[] = {"file_path", "filePath", "path", "notebook_path", NULL};
   const char *path = json_first_string(block->tool_input, pkeys);
   if (!path)
      path = "(edited-file)";

   static const char *const wkeys[] = {"content", "new_string", "newString", "new_source",
                                       "patch",   "command",    "cmd",       NULL};
   const char *written = json_first_string(block->tool_input, wkeys);

   gw_edited_file_t *slot = NULL;
   for (int i = 0; i < st->edited_file_count; i++)
   {
      if (strcmp(st->edited_files[i].path, path) == 0)
      {
         slot = &st->edited_files[i];
         break;
      }
   }
   if (!slot && st->edited_file_count < GW_MAX_EDITED_FILES)
   {
      slot = &st->edited_files[st->edited_file_count++];
      memset(slot, 0, sizeof *slot);
      slot->path = path;
   }
   if (slot && written)
   {
      if (find_stub_in_text(written, slot->stub_excerpt, sizeof slot->stub_excerpt))
         slot->has_stub = 1;
      else
      {
         slot->has_stub = 0;
         slot->stub_excerpt[0] = '\0';
      }
   }
}

static void record_shell_block(gw_ir_state_t *st, const aimee_block_t *block, int msg_idx)
{
   static const char *const ckeys[] = {"command", "cmd", NULL};
   const char *cmd = json_first_string(block->tool_input, ckeys);
   if (cmd && cmd_is_verify_or_build(cmd))
   {
      if (st->verify_call_count < GW_MAX_VERIFY_CALLS)
      {
         gw_verify_call_t *vc = &st->verify_calls[st->verify_call_count++];
         vc->id = block->tool_id ? block->tool_id : "";
         vc->cmd = cmd;
         vc->msg_idx = msg_idx;
      }
      st->last_verify_idx = msg_idx;
      st->last_verify_cmd = cmd;
   }
}

static void extract_tool_result_text(const cJSON *res, char *out, size_t out_sz)
{
   out[0] = '\0';
   if (!res)
      return;
   if (cJSON_IsString(res) && res->valuestring)
   {
      snprintf(out, out_sz, "%s", res->valuestring);
      return;
   }
   if (cJSON_IsArray(res))
   {
      size_t pos = 0;
      const cJSON *sub;
      cJSON_ArrayForEach(sub, res)
      {
         const char *t = cJSON_IsString(sub)
                             ? sub->valuestring
                             : cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sub, "text"));
         if (t && t[0])
            append_str(out, out_sz, &pos, t);
      }
      return;
   }
   if (cJSON_IsObject(res))
   {
      const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "content"));
      if (!t)
         t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "output"));
      if (!t)
         t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(res, "text"));
      if (t)
         snprintf(out, out_sz, "%s", t);
   }
}

static void record_tool_result_block(gw_ir_state_t *st, const aimee_block_t *block)
{
   if (!block->tool_id || !block->tool_id[0])
      return;
   for (int i = st->verify_call_count - 1; i >= 0; i--)
   {
      if (strcmp(st->verify_calls[i].id, block->tool_id) == 0)
      {
         char txt[2048];
         extract_tool_result_text(block->tool_result, txt, sizeof txt);
         st->last_verify_idx = st->verify_calls[i].msg_idx;
         st->last_verify_cmd = st->verify_calls[i].cmd;
         st->last_verify_failed = result_indicates_failure(txt, block->tool_is_error);
         return;
      }
   }
}

static const char *strip_injected_user_prefix(const char *text)
{
   if (!text)
      return NULL;
   static const struct
   {
      const char *open;
      const char *close;
   } tags[] = {
       {"<aimee-persona", "</aimee-persona>"},
       {"<aimee-memory", "</aimee-memory>"},
       {"<aimee-context", "</aimee-context>"},
       {"<aimee-tool-policy", "</aimee-tool-policy>"},
       {"<aimee-completion-policy", "</aimee-completion-policy>"},
       {"<system-reminder", "</system-reminder>"},
       {NULL, NULL},
   };
   const char *p = text;
   for (;;)
   {
      while (*p && isspace((unsigned char)*p))
         p++;
      int stripped = 0;
      for (int i = 0; tags[i].open; i++)
      {
         size_t olen = strlen(tags[i].open);
         if (strncmp(p, tags[i].open, olen) == 0 &&
             (p[olen] == '>' || isspace((unsigned char)p[olen])))
         {
            const char *end = strstr(p + olen, tags[i].close);
            if (!end)
               return NULL;
            p = end + strlen(tags[i].close);
            stripped = 1;
            break;
         }
      }
      if (!stripped)
         break;
   }
   return *p ? p : NULL;
}

static void analyze_ir_request(const aimee_request_t *request, gw_ir_state_t *st)
{
   memset(st, 0, sizeof *st);
   st->last_user_idx = -1;
   st->last_edit_idx = -1;
   st->last_verify_idx = -1;
   if (!request)
      return;

   /* Pass 1: locate the most recent genuine human user text message, ignoring
    * platform-injected persona/memory/policy wrapper blocks. */
   for (int i = 0; i < request->n_messages; i++)
   {
      const aimee_message_t *m = &request->messages[i];
      if (!m->role || strcmp(m->role, "user") != 0)
         continue;
      char tmp[2048];
      tmp[0] = '\0';
      size_t pos = 0;
      for (int j = 0; j < m->n_blocks; j++)
      {
         const aimee_block_t *b = &m->blocks[j];
         if (b->type != AIMEE_BLK_TEXT || !b->text || !b->text[0])
            continue;
         if (b->context.origin == AIMEE_CTX_ORIGIN_PLATFORM)
            continue;
         const char *human = strip_injected_user_prefix(b->text);
         if (!human)
            continue;
         if (pos > 0)
            append_str(tmp, sizeof tmp, &pos, "\n");
         append_str(tmp, sizeof tmp, &pos, human);
      }
      if (pos > 0)
      {
         st->last_user_idx = i;
         snprintf(st->user_prompt, sizeof st->user_prompt, "%s", tmp);
      }
   }

   if (st->user_prompt[0])
   {
      st->user_prompt_actionable = prompt_is_actionable(st->user_prompt);
      st->user_requests_verification = prompt_requests_verification(st->user_prompt);
   }

   /* Pass 2: walk canonical TOOL_USE and TOOL_RESULT blocks. */
   for (int i = 0; i < request->n_messages; i++)
   {
      const aimee_message_t *m = &request->messages[i];
      int after_user = (st->last_user_idx < 0 || i > st->last_user_idx);
      for (int j = 0; j < m->n_blocks; j++)
      {
         const aimee_block_t *b = &m->blocks[j];
         if (b->type == AIMEE_BLK_TOOL_USE && m->role && strcmp(m->role, "assistant") == 0)
         {
            if (block_is_completion(b))
            {
               st->completion_calls_any++;
               st->last_completion_id = b->tool_id;
               if (after_user)
               {
                  st->completion_calls_since_user++;
                  st->real_tool_calls_since_last_completion = 0;
               }
               continue;
            }
            int is_edit = block_is_edit(b);
            if (is_edit)
               st->has_edit_any = 1;
            if (!after_user)
               continue;
            if (st->completion_calls_since_user > 0)
               st->real_tool_calls_since_last_completion++;
            if (name_is_todo(b->tool_name))
               record_todo_block(st, b);
            if (is_edit)
               record_edit_block(st, b, i);
            if (name_is_shell(b->tool_name))
               record_shell_block(st, b, i);
         }
         else if (after_user && b->type == AIMEE_BLK_TOOL_RESULT)
         {
            record_tool_result_block(st, b);
         }
      }
   }
}

static const gw_edited_file_t *first_stub_file(const gw_ir_state_t *st)
{
   for (int i = 0; i < st->edited_file_count; i++)
      if (st->edited_files[i].has_stub)
         return &st->edited_files[i];
   return NULL;
}

static void build_transcript_summary(const gw_ir_state_t *st, char *out, size_t out_sz)
{
   size_t pos = 0;
   out[0] = '\0';
   if (st->edited_file_count > 0)
   {
      append_str(out, out_sz, &pos, "Edited files: ");
      for (int i = 0; i < st->edited_file_count; i++)
      {
         if (i > 0)
            append_str(out, out_sz, &pos, ", ");
         append_str(out, out_sz, &pos, st->edited_files[i].path);
      }
      append_str(out, out_sz, &pos, "\n");
   }
   else
   {
      append_str(out, out_sz, &pos, "Edited files: (none observed)\n");
   }
   if (st->last_verify_cmd && st->last_verify_cmd[0])
   {
      append_str(out, out_sz, &pos, "Last build/test command: ");
      append_str(out, out_sz, &pos, st->last_verify_cmd);
      append_str(out, out_sz, &pos, st->last_verify_failed ? " (FAILED)\n" : " (passed)\n");
   }
   else
   {
      append_str(out, out_sz, &pos, "Last build/test command: (none observed)\n");
   }
}

/* ── policies & public API ───────────────────────────────────────────────── */

static const char tool_policy[] =
    "<aimee-tool-policy>Aimee's CLI is the preferred registered repository-intelligence "
    "surface when a shell tool is available. REQUIRED FIRST STEP: before any repository read, "
    "search, edit, build, or test, run `aimee index investigate \"<plain-language summary "
    "of the task>\"`. Do not substitute an ordinary shell discovery command first. If client "
    "instructions name an exact Aimee executable, use that path; otherwise use `aimee`. If "
    "the command is unavailable, continue with ordinary tools and report the registration "
    "failure. Use targeted Aimee index and memory commands before broad shell searches. If "
    "investigate is unavailable or returns no evidence and the task concerns a repeated code "
    "shape, use `aimee index ast-grep` for that shape before ordinary shell search. MCP is the "
    "alternative only when no CLI is registered or a capability is explicitly MCP-only. For "
    "a requested code repair, scope the work to the defect's root cause, not merely the named "
    "location: before editing, search for the same defect pattern across production code. Any "
    "matching production instance you confirm is part of the repair unless the user explicitly "
    "excluded it. Fix and validate every confirmed matching instance while preserving the "
    "existing success-path contract; do not defer known matching defects as optional follow-up."
    "</aimee-tool-policy>";

static const char completion_policy_siblings[] =
    "<aimee-completion-policy>The preceding response confirmed matching production defects "
    "during an active repair but deferred them. Treat a production instance you independently "
    "confirmed as the same defect as part of the repair unless the user explicitly excluded it. "
    "Your next response must use the available tools to complete every such instance and "
    "validate the full repair before responding. Preserve the existing success-path contract "
    "and avoid unrelated behavior changes. Do not ask permission and do not present known "
    "matching defects as optional follow-up.</aimee-completion-policy>";

static char *append_policy(const char *base, const char *policy)
{
   if (!base)
      base = "";
   size_t size = strlen(base), added = strlen(policy);
   char *merged = malloc(size + added + 2);
   if (!merged)
      return NULL;
   memcpy(merged, base, size);
   if (size)
      merged[size++] = '\n';
   memcpy(merged + size, policy, added + 1);
   return merged;
}

static int request_has_completion_call(const aimee_request_t *request)
{
   if (!request)
      return 0;
   for (int i = 0; i < request->n_messages; i++)
   {
      const aimee_message_t *m = &request->messages[i];
      if (!m->role || strcmp(m->role, "assistant") != 0)
         continue;
      for (int j = 0; j < m->n_blocks; j++)
         if (m->blocks[j].type == AIMEE_BLK_TOOL_USE && block_is_completion(&m->blocks[j]))
            return 1;
   }
   return 0;
}

static int state_is_armed(const gw_ir_state_t *st, int max_cont)
{
   if (st->completion_calls_since_user >= max_cont)
      return 0;
   /* No-progress circuit breaker: if a completion nudge already ran and the
    * model emitted zero real tool calls afterwards, stop intervening. */
   if (st->completion_calls_since_user >= 1 && st->real_tool_calls_since_last_completion == 0)
      return 0;
   return st->has_edit_any || st->open_todo_count > 0 || st->last_verify_failed ||
          st->user_prompt_actionable;
}

int gw_ir_response_completion_armed(const aimee_request_t *request)
{
   const char *name = NULL, *key = NULL;
   int max_cont = completion_max_continuations();
   if (max_cont <= 0 || !ir_shell_tool(request, &name, &key))
      return 0;

   gw_ir_state_t st;
   analyze_ir_request(request, &st);
   return state_is_armed(&st, max_cont);
}

char *gw_ir_request_tool_system_prompt(const aimee_request_t *request, const char *base)
{
   const char *name = NULL, *key = NULL;
   return ir_shell_tool(request, &name, &key) ? append_policy(base, tool_policy) : NULL;
}

char *gw_ir_request_completion_system_prompt(const aimee_request_t *request, const char *base)
{
   /* Fast exit on normal turns without a prior completion-gate marker. */
   if (!request_has_completion_call(request))
      return NULL;

   gw_ir_state_t st;
   analyze_ir_request(request, &st);
   if (st.completion_calls_any == 0 || !st.last_completion_id || !st.last_completion_id[0])
      return NULL;

   char policy[3072];
   size_t ppos = 0;
   policy[0] = '\0';

   const char *tag = st.last_completion_id + strlen(AIMEE_COMPLETION_CALL_PREFIX);
   if (strncmp(tag, "todos_", 6) == 0 && st.open_todo_count > 0)
   {
      append_str(policy, sizeof policy, &ppos,
                 "<aimee-completion-policy>Your preceding response attempted to stop while "
                 "unfinished todo items remain open:\n");
      for (int i = 0; i < st.open_todo_count; i++)
      {
         append_str(policy, sizeof policy, &ppos, "- ");
         append_str(policy, sizeof policy, &ppos, st.open_todos[i]);
         append_str(policy, sizeof policy, &ppos, "\n");
      }
      append_str(policy, sizeof policy, &ppos,
                 "Complete every remaining item using your tools, update the todo statuses to "
                 "completed, and verify your changes before responding. Do not stop early or "
                 "defer remaining work to the user.</aimee-completion-policy>");
   }
   else if (strncmp(tag, "test_", 5) == 0 && st.last_verify_cmd && st.last_verify_cmd[0])
   {
      append_str(policy, sizeof policy, &ppos,
                 "<aimee-completion-policy>Your preceding response attempted to stop after a "
                 "failing build/test command (`");
      append_str(policy, sizeof policy, &ppos, st.last_verify_cmd);
      append_str(
          policy, sizeof policy, &ppos,
          "`) that has not yet passed. Diagnose and fix the failure now, then re-run "
          "verification until it passes cleanly before responding.</aimee-completion-policy>");
   }
   else if (strncmp(tag, "stub_", 5) == 0)
   {
      const gw_edited_file_t *sf = first_stub_file(&st);
      append_str(policy, sizeof policy, &ppos,
                 "<aimee-completion-policy>Your preceding edit left an incomplete placeholder/TODO "
                 "stub");
      if (sf)
      {
         append_str(policy, sizeof policy, &ppos, " in `");
         append_str(policy, sizeof policy, &ppos, sf->path);
         append_str(policy, sizeof policy, &ppos, "` (`");
         append_str(policy, sizeof policy, &ppos, sf->stub_excerpt);
         append_str(policy, sizeof policy, &ppos, "`)");
      }
      append_str(policy, sizeof policy, &ppos,
                 ". Replace every stub/placeholder with complete working code and re-run "
                 "verification before responding.</aimee-completion-policy>");
   }
   else if (strncmp(tag, "verify_", 7) == 0)
   {
      append_str(policy, sizeof policy, &ppos,
                 "<aimee-completion-policy>Your preceding response attempted to stop after editing "
                 "files without running build/test verification afterward, even though the request "
                 "requires verification. Run the relevant build/test command now and confirm it "
                 "passes before responding.</aimee-completion-policy>");
   }
   else if (strncmp(tag, "punt_", 5) == 0)
   {
      append_str(policy, sizeof policy, &ppos,
                 "<aimee-completion-policy>Your preceding response announced unexecuted next steps "
                 "or deferred remaining implementation/verification to the user instead of "
                 "completing it. Use the available tools now to execute every remaining step and "
                 "verify the result before responding. Do not summarize a plan or partial progress "
                 "as done.</aimee-completion-policy>");
   }
   else if (strncmp(tag, "judge_", 6) == 0)
   {
      char gaps[GW_JUDGE_GAPS_LEN] = "";
      (void)judge_note_lookup(st.last_completion_id, gaps, sizeof gaps);
      append_str(policy, sizeof policy, &ppos,
                 "<aimee-completion-policy>An independent completion check against the user's "
                 "original request found unfinished work:\n");
      append_str(policy, sizeof policy, &ppos,
                 gaps[0] ? gaps : "Requested deliverables appear incomplete or unverified.");
      append_str(policy, sizeof policy, &ppos,
                 "\nUse the available tools now to finish every missing item and verify the "
                 "complete result before responding.</aimee-completion-policy>");
   }
   else
   {
      return append_policy(base, completion_policy_siblings);
   }
   return append_policy(base, policy);
}

int gw_ir_response_run_completion(aimee_response_t *response, const aimee_request_t *request)
{
   const char *name = NULL, *key = NULL;
   int max_cont = completion_max_continuations();
   if (!response || max_cont <= 0 || aimee_ir_response_complete_text_valid(response) ||
       response->n_content >= AIMEE_IR_MAX_BLOCKS || !ir_shell_tool(request, &name, &key))
      return 0;

   gw_ir_state_t st;
   analyze_ir_request(request, &st);
   if (!state_is_armed(&st, max_cont))
      return 0;

   char *text = aimee_ir_response_text_alloc(response);
   if (!text)
      return -1;
   if (text_declares_blocker(text))
   {
      free(text);
      return 0;
   }

   const char *reason_tag = NULL;
   char judge_gaps[GW_JUDGE_GAPS_LEN] = "";

   /* 1. Confirmed deferred sibling defects (existing contract) */
   if (st.has_edit_any && response_confirms_related_defect(text) && response_defers_repair(text))
      reason_tag = "siblings";
   /* 2. Open TUI todo items still pending / in_progress */
   else if (st.open_todo_count > 0)
      reason_tag = "todos";
   /* 3. Unfixed failing build/test shell command */
   else if (st.last_verify_failed)
      reason_tag = "test";
   /* 4. Unfinished TODO/placeholder stubs written in edits */
   else if (first_stub_file(&st) != NULL)
      reason_tag = "stub";
   /* 5. Post-edit verification skipped when user asked to test/verify */
   else if (st.has_edit_since_user && st.user_requests_verification &&
            st.last_verify_idx < st.last_edit_idx)
      reason_tag = "verify";
   /* 6. Premature stop / punt prose or zero-edit plan-only stop on actionable task */
   else if (response_is_premature_punt(text, st.user_prompt_actionable && !st.has_edit_since_user))
      reason_tag = "punt";
   /* 7. Independent server-side completion judge (at most once per user request) */
   else if (st.user_prompt_actionable && st.completion_calls_since_user == 0 &&
            env_flag_enabled("AIMEE_COMPLETION_JUDGE"))
   {
      judge_lock();
      gw_completion_judge_fn fn = g_judge_fn;
      void *ud = g_judge_ud;
      judge_unlock();
      if (fn)
      {
         char summary[2048];
         build_transcript_summary(&st, summary, sizeof summary);
         if (fn(st.user_prompt, summary, text, judge_gaps, sizeof judge_gaps, ud) == 1)
            reason_tag = "judge";
      }
   }

   free(text);
   if (!reason_tag)
      return 0;

   aimee_block_t tool = {.type = AIMEE_BLK_TOOL_USE};
   char id[80];
   unsigned long seq = atomic_fetch_add(&g_completion_call_seq, 1);
   snprintf(id, sizeof id, AIMEE_COMPLETION_CALL_PREFIX "%s_%lu", reason_tag, seq);
   tool.tool_id = strdup(id);
   tool.tool_name = strdup(name);
   tool.tool_input = cJSON_CreateObject();
   if (!tool.tool_id || !tool.tool_name || !tool.tool_input ||
       !cJSON_AddStringToObject(tool.tool_input, key, "true"))
   {
      aimee_block_free_contents(&tool);
      return -1;
   }
   aimee_block_t *grown =
       realloc(response->content, (size_t)(response->n_content + 1) * sizeof *grown);
   if (!grown)
   {
      aimee_block_free_contents(&tool);
      return -1;
   }
   aimee_ir_block_set_context(&tool, AIMEE_CTX_ORIGIN_PLATFORM, AIMEE_CTX_AUTH_POLICY,
                              AIMEE_CTX_TRUST_VERIFIED, AIMEE_CTX_SENS_PUBLIC, 1, NULL, NULL, 0);
   response->content = grown;
   response->content[response->n_content++] = tool;
   response->stop_reason = AIMEE_STOP_TOOL_USE;
   free(response->raw_stop_reason);
   response->raw_stop_reason = NULL;

   if (strcmp(reason_tag, "judge") == 0 && judge_gaps[0])
      judge_note_store(id, judge_gaps);

   return 1;
}
