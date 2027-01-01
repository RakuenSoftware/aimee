/* gw_stage_completion.c -- thin C adapter for the universal completion gate.
 *
 * Transcript analysis, completion-failure heuristics (deferred sibling defects,
 * open todo items, failing verification commands, failed cheap-delegate or
 * blocking review results, leftover TODO/placeholder stubs, unverified edits,
 * premature punts), and follow-up policy construction live in the required Go
 * response-composition module (`server-go/modules/response-composition/completion.go`,
 * stage 2 / event 7938). This file keeps only the canonical IR framing, caller
 * shell-tool discovery, tool-policy header, optional server judge bridge, and
 * fail-open module invocation adapter. */
#include "gw_stage_completion.h"

#include "cJSON.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GW_COMPLETION_DEFAULT_MAX 5
#define GW_COMPLETION_HARD_MAX    8
#define GW_JUDGE_RING_SIZE        32
#define GW_JUDGE_GAPS_LEN         1024
#define GW_TOOL_RESULT_STR_MAX    16384

static atomic_ulong g_completion_call_seq = 1;

static atomic_flag g_state_lock = ATOMIC_FLAG_INIT;
static gw_completion_evaluator_fn g_evaluator_fn = NULL;
static gw_completion_judge_fn g_judge_fn = NULL;
static void *g_judge_ud = NULL;

typedef struct
{
   char call_id[80];
   char gaps[GW_JUDGE_GAPS_LEN];
} gw_judge_note_t;

static gw_judge_note_t g_judge_ring[GW_JUDGE_RING_SIZE];
static size_t g_judge_ring_next = 0;

static void state_lock(void)
{
   while (atomic_flag_test_and_set_explicit(&g_state_lock, memory_order_acquire))
   {
   }
}

static void state_unlock(void)
{
   atomic_flag_clear_explicit(&g_state_lock, memory_order_release);
}

void gw_completion_register_evaluator(gw_completion_evaluator_fn fn)
{
   state_lock();
   g_evaluator_fn = fn;
   state_unlock();
}

void gw_completion_set_judge(gw_completion_judge_fn fn, void *ud)
{
   state_lock();
   g_judge_fn = fn;
   g_judge_ud = ud;
   state_unlock();
}

static void judge_note_store(const char *call_id, const char *gaps)
{
   if (!call_id || !call_id[0] || !gaps || !gaps[0])
      return;
   state_lock();
   gw_judge_note_t *slot = &g_judge_ring[g_judge_ring_next % GW_JUDGE_RING_SIZE];
   g_judge_ring_next++;
   snprintf(slot->call_id, sizeof slot->call_id, "%s", call_id);
   snprintf(slot->gaps, sizeof slot->gaps, "%s", gaps);
   state_unlock();
}

static int judge_note_lookup(const char *call_id, char *out, size_t out_sz)
{
   if (!call_id || !call_id[0] || !out || out_sz == 0)
      return 0;
   out[0] = '\0';
   int found = 0;
   state_lock();
   for (size_t i = 0; i < GW_JUDGE_RING_SIZE; i++)
   {
      if (strcmp(g_judge_ring[i].call_id, call_id) == 0 && g_judge_ring[i].gaps[0])
      {
         snprintf(out, out_sz, "%s", g_judge_ring[i].gaps);
         found = 1;
         break;
      }
   }
   state_unlock();
   return found;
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

static int env_flag_value_enabled(const char *v)
{
   if (!v || !v[0])
      return 1;
   return !(strcmp(v, "0") == 0 || text_eq_ci(v, "false") || text_eq_ci(v, "off"));
}

static int completion_max_continuations(void)
{
   if (!env_flag_value_enabled(getenv("AIMEE_COMPLETION_GATE")))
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
         if (!tool->name || strcmp(tool->name, preferred[p]) != 0)
            continue;
         const cJSON *properties = cJSON_GetObjectItemCaseSensitive(tool->schema, "properties");
         *name = tool->name;
         *key = cJSON_GetObjectItemCaseSensitive(properties, "cmd") ? "cmd" : "command";
         return 1;
      }
   return 0;
}

static const char *request_last_completion_id(const aimee_request_t *request)
{
   if (!request)
      return NULL;
   const char *last = NULL;
   size_t prefix_len = strlen(AIMEE_COMPLETION_CALL_PREFIX);
   for (int i = 0; i < request->n_messages; i++)
   {
      const aimee_message_t *m = &request->messages[i];
      if (!m->role || strcmp(m->role, "assistant") != 0)
         continue;
      for (int j = 0; j < m->n_blocks; j++)
      {
         const aimee_block_t *b = &m->blocks[j];
         if (b->type == AIMEE_BLK_TOOL_USE && b->tool_id &&
             strncmp(b->tool_id, AIMEE_COMPLETION_CALL_PREFIX, prefix_len) == 0)
            last = b->tool_id;
      }
   }
   return last;
}

static cJSON *call_completion_evaluator(const char *op, int max_cont, const char *judge_gaps,
                                        const char *response_text, const aimee_request_t *request)
{
   state_lock();
   gw_completion_evaluator_fn eval_fn = g_evaluator_fn;
   state_unlock();
   if (!eval_fn || !request)
      return NULL;

   cJSON *payload = cJSON_CreateObject();
   if (!payload)
      return NULL;
   cJSON_AddNumberToObject(payload, "version", 1);
   cJSON_AddStringToObject(payload, "op", op);
   cJSON_AddNumberToObject(payload, "max_continuations", max_cont);
   if (judge_gaps && judge_gaps[0])
      cJSON_AddStringToObject(payload, "judge_gaps", judge_gaps);
   if (response_text && response_text[0])
      cJSON_AddStringToObject(payload, "response_text", response_text);

   cJSON *msgs = cJSON_AddArrayToObject(payload, "messages");
   if (!msgs)
   {
      cJSON_Delete(payload);
      return NULL;
   }
   for (int i = 0; i < request->n_messages; i++)
   {
      const aimee_message_t *m = &request->messages[i];
      cJSON *jm = cJSON_CreateObject();
      if (!jm)
         continue;
      cJSON_AddStringToObject(jm, "role", m->role ? m->role : "");
      cJSON *jblocks = cJSON_AddArrayToObject(jm, "blocks");
      for (int j = 0; j < m->n_blocks; j++)
      {
         const aimee_block_t *b = &m->blocks[j];
         if (b->type == AIMEE_BLK_TEXT)
         {
            if (!b->text || !b->text[0])
               continue;
            cJSON *jb = cJSON_CreateObject();
            if (!jb)
               continue;
            cJSON_AddStringToObject(jb, "type", "text");
            cJSON_AddStringToObject(jb, "text", b->text);
            if (b->context.origin == AIMEE_CTX_ORIGIN_PLATFORM)
               cJSON_AddBoolToObject(jb, "platform", 1);
            cJSON_AddItemToArray(jblocks, jb);
         }
         else if (b->type == AIMEE_BLK_TOOL_USE)
         {
            cJSON *jb = cJSON_CreateObject();
            if (!jb)
               continue;
            cJSON_AddStringToObject(jb, "type", "tool_use");
            if (b->tool_id)
               cJSON_AddStringToObject(jb, "id", b->tool_id);
            if (b->tool_name)
               cJSON_AddStringToObject(jb, "name", b->tool_name);
            if (b->tool_input)
            {
               cJSON *dup = cJSON_Duplicate(b->tool_input, 1);
               if (dup)
                  cJSON_AddItemToObject(jb, "input", dup);
            }
            cJSON_AddItemToArray(jblocks, jb);
         }
         else if (b->type == AIMEE_BLK_TOOL_RESULT)
         {
            cJSON *jb = cJSON_CreateObject();
            if (!jb)
               continue;
            cJSON_AddStringToObject(jb, "type", "tool_result");
            if (b->tool_id)
               cJSON_AddStringToObject(jb, "id", b->tool_id);
            if (b->tool_is_error)
               cJSON_AddBoolToObject(jb, "is_error", 1);
            if (cJSON_IsString(b->tool_result) && b->tool_result->valuestring)
            {
               const char *s = b->tool_result->valuestring;
               size_t slen = strlen(s);
               if (slen <= GW_TOOL_RESULT_STR_MAX)
                  cJSON_AddStringToObject(jb, "text", s);
               else
               {
                  char *trunc = malloc(GW_TOOL_RESULT_STR_MAX + 1);
                  if (trunc)
                  {
                     memcpy(trunc, s, GW_TOOL_RESULT_STR_MAX);
                     trunc[GW_TOOL_RESULT_STR_MAX] = '\0';
                     cJSON_AddStringToObject(jb, "text", trunc);
                     free(trunc);
                  }
               }
            }
            else if (b->tool_result)
            {
               cJSON *dup = cJSON_Duplicate(b->tool_result, 1);
               if (dup)
                  cJSON_AddItemToObject(jb, "result", dup);
            }
            cJSON_AddItemToArray(jblocks, jb);
         }
      }
      cJSON_AddItemToArray(msgs, jm);
   }

   char *raw = cJSON_PrintUnformatted(payload);
   cJSON_Delete(payload);
   if (!raw)
      return NULL;

   char *reply_raw = eval_fn(raw, strlen(raw));
   free(raw);
   if (!reply_raw)
      return NULL;

   cJSON *reply = cJSON_Parse(reply_raw);
   free(reply_raw);
   return reply;
}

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
    "existing success-path contract; do not defer known matching defects as optional follow-up. "
    "For static binary, archive, ASAR, or ML model artifact inspection (when the optional "
    "reverse-engineering module is enabled), use `aimee re inspect` and the other read-only "
    "`aimee re <verb>` commands (or the `re` MCP tool when CLI is unavailable)."
    "</aimee-tool-policy>";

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

int gw_ir_response_completion_armed(const aimee_request_t *request)
{
   const char *name = NULL, *key = NULL;
   int max_cont = completion_max_continuations();
   if (max_cont <= 0 || !ir_shell_tool(request, &name, &key))
      return 0;

   cJSON *reply = call_completion_evaluator("armed", max_cont, NULL, NULL, request);
   if (!reply)
      return 0;
   int armed = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply, "armed"));
   cJSON_Delete(reply);
   return armed;
}

char *gw_ir_request_tool_system_prompt(const aimee_request_t *request, const char *base)
{
   const char *name = NULL, *key = NULL;
   return ir_shell_tool(request, &name, &key) ? append_policy(base, tool_policy) : NULL;
}

char *gw_ir_request_completion_system_prompt(const aimee_request_t *request, const char *base)
{
   const char *last_id = request_last_completion_id(request);
   if (!last_id)
      return NULL;

   char gaps[GW_JUDGE_GAPS_LEN] = "";
   (void)judge_note_lookup(last_id, gaps, sizeof gaps);

   cJSON *reply = call_completion_evaluator("policy", 0, gaps[0] ? gaps : NULL, NULL, request);
   if (!reply)
      return NULL;
   const char *policy = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "policy"));
   char *merged = (policy && policy[0]) ? append_policy(base, policy) : NULL;
   cJSON_Delete(reply);
   return merged;
}

int gw_ir_response_run_completion(aimee_response_t *response, const aimee_request_t *request)
{
   const char *name = NULL, *key = NULL;
   int max_cont = completion_max_continuations();
   if (!response || max_cont <= 0 || aimee_ir_response_complete_text_valid(response) ||
       response->n_content >= AIMEE_IR_MAX_BLOCKS || !ir_shell_tool(request, &name, &key))
      return 0;

   char *text = aimee_ir_response_text_alloc(response);
   if (!text)
      return -1;

   cJSON *reply = call_completion_evaluator("evaluate", max_cont, NULL, text, request);
   if (!reply)
   {
      free(text);
      return 0;
   }

   char reason_tag[32] = "";
   char judge_gaps[GW_JUDGE_GAPS_LEN] = "";
   const char *tag = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "reason_tag"));
   if (tag && tag[0])
      snprintf(reason_tag, sizeof reason_tag, "%s", tag);
   else if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(reply, "needs_judge")) &&
            env_flag_value_enabled(getenv("AIMEE_COMPLETION_JUDGE")))
   {
      state_lock();
      gw_completion_judge_fn fn = g_judge_fn;
      void *ud = g_judge_ud;
      state_unlock();
      if (fn)
      {
         const char *user_prompt =
             cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "user_prompt"));
         const char *summary =
             cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "transcript_summary"));
         if (fn(user_prompt ? user_prompt : "", summary ? summary : "", text, judge_gaps,
                sizeof judge_gaps, ud) == 1)
            snprintf(reason_tag, sizeof reason_tag, "%s", "judge");
      }
   }

   cJSON_Delete(reply);
   free(text);
   if (!reason_tag[0])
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
