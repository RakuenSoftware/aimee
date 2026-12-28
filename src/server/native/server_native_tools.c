#include "../server_native_tools.h"
#include "aimee_sha256.h"
#include "server.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int estimate_tokens_bytes(size_t bytes)
{
   return (int)((bytes + 3u) / 4u);
}

char *server_native_tools_grammar_ebnf(const cJSON *commands)
{
   if (!cJSON_IsArray(commands) || cJSON_GetArraySize(commands) == 0)
      return NULL;

   size_t cap = 512;
   size_t len = 0;
   char *buf = malloc(cap);
   if (!buf)
      return NULL;

   const char *hdr = "root ::= aimee-cmd\naimee-cmd ::= ( ";
   size_t hlen = strlen(hdr);
   memcpy(buf, hdr, hlen);
   len = hlen;

   int emitted = 0;
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, commands)
   {
      const cJSON *g = cJSON_GetObjectItemCaseSensitive(item, "group");
      const cJSON *v = cJSON_GetObjectItemCaseSensitive(item, "verb");
      if (!cJSON_IsString(g) || !g->valuestring || !g->valuestring[0])
         continue;
      const char *verb = (cJSON_IsString(v) && v->valuestring) ? v->valuestring : "";

      char token[160];
      int tn = verb[0] ? snprintf(token, sizeof(token), "%s\"%s %s\"", emitted ? " | " : "",
                                  g->valuestring, verb)
                       : snprintf(token, sizeof(token), "%s\"%s\"", emitted ? " | " : "",
                                  g->valuestring);
      if (tn <= 0 || (size_t)tn >= sizeof(token))
      {
         free(buf);
         return NULL;
      }
      if (len + (size_t)tn + 128 > cap)
      {
         cap = (len + (size_t)tn + 256) * 2;
         char *next = realloc(buf, cap);
         if (!next)
         {
            free(buf);
            return NULL;
         }
         buf = next;
      }
      memcpy(buf + len, token, (size_t)tn);
      len += (size_t)tn;
      emitted++;
   }

   if (emitted == 0)
   {
      free(buf);
      return NULL;
   }

   const char *ftr = " ) ( \" \" args )?\nargs ::= [^\\n\\r<>]{1,512}\n";
   size_t flen = strlen(ftr);
   if (len + flen + 1 > cap)
   {
      char *next = realloc(buf, len + flen + 1);
      if (!next)
      {
         free(buf);
         return NULL;
      }
      buf = next;
   }
   memcpy(buf + len, ftr, flen + 1);
   return buf;
}

static cJSON *build_canonical_exemplars(int include_passthrough)
{
   cJSON *arr = cJSON_CreateArray();
   if (!arr)
      return NULL;

   cJSON *e1 = cJSON_CreateObject();
   cJSON *a1 = cJSON_CreateArray();
   cJSON_AddItemToArray(a1, cJSON_CreateString("auth token"));
   cJSON_AddStringToObject(e1, "intent", "find code then read bounded span");
   cJSON_AddStringToObject(e1, "cmd", "aimee index hybrid");
   cJSON_AddItemToObject(e1, "args", a1);
   cJSON_AddStringToObject(e1, "then", "aimee index span");
   cJSON_AddStringToObject(e1, "execution", "runtime_read");
   cJSON_AddItemToArray(arr, e1);

   cJSON *e2 = cJSON_CreateObject();
   cJSON *a2 = cJSON_CreateArray();
   cJSON_AddItemToArray(a2, cJSON_CreateString("deployment target"));
   cJSON_AddStringToObject(e2, "intent", "targeted memory lookup beyond Slot 2");
   cJSON_AddStringToObject(e2, "cmd", "aimee memory search");
   cJSON_AddItemToObject(e2, "args", a2);
   cJSON_AddStringToObject(e2, "execution", "runtime_read");
   cJSON_AddItemToArray(arr, e2);

   if (include_passthrough)
   {
      cJSON *e3 = cJSON_CreateObject();
      cJSON *a3 = cJSON_CreateArray();
      cJSON_AddItemToArray(a3, cJSON_CreateString("build_target_note"));
      cJSON_AddItemToArray(a3, cJSON_CreateString("Concise durable fact or decision"));
      cJSON_AddStringToObject(e3, "intent", "persist a durable project fact or decision");
      cJSON_AddStringToObject(e3, "cmd", "aimee memory store");
      cJSON_AddItemToObject(e3, "args", a3);
      cJSON_AddStringToObject(e3, "execution", "passthrough");
      cJSON_AddItemToArray(arr, e3);

      cJSON *e4 = cJSON_CreateObject();
      cJSON *a4 = cJSON_CreateArray();
      cJSON_AddItemToArray(a4, cJSON_CreateString("status"));
      cJSON_AddStringToObject(e4, "intent", "inspect or mutate repo via session git");
      cJSON_AddStringToObject(e4, "cmd", "aimee git");
      cJSON_AddItemToObject(e4, "args", a4);
      cJSON_AddStringToObject(e4, "execution", "passthrough");
      cJSON_AddItemToArray(arr, e4);
   }
   return arr;
}

static cJSON *build_loop_policy(int native_budget_tokens)
{
   cJSON *p = cJSON_CreateObject();
   if (!p)
      return NULL;
   /* Combined aimee-native bank budget (default 16,384, configurable),
    * separate from the LLM's own live conversation context window. */
   cJSON_AddNumberToObject(p, "native_bank_budget_tokens", native_budget_tokens);
   cJSON_AddNumberToObject(p, "max_hops", 3);
   cJSON_AddNumberToObject(p, "max_result_tokens", 1024);
   cJSON_AddBoolToObject(p, "dedup_identical_calls", 1);
   cJSON_AddBoolToObject(p, "prune_completed_think", 1);
   cJSON *stops = cJSON_AddObjectToObject(p, "stop_tokens");
   if (stops)
   {
      cJSON_AddStringToObject(stops, "qwen4", "</tool_call>");
      cJSON_AddStringToObject(stops, "qwen3_8", "</tool_call>");
      cJSON_AddStringToObject(stops, "gemma4", "<tool_call|>");
      cJSON_AddStringToObject(stops, "muse_glimmer", "</atem:function_calls>");
      cJSON_AddStringToObject(stops, "nemochonk", "</s>");
      cJSON_AddStringToObject(stops, "inkling2_mini", "<|end_message|>");
      cJSON_AddStringToObject(stops, "deepseek", "</｜DSML｜function_calls>");
      cJSON_AddStringToObject(stops, "deepseek_v3", "</｜DSML｜function_calls>");
      cJSON_AddStringToObject(stops, "deepseek_v3_2", "</｜DSML｜function_calls>");
      cJSON_AddStringToObject(stops, "deepseek_v4", "</｜DSML｜function_calls>");
      cJSON_AddStringToObject(stops, "minimax", "]<]minimax[>[</tool_call>");
      cJSON_AddStringToObject(stops, "minimax_m3_1", "]<]minimax[>[</tool_call>");
      cJSON_AddStringToObject(stops, "minimax_m4", "]<]minimax[>[</tool_call>");
      cJSON_AddStringToObject(stops, "glm5", "</tool_call>");
      cJSON_AddStringToObject(stops, "glm5_3", "</tool_call>");
      cJSON_AddStringToObject(stops, "glm5_4", "</tool_call>");
   }
   return p;
}

static int is_explicit_read_method(const char *method)
{
   if (!method || !method[0])
      return 0;
   return strcmp(method, "server.health") == 0 || strcmp(method, "server.info") == 0 ||
          strcmp(method, "help.get") == 0;
}

const char *server_native_tools_classify_execution(const char *method, const char *server_method,
                                                   server_native_tools_cap_fn cap_fn)
{
   if (!method || !method[0])
      return "passthrough";
   if (strcmp(method, "git.cli") == 0 || strncmp(method, "git.", 4) == 0)
      return "passthrough";
   if (server_method && server_method[0])
   {
      if (strcmp(server_method, "mcp.call") == 0 || strcmp(server_method, "tool.execute") == 0 ||
          strcmp(server_method, "tool.call") == 0)
         return "passthrough";
   }
   if (is_explicit_read_method(method))
      return "runtime_read";
   if (!cap_fn)
      return "passthrough";

   const char *effective = (server_method && server_method[0]) ? server_method : method;
   uint32_t caps = cap_fn(effective);
   if (caps != 0 && (caps & ~CAPS_READ_ONLY) == 0)
      return "runtime_read";
   return "passthrough";
}

/* Curated 5-family / 14-verb condensed agent CLI floor. Every verb earns its
 * Slot 1 tokens with zero overlap against Slot 0 (rules/skills/persona) or
 * Slot 2 (native memory recall). `git` stays a single passthrough entry
 * preserving Aimee's exact existing session-worktree git behavior. */
typedef struct
{
   const char *group;
   const char *verb;
   const char *method;
   const char *usage;
   const char *summary;
   int force_passthrough;
} agent_cli_entry_t;

static const agent_cli_entry_t g_agent_floor[] = {
    /* 1. Code navigation & bounded reading (all runtime_read) */
    {"index", "find", "index.find", "<symbol>", "Find symbol definition", 0},
    {"index", "hybrid", "index.hybrid", "\"<phrase>\"", "Search code by phrase", 0},
    {"index", "callers", "index.find_callers", "<symbol>", "Find symbol callers", 0},
    {"index", "structure", "index.structure", "<file>", "Show file outline", 0},
    {"index", "span", "index.span", "<file> [start] [end]", "Read line range", 0},
    {"index", "blast-radius", "index.blast_radius", "<file>", "Files affected by edit", 0},
    /* 2. Active memory beyond Slot 2 automatic recall */
    {"memory", "search", "memory.search", "<query>", "Search stored memory", 0},
    {"memory", "get", "memory.get", "<id>", "Read memory by id", 0},
    {"memory", "store", "memory.store", "<key> <value>", "Store a memory", 1},
    {"memory", "supersede", "memory.supersede", "<id>", "Supersede a memory", 1},
    /* 3. Unchanged Aimee server-side git surface (always passthrough) */
    {"git", "", "git.cli",
     "<status|diff|log|add|commit|push|sync|branch|switch|merge|rebase|pr|verify> [args]",
     "Git and GitHub ops on session worktree", 1},
    /* 4. Sub-agent delegation */
    {"delegate", "", "delegate.run", "<role> \"<prompt>\"", "Run specialist sub-agent", 1},
    {"delegate", "status", "delegate.status", "<job_id>", "Check delegate job status", 0},
    /* 5. On-demand discovery escape hatch for non-floor groups */
    {"help", "", "help.get", "<group>", "Inspect any non-floor CLI group", 0},
};

static const cJSON *find_command_meta(const cJSON *cli_commands, const char *group)
{
   if (!cJSON_IsArray(cli_commands) || !group || !group[0])
      return NULL;
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, cli_commands)
   {
      const cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
      if (cJSON_IsString(name) && name->valuestring && strcmp(name->valuestring, group) == 0)
         return item;
   }
   return NULL;
}

/* Extract both the compact usage signature (e.g. "<file> [start] [end]") and
 * one-line description for `verb` from a command group's `subcommands` block. */
static void extract_usage_and_summary(const cJSON *meta, const char *verb, char *usage_out,
                                      size_t usage_cap, char *sum_out, size_t sum_cap)
{
   if (usage_out && usage_cap > 0)
      usage_out[0] = '\0';
   if (sum_out && sum_cap > 0)
      sum_out[0] = '\0';
   if (!meta)
      return;

   if (verb && verb[0])
   {
      const cJSON *subs = cJSON_GetObjectItemCaseSensitive(meta, "subcommands");
      if (cJSON_IsString(subs) && subs->valuestring)
      {
         size_t vlen = strlen(verb);
         const char *p = subs->valuestring;
         while (*p)
         {
            const char *eol = strchr(p, '\n');
            size_t line_len = eol ? (size_t)(eol - p) : strlen(p);
            const char *s = p;
            while (s < p + line_len && (*s == ' ' || *s == '\t'))
               s++;
            if ((size_t)(p + line_len - s) >= vlen && strncmp(s, verb, vlen) == 0 &&
                (s + vlen == p + line_len || s[vlen] == ' ' || s[vlen] == '\t'))
            {
               const char *after = s + vlen;
               const char *sep = strstr(after, "  ");
               if (sep && sep < p + line_len)
               {
                  /* Text between verb and double-space (if any) is the usage hint. */
                  const char *u = after;
                  while (u < sep && (*u == ' ' || *u == '\t'))
                     u++;
                  const char *ue = sep;
                  while (ue > u && (ue[-1] == ' ' || ue[-1] == '\t'))
                     ue--;
                  if (usage_out && usage_cap > 0 && ue > u)
                  {
                     size_t ulen = (size_t)(ue - u);
                     if (ulen >= usage_cap)
                        ulen = usage_cap - 1;
                     memcpy(usage_out, u, ulen);
                     usage_out[ulen] = '\0';
                  }
                  const char *d = sep;
                  while (d < p + line_len && (*d == ' ' || *d == '\t'))
                     d++;
                  size_t dlen = (size_t)(p + line_len - d);
                  while (dlen > 0 &&
                         (d[dlen - 1] == ' ' || d[dlen - 1] == '\t' || d[dlen - 1] == '\r'))
                     dlen--;
                  if (sum_out && sum_cap > 0 && dlen > 0)
                  {
                     if (dlen >= sum_cap)
                        dlen = sum_cap - 1;
                     memcpy(sum_out, d, dlen);
                     sum_out[dlen] = '\0';
                     return;
                  }
               }
            }
            if (!eol)
               break;
            p = eol + 1;
         }
      }
   }

   const cJSON *summary = cJSON_GetObjectItemCaseSensitive(meta, "summary");
   if (sum_out && sum_cap > 0 && cJSON_IsString(summary) && summary->valuestring)
      snprintf(sum_out, sum_cap, "%s", summary->valuestring);
}

static int group_allowed(const cJSON *groups_filter, const char *group)
{
   if (!groups_filter)
      return 1;
   const cJSON *g = NULL;
   cJSON_ArrayForEach(g, groups_filter)
   {
      if (cJSON_IsString(g) && g->valuestring && strcmp(g->valuestring, group) == 0)
         return 1;
   }
   return 0;
}

static int tier_allowed(const char *entry_tier, int include_all)
{
   if (!entry_tier || !entry_tier[0])
      return 1;
   if (strcmp(entry_tier, "admin") == 0)
      return 0;
   if (strcmp(entry_tier, "core") == 0)
      return 1;
   if (include_all && strcmp(entry_tier, "advanced") == 0)
      return 1;
   return 0;
}

/* Append a candidate command entry into `all_entries`, deduplicating exact
 * matches on (group, verb) and returning -1 on conflicting method/execution. */
static int append_checked_entry(cJSON *all_entries, const char *group, const char *verb,
                                const char *method, const char *usage, const char *summary,
                                const char *tier, const char *execution)
{
   if (!group || !group[0] || !method || !method[0] || !execution || !execution[0])
      return -1;
   const char *v = verb ? verb : "";

   const cJSON *existing = NULL;
   cJSON_ArrayForEach(existing, all_entries)
   {
      const cJSON *eg = cJSON_GetObjectItemCaseSensitive(existing, "group");
      const cJSON *ev = cJSON_GetObjectItemCaseSensitive(existing, "verb");
      if (cJSON_IsString(eg) && cJSON_IsString(ev) && strcmp(eg->valuestring, group) == 0 &&
          strcmp(ev->valuestring, v) == 0)
      {
         const cJSON *em = cJSON_GetObjectItemCaseSensitive(existing, "method");
         const cJSON *ee = cJSON_GetObjectItemCaseSensitive(existing, "execution");
         int conflict = !cJSON_IsString(em) || strcmp(em->valuestring, method) != 0 ||
                        !cJSON_IsString(ee) || strcmp(ee->valuestring, execution) != 0;
         return conflict ? -1 : 0;
      }
   }

   char cmd[256];
   int n = v[0] ? snprintf(cmd, sizeof(cmd), "aimee %s %s", group, v)
                : snprintf(cmd, sizeof(cmd), "aimee %s", group);
   if (n <= 0 || (size_t)n >= sizeof(cmd))
      return -1;

   cJSON *row = cJSON_CreateObject();
   if (!row)
      return -1;
   if (!cJSON_AddStringToObject(row, "cmd", cmd) || !cJSON_AddStringToObject(row, "group", group) ||
       !cJSON_AddStringToObject(row, "verb", v) ||
       !cJSON_AddStringToObject(row, "method", method) ||
       (usage && usage[0] && !cJSON_AddStringToObject(row, "usage", usage)) ||
       !cJSON_AddStringToObject(row, "summary", summary ? summary : "") ||
       !cJSON_AddStringToObject(row, "tier", (tier && tier[0]) ? tier : "core") ||
       !cJSON_AddStringToObject(row, "execution", execution) ||
       !cJSON_AddItemToArray(all_entries, row))
   {
      cJSON_Delete(row);
      return -1;
   }
   return 0;
}

static int validate_dispatch_conflicts(const cJSON *cli_dispatch, server_native_tools_cap_fn cap_fn)
{
   cJSON *seen = cJSON_CreateArray();
   if (!seen)
      return -1;
   const cJSON *d = NULL;
   cJSON_ArrayForEach(d, cli_dispatch)
   {
      if (!cJSON_IsObject(d))
      {
         cJSON_Delete(seen);
         return -1;
      }
      const cJSON *jcmd = cJSON_GetObjectItemCaseSensitive(d, "cmd");
      const cJSON *jsub = cJSON_GetObjectItemCaseSensitive(d, "sub");
      const cJSON *jmethod = cJSON_GetObjectItemCaseSensitive(d, "method");
      const cJSON *jsmethod = cJSON_GetObjectItemCaseSensitive(d, "server_method");
      if (!cJSON_IsString(jcmd) || !jcmd->valuestring || !jcmd->valuestring[0] ||
          !cJSON_IsString(jmethod) || !jmethod->valuestring || !jmethod->valuestring[0])
      {
         cJSON_Delete(seen);
         return -1;
      }
      const char *verb = (cJSON_IsString(jsub) && jsub->valuestring) ? jsub->valuestring : "*";
      const char *smethod =
          (cJSON_IsString(jsmethod) && jsmethod->valuestring) ? jsmethod->valuestring : NULL;
      const char *exec_mode =
          server_native_tools_classify_execution(jmethod->valuestring, smethod, cap_fn);
      if (append_checked_entry(seen, jcmd->valuestring, verb, jmethod->valuestring, NULL, "",
                               "core", exec_mode) != 0)
      {
         cJSON_Delete(seen);
         return -1;
      }
   }
   cJSON_Delete(seen);
   return 0;
}

cJSON *server_native_tools_project(const cJSON *cli_commands, const cJSON *cli_dispatch,
                                   const cJSON *registry_commands, const cJSON *req,
                                   unsigned long generation, server_native_tools_cap_fn cap_fn,
                                   int *http_status_out)
{
   if (http_status_out)
      *http_status_out = 502;

   if (!cJSON_IsObject(req))
   {
      if (http_status_out)
         *http_status_out = 400;
      return NULL;
   }

   const cJSON *jprofile = cJSON_GetObjectItemCaseSensitive(req, "profile");
   const cJSON *jtier = cJSON_GetObjectItemCaseSensitive(req, "tier");
   const cJSON *jgroups = cJSON_GetObjectItemCaseSensitive(req, "groups");

   int profile_mode = 0; /* 0 = agent (condensed 5-family), 1 = core, 2 = all */
   if (jprofile)
   {
      if (!cJSON_IsString(jprofile) || !jprofile->valuestring)
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      if (strcmp(jprofile->valuestring, "agent") == 0)
         profile_mode = 0;
      else if (strcmp(jprofile->valuestring, "core") == 0)
         profile_mode = 1;
      else if (strcmp(jprofile->valuestring, "all") == 0)
         profile_mode = 2;
      else
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
   }
   else if (jtier)
   {
      if (!cJSON_IsString(jtier) || !jtier->valuestring)
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      if (strcmp(jtier->valuestring, "core") == 0)
         profile_mode = 1;
      else if (strcmp(jtier->valuestring, "all") == 0)
         profile_mode = 2;
      else
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
   }
   else if (jgroups)
   {
      /* Explicit groups without profile="agent" scans the full CLI dispatch table. */
      profile_mode = 1;
   }

   if (jtier && jprofile)
   {
      if (!cJSON_IsString(jtier) || !jtier->valuestring ||
          (strcmp(jtier->valuestring, "core") != 0 && strcmp(jtier->valuestring, "all") != 0))
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
   }

   if (jgroups)
   {
      if (!cJSON_IsArray(jgroups))
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      const cJSON *g = NULL;
      cJSON_ArrayForEach(g, jgroups)
      {
         if (!cJSON_IsString(g) || !g->valuestring || !g->valuestring[0])
         {
            if (http_status_out)
               *http_status_out = 400;
            return NULL;
         }
      }
   }

   int limit_tokens = (profile_mode == 0) ? AIMEE_NATIVE_TOOLS_AGENT_DEFAULT_TOKENS
                                          : AIMEE_NATIVE_TOOLS_DEFAULT_TOKENS;
   const cJSON *jlimit = cJSON_GetObjectItemCaseSensitive(req, "limit_tokens");
   if (jlimit)
   {
      if (!cJSON_IsNumber(jlimit) || jlimit->valuedouble < 1.0 ||
          jlimit->valuedouble > (double)AIMEE_NATIVE_TOOLS_MAX_TOKENS)
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      limit_tokens = (int)jlimit->valuedouble;
   }

   int include_passthrough = 1;
   const cJSON *jpt = cJSON_GetObjectItemCaseSensitive(req, "include_passthrough");
   if (jpt)
   {
      if (!cJSON_IsBool(jpt))
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      include_passthrough = cJSON_IsTrue(jpt) ? 1 : 0;
   }

   int native_budget_tokens = 16384;
   const cJSON *jnbud = cJSON_GetObjectItemCaseSensitive(req, "native_budget_tokens");
   if (jnbud)
   {
      if (!cJSON_IsNumber(jnbud) || jnbud->valuedouble < 512.0 || jnbud->valuedouble > 262144.0)
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      native_budget_tokens = (int)jnbud->valuedouble;
   }

   int include_grammar = (profile_mode == 0) ? 1 : 0;
   const cJSON *jgram = cJSON_GetObjectItemCaseSensitive(req, "include_grammar");
   if (jgram)
   {
      if (!cJSON_IsBool(jgram))
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      include_grammar = cJSON_IsTrue(jgram) ? 1 : 0;
   }

   int include_exemplars = (profile_mode == 0) ? 1 : 0;
   const cJSON *jex = cJSON_GetObjectItemCaseSensitive(req, "include_exemplars");
   if (jex)
   {
      if (!cJSON_IsBool(jex))
      {
         if (http_status_out)
            *http_status_out = 400;
         return NULL;
      }
      include_exemplars = cJSON_IsTrue(jex) ? 1 : 0;
   }

   if (!cJSON_IsArray(cli_dispatch))
   {
      if (http_status_out)
         *http_status_out = 502;
      return NULL;
   }

   /* Always validate the underlying dispatch table for conflicts before
    * projecting any profile so a corrupted catalog fails closed. */
   if (validate_dispatch_conflicts(cli_dispatch, cap_fn) != 0)
   {
      if (http_status_out)
         *http_status_out = 502;
      return NULL;
   }

   cJSON *all_entries = cJSON_CreateArray();
   if (!all_entries)
      return NULL;

   if (profile_mode == 0)
   {
      /* Condensed 5-family / 14-verb agent floor. */
      for (size_t i = 0; i < sizeof(g_agent_floor) / sizeof(g_agent_floor[0]); i++)
      {
         const agent_cli_entry_t *e = &g_agent_floor[i];
         if (!group_allowed(jgroups, e->group))
            continue;
         const char *exec_mode =
             e->force_passthrough ? "passthrough"
                                  : server_native_tools_classify_execution(e->method, NULL, cap_fn);
         if (!include_passthrough && strcmp(exec_mode, "passthrough") == 0)
            continue;
         if (append_checked_entry(all_entries, e->group, e->verb, e->method, e->usage, e->summary,
                                  "agent", exec_mode) != 0)
            goto fail_source;
      }
   }
   else
   {
      int include_all = (profile_mode == 2);
      const cJSON *d = NULL;
      cJSON_ArrayForEach(d, cli_dispatch)
      {
         const cJSON *jcmd = cJSON_GetObjectItemCaseSensitive(d, "cmd");
         const cJSON *jsub = cJSON_GetObjectItemCaseSensitive(d, "sub");
         const cJSON *jmethod = cJSON_GetObjectItemCaseSensitive(d, "method");
         const cJSON *jsmethod = cJSON_GetObjectItemCaseSensitive(d, "server_method");

         const char *group = jcmd->valuestring;
         const char *verb = (cJSON_IsString(jsub) && jsub->valuestring) ? jsub->valuestring : "";
         const char *method = jmethod->valuestring;
         const char *smethod =
             (cJSON_IsString(jsmethod) && jsmethod->valuestring) ? jsmethod->valuestring : NULL;

         if (!group_allowed(jgroups, group))
            continue;

         const cJSON *meta = find_command_meta(cli_commands, group);
         const char *tier = "core";
         int hidden = 0;
         if (meta)
         {
            const cJSON *mt = cJSON_GetObjectItemCaseSensitive(meta, "tier");
            if (cJSON_IsString(mt) && mt->valuestring)
               tier = mt->valuestring;
            hidden = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(meta, "hidden_default")) ? 1 : 0;
         }
         if (hidden && !include_all && !jgroups)
            continue;
         if (!tier_allowed(tier, include_all))
            continue;

         const char *exec_mode = server_native_tools_classify_execution(method, smethod, cap_fn);
         if (!include_passthrough && strcmp(exec_mode, "passthrough") == 0)
            continue;

         char usage[96];
         char summary[160];
         extract_usage_and_summary(meta, verb, usage, sizeof(usage), summary, sizeof(summary));

         if (append_checked_entry(all_entries, group, verb, method, usage, summary, tier,
                                  exec_mode) != 0)
            goto fail_source;
      }
   }

   /* Merge optional dynamic CLI commands from command_registry.h. */
   if (registry_commands)
   {
      if (!cJSON_IsArray(registry_commands))
         goto fail_source;
      const cJSON *r = NULL;
      cJSON_ArrayForEach(r, registry_commands)
      {
         if (!cJSON_IsObject(r))
            goto fail_source;
         const cJSON *jg = cJSON_GetObjectItemCaseSensitive(r, "group");
         const cJSON *jv = cJSON_GetObjectItemCaseSensitive(r, "verb");
         const cJSON *js = cJSON_GetObjectItemCaseSensitive(r, "summary");
         if (!cJSON_IsString(jg) || !jg->valuestring || !jg->valuestring[0] ||
             !cJSON_IsString(jv) || !jv->valuestring)
            goto fail_source;
         if (!group_allowed(jgroups, jg->valuestring))
            continue;

         char method[192];
         int mn = jv->valuestring[0]
                      ? snprintf(method, sizeof(method), "%s.%s", jg->valuestring, jv->valuestring)
                      : snprintf(method, sizeof(method), "%s", jg->valuestring);
         if (mn <= 0 || (size_t)mn >= sizeof(method))
            goto fail_source;

         const char *exec_mode = server_native_tools_classify_execution(method, NULL, cap_fn);
         if (!include_passthrough && strcmp(exec_mode, "passthrough") == 0)
            continue;
         const char *summary = (cJSON_IsString(js) && js->valuestring) ? js->valuestring : "";
         if (append_checked_entry(all_entries, jg->valuestring, jv->valuestring, method, NULL,
                                  summary, "core", exec_mode) != 0)
            goto fail_source;
      }
   }

   /* Enforce the hard token budget strictly after full conflict validation. */
   cJSON *bounded = cJSON_CreateArray();
   if (!bounded)
      goto fail_source;

   size_t used_bytes = 2; /* "[]" */
   int truncated = 0;
   const cJSON *entry = NULL;
   cJSON_ArrayForEach(entry, all_entries)
   {
      char *rendered = cJSON_PrintUnformatted(entry);
      if (!rendered)
      {
         cJSON_Delete(bounded);
         goto fail_source;
      }
      size_t rlen = strlen(rendered);
      free(rendered);

      size_t extra = (cJSON_GetArraySize(bounded) > 0 ? 1u : 0u) + rlen;
      if (estimate_tokens_bytes(used_bytes + extra) > limit_tokens)
      {
         truncated = 1;
         break;
      }
      cJSON *copy = cJSON_Duplicate(entry, 1);
      if (!copy || !cJSON_AddItemToArray(bounded, copy))
      {
         cJSON_Delete(copy);
         cJSON_Delete(bounded);
         goto fail_source;
      }
      used_bytes += extra;
   }
   cJSON_Delete(all_entries);
   all_entries = NULL;

   const char *profile_name = (profile_mode == 0) ? "agent" : (profile_mode == 1 ? "core" : "all");

   /* Deterministic SHA-256 digest over (profile + generation + canonical commands JSON). */
   char *cmds_wire = cJSON_PrintUnformatted(bounded);
   if (!cmds_wire)
   {
      cJSON_Delete(bounded);
      return NULL;
   }
   size_t cmds_len = strlen(cmds_wire);
   size_t dig_cap = cmds_len + 80;
   char *dig_input = malloc(dig_cap);
   if (!dig_input)
   {
      free(cmds_wire);
      cJSON_Delete(bounded);
      return NULL;
   }
   int dig_n =
       snprintf(dig_input, dig_cap, "v1:cli:%s:%lu:%s", profile_name, generation, cmds_wire);
   free(cmds_wire);
   if (dig_n <= 0 || (size_t)dig_n >= dig_cap)
   {
      free(dig_input);
      cJSON_Delete(bounded);
      return NULL;
   }

   char hex[65];
   int sha_ok = aimee_sha256_hex(dig_input, (size_t)dig_n, hex) == 0;
   free(dig_input);
   if (!sha_ok)
   {
      cJSON_Delete(bounded);
      return NULL;
   }

   char digest[80];
   snprintf(digest, sizeof(digest), "sha256:%s", hex);

   cJSON *out = cJSON_CreateObject();
   if (!out)
   {
      cJSON_Delete(bounded);
      return NULL;
   }
   if (!cJSON_AddNumberToObject(out, "schema", 1) ||
       !cJSON_AddStringToObject(out, "surface", "cli") ||
       !cJSON_AddStringToObject(out, "profile", profile_name) ||
       !cJSON_AddNumberToObject(out, "generation", (double)generation) ||
       !cJSON_AddStringToObject(out, "digest", digest) ||
       !cJSON_AddNumberToObject(out, "budget_tokens", limit_tokens) ||
       !cJSON_AddNumberToObject(out, "token_estimate", estimate_tokens_bytes(used_bytes)) ||
       !cJSON_AddBoolToObject(out, "truncated", truncated) ||
       !cJSON_AddItemToObject(out, "commands", bounded))
   {
      cJSON_Delete(out);
      return NULL;
   }

   cJSON *policy = build_loop_policy(native_budget_tokens);
   if (policy)
      cJSON_AddItemToObject(out, "loop_policy", policy);

   if (include_exemplars)
   {
      cJSON *ex = build_canonical_exemplars(include_passthrough);
      if (ex)
         cJSON_AddItemToObject(out, "exemplars", ex);
   }

   if (include_grammar)
   {
      const cJSON *out_cmds = cJSON_GetObjectItemCaseSensitive(out, "commands");
      char *ebnf = server_native_tools_grammar_ebnf(out_cmds);
      if (ebnf)
      {
         cJSON_AddStringToObject(out, "grammar_ebnf", ebnf);
         free(ebnf);
      }
   }

   if (http_status_out)
      *http_status_out = 200;
   return out;

fail_source:
   cJSON_Delete(all_entries);
   if (http_status_out)
      *http_status_out = 502;
   return NULL;
}
