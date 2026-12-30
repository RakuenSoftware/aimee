/* cmd_session_lifecycle.c: session-level CLI commands — session-start (with
 * its condensed-context and capabilities-reference builders), launch,
 * wrapup, and the stale-session pruner that session-start invokes.
 *
 * Extracted from cmd_hooks.c to keep file sizes tractable. Hooks-scope
 * helpers shared with cmd_hooks.c live in cmd_hooks_scope.c. */
#include "aimee.h"
#include "headers/owned_feature.h"
AIMEE_OWNED_GUARD_CONTRACT_V1(aimee_owned_context_legacy_guard_contract_v1);
#include "db1_client/db1.h"
#include "modules/kb/c/rules.h"
#include "kb_client.h"
#include "headers/cmd_hooks_scope.h"
#include "platform_process.h"
#include "agent_config.h"
#include "agent_coord.h"
#include "lifecycle.h"
#include "agent_eval.h"
#include "log.h"
#include "trace_analysis.h"
#include <aimee/workspace/workspace.h>
#include "commands.h"
#include "cmd_session_start_util.h"
#include "cmd_hooks_platform.h"
#include "platform_random.h"
#include "slop_detect.h"
#include "modules/git/git_verify.h"
#include "prompts.h"
#include "persona.h"
#include "session_briefing.h"
#include "cJSON.h"
#include "json_fluent.h"
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <stdarg.h>

/* Bounded formatted append into buf[cap] at *pos. Advances *pos only when the
 * whole formatted string fits; on truncation or a formatting error it restores
 * the prior NUL terminator and leaves *pos unchanged. A no-op once the buffer is
 * full. This keeps *pos <= cap for every caller, so a later append can never
 * compute an out-of-bounds `buf + *pos` or an underflowed `cap - *pos`. Returns
 * 1 if the whole string was written, 0 otherwise. */
static int ctx_appendf(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
{
   if (*pos >= cap)
      return 0;
   va_list ap;
   va_start(ap, fmt);
   int n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
   va_end(ap);
   if (n < 0 || (size_t)n >= cap - *pos)
   {
      buf[*pos] = '\0';
      return 0;
   }
   *pos += (size_t)n;
   return 1;
}

/* --- cmd_session_start --- */

static int read_indexed_main_head(const char *project, char *out, size_t out_len)
{
   if (!project || !project[0] || !out || out_len == 0)
      return -1;
   out[0] = '\0';
   char path[MAX_PATH_LEN];
   snprintf(path, sizeof(path), "%s/index-main-%s.head", config_output_dir(), project);
   FILE *f = fopen(path, "r");
   if (!f)
      return -1;
   if (!fgets(out, (int)out_len, f))
   {
      fclose(f);
      out[0] = '\0';
      return -1;
   }
   fclose(f);
   size_t len = strlen(out);
   while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r' || out[len - 1] == ' ' ||
                      out[len - 1] == '\t'))
      out[--len] = '\0';
   return out[0] ? 0 : -1;
}

static int queue_main_index_scan_if_needed(const char *project, const char *root, const char *head,
                                           char idx_projects[][128], char idx_roots[][MAX_PATH_LEN],
                                           char idx_heads[][64], int *idx_count)
{
   if (!project || !project[0] || !root || !root[0] || !head || !head[0] || !idx_count ||
       *idx_count >= MAX_WORKTREES)
      return 0;

   char indexed_head[64];
   if (read_indexed_main_head(project, indexed_head, sizeof(indexed_head)) == 0 &&
       strcmp(indexed_head, head) == 0)
      return 0;

   for (int i = 0; i < *idx_count; i++)
      if (strcmp(idx_projects[i], project) == 0)
         return 0;

   snprintf(idx_projects[*idx_count], sizeof(idx_projects[0]), "%s", project);
   snprintf(idx_roots[*idx_count], sizeof(idx_roots[0]), "%s", root);
   snprintf(idx_heads[*idx_count], sizeof(idx_heads[0]), "%s", head);
   (*idx_count)++;
   return 1;
}

/* Build condensed session context from rules, CLAUDE.md, key facts, and
 * delegation hints. Caller owns the returned string (may be empty). */
/* The session host supplies scope and remaining space; Go selects and renders. */
static size_t session_append_memory_section(char *buf, size_t pos, size_t cap, const char *section)
{
   if (pos >= cap || cap - pos <= 1)
      return pos;
   cJSON *request = cJSON_CreateObject();
   kb_client_memory_scope_context_apply(request);
   cJSON_AddStringToObject(request, "view", "session");
   cJSON_AddStringToObject(request, "section", section);
   cJSON_AddNumberToObject(request, "budget_bytes", (double)(cap - pos - 1));
   cJSON_AddNumberToObject(request, "max", !strcmp(section, "facts") ? 15 : 24);
   char *raw = kb_v1_action_request(
       !strcmp(section, "facts") ? "memory.top_l2_facts" : "memory.list_session_scope_priority",
       request);
   cJSON *reply = raw ? cJSON_ParseWithOpts(raw, NULL, 1) : NULL;
   free(raw);
   const cJSON *status = cJSON_GetObjectItemCaseSensitive(reply, "status");
   const cJSON *text = cJSON_GetObjectItemCaseSensitive(reply, "text");
   if (cJSON_IsString(status) && !strcmp(status->valuestring, "ok") && cJSON_IsString(text) &&
       strlen(text->valuestring) < cap - pos)
      ctx_appendf(buf, cap, &pos, "%s", text->valuestring);
   else
      ctx_appendf(buf, cap, &pos, "[Memory context unavailable]\n");
   cJSON_Delete(reply);
   return pos;
}

static void session_context_resolve_cwd(const char *client_cwd, char *out, size_t out_len)
{
   if (!out || out_len == 0)
      return;
   out[0] = '\0';
   if (client_cwd && client_cwd[0])
   {
      snprintf(out, out_len, "%s", client_cwd);
      return;
   }
   if (!getcwd(out, out_len))
      out[0] = '\0';
}

static int session_context_verbose_enabled(void)
{
   const char *v = getenv("AIMEE_SESSION_START_VERBOSE");
   return v && (strcmp(v, "1") == 0 || strcmp(v, "true") == 0 || strcmp(v, "yes") == 0);
}

static char *build_session_context(const char *client_cwd)
{
   size_t cap = 65536;
   char *buf = malloc(cap);
   size_t pos = 0;
   char scope_cwd[MAX_PATH_LEN];
   int verbose = session_context_verbose_enabled();
   aimee_mode_t mode = config_current_mode();
   char persona_name[PERSONA_NAME_MAX];
   config_current_persona(persona_name, sizeof(persona_name));
   /* When nothing more specific selected a persona — no AIMEE_MODE override and no
    * durable /novel-style mode file, so the resolver fell through to the built-in
    * `engineer` default — honor the operator-configured default persona so a fresh
    * primary session starts as it (config.default_persona itself defaults to
    * engineer, so this is a no-op until the operator changes it). */
   if (strcmp(persona_name, "engineer") == 0)
   {
      const char *configured = config_default_persona();
      if (configured[0] && strcmp(configured, "engineer") != 0)
      {
         snprintf(persona_name, sizeof(persona_name), "%s", configured);
         mode = aimee_mode_from_string(persona_name);
      }
   }
   persona_t persona;
   persona_load(NULL, persona_name, &persona);

   session_context_resolve_cwd(client_cwd, scope_cwd, sizeof(scope_cwd));

   /* Local SessionStart owns a concrete client cwd.  Carry its stable
    * repository identity through every ordered memory reader used below.  The
    * remote brief path passes NULL and establishes the same context at its
    * server request boundary instead. */
   int owns_memory_scope = 0;
   if (client_cwd && client_cwd[0])
   {
      char memory_workspace[MAX_PATH_LEN] = "";
      char memory_project[MAX_PATH_LEN] = "";
      /* Exported by cmd_hooks_scope.c and declared in cmd_hooks_scope.h; use
       * the same resolver as the existing hook/session paths below. */
      hook_scope_labels_for_cwd(client_cwd, memory_workspace, sizeof(memory_workspace),
                                memory_project, sizeof(memory_project));
      kb_client_memory_scope_context_set(memory_workspace, memory_project, 0);
      owns_memory_scope = 1;
   }

   /* Principles and Aimee lookup hints lead the session context for primacy
    * bias, driven by the active persona. */
   ctx_appendf(buf, cap, &pos, "%s",
               persona.principles_text ? persona.principles_text : prompt_principles_text(mode));

   /* Inject the active persona's own prose at the start of every primary session
    * — uniformly, for every persona. Engineer is not special here: it is simply
    * the default persona, and its prose carries the manager/work-queue framing
    * because it is the orchestrator persona. Whichever persona resolved above,
    * its "You are ..." identity and role lead the context so the session adopts
    * it. Delegates never receive this block — they compose their prompt via
    * persona_compose_delegate_prompt, which omits the engineer manager framing.
    * Bounded append: pos is advanced only if the block fully fits, so a
    * truncating render can never push pos past cap and corrupt later appends. */
   {
      char *identity = persona_identity_prose(&persona, scope_cwd);
      if (identity && identity[0])
         ctx_appendf(buf, cap, &pos, "\n# Persona\n%s\n", identity);
      free(identity);
   }

   if (persona.brief_text)
      ctx_appendf(buf, cap, &pos,
                  "# Aimee Context\n%s"
                  "- Use `aimee session brief` to inspect the full startup brief.\n\n",
                  persona.brief_text);
   else
      ctx_appendf(buf, cap, &pos,
                  "# Aimee Context\n"
                  "- Use `aimee index overview` or `aimee index find <symbol>` for indexed code "
                  "lookup when it helps.\n"
                  "- Use `aimee memory search <terms>` for prior project context before "
                  "rediscovery.\n"
                  "- Use `aimee delegate <role> \"prompt\"` for bounded delegated or parallel "
                  "work.\n"
                  "- Use `aimee session brief` to inspect the full startup brief.\n\n");

   /* Enforce aimee's memory system as the single memory of record: steer the
    * agent to aimee memory commands rather than a native store. `.md` memory is
    * retired — a write under the memory dir is intercepted into aimee and never
    * persisted as a file. */
   ctx_appendf(
       buf, cap, &pos,
       "# Memory (use aimee, not your own store)\n"
       "- aimee is the single memory of record. Store durable memory with "
       "`aimee memory store <key> <content>`; set who-you-are / preferences with "
       "`aimee memory identity <key> <value>` and `aimee memory prefer <key> <value>`.\n"
       "- Retrieve prior context with `aimee memory search <terms>` or `aimee memory recall`.\n"
       "- Memory `.md` files are RETIRED: a `.md` write UNDER YOUR MEMORY DIR is intercepted "
       "into aimee and not persisted as a file. Writing `.md` files elsewhere (docs, READMEs, "
       "notes) is unaffected — only the memory dir is intercepted.\n");
   ctx_appendf(buf, cap, &pos, "\n");

   {
      char cwd[MAX_PATH_LEN];
      char *skill_index = NULL;
      if (config_skills_dispatch_enabled())
      {
         snprintf(cwd, sizeof(cwd), "%s", scope_cwd);
         skill_index = session_briefing_render_skill_index(cwd, config_skills_dispatch_max_index());
      }
      if (skill_index && skill_index[0])
      {
         size_t n = strlen(skill_index);
         if (pos + n < cap)
         {
            memcpy(buf + pos, skill_index, n);
            pos += n;
         }
      }
      free(skill_index);
   }

   ctx_appendf(buf, cap, &pos, "# Rules\n\n");

   /* Aimee rules (from feedback/learning) */

   char *rules = kb_client_rules_generate();
   if (rules && rules[0] && strcmp(rules, "# Rules\n\n") != 0 &&
       strcmp(rules, "No rules configured.") != 0)
   {
      const char *body = rules;
      if (strncmp(body, "# Rules\n", 8) == 0)
         body += 8;
      while (*body == '\n')
         body++;
      if (*body)
         ctx_appendf(buf, cap, &pos, "%s\n", body);
   }
   free(rules);

   /* Learned per-user working profile (DB1-local): inject the interaction
    * preferences aimee has observed about this user (verbosity, communication
    * style, trust calibration) so the primary adapts to how they work. Personal
    * and local — sourced from DB1, never the shared KB. Renders nothing when the
    * switch is off or nothing has been learned yet. The observer that fills it is
    * memory_recall_handler (per user turn). */
   if (aimee_owned_feature_status("working_profile") == 0)
   {
      char *wp = prompt_apply_working_profile("");
      if (wp && wp[0])
         ctx_appendf(buf, cap, &pos, "%s", wp);
      free(wp);
   }

   /* Hierarchical local context: walk cwd up to project root and inject nearby
    * rule/convention files (.aimee-rules, AGENTS.md, CONTRIBUTING.md, ...). */
   {
      if (scope_cwd[0])
      {
         size_t used = pos;
         size_t budget = (used < cap) ? (cap - used) / 2 : 0;
         if (budget > CONTEXT_DISCOVER_BUDGET_DEFAULT)
            budget = CONTEXT_DISCOVER_BUDGET_DEFAULT;
         if (budget > 256)
         {
            context_discovery_t disc;
            if (context_discover(scope_cwd, budget, &disc) == 0 && disc.rendered)
            {
               if (pos + disc.bytes_used + 2 < cap)
               {
                  ctx_appendf(buf, cap, &pos, "%s\n", disc.rendered);
               }
            }
            context_discovery_free(&disc);
         }
      }
   }

   /* Key infrastructure facts (top 5 most-used) */
   if (verbose)
   {
      pos = session_append_memory_section(buf, pos, cap, "facts");
   }

   /* Open commitments + unresolved directives — phase-2-step-2 recall.
    * Empty outputs surface nothing; the sections only appear when
    * there's real state to show. */
   {
      char *commits = kb_client_session_briefing_commitments(0);
      if (commits && commits[0])
      {
         size_t n = strlen(commits);
         if (pos + n < cap)
         {
            memcpy(buf + pos, commits, n);
            pos += n;
         }
      }
      free(commits);

      char *qs = kb_client_session_briefing_directives(0);
      if (qs && qs[0])
      {
         size_t n = strlen(qs);
         if (pos + n < cap)
         {
            memcpy(buf + pos, qs, n);
            pos += n;
         }
      }
      free(qs);
   }

   /* Network summary */
   if (verbose)
   {
      agent_config_t net_cfg;
      if (agent_load_config(&net_cfg) == 0 && net_cfg.network.ssh_entry[0])
      {
         agent_network_t *nw = &net_cfg.network;
         ctx_appendf(buf, cap, &pos, "# Network\nEntry: %s\n", nw->ssh_entry);
         if (nw->host_count > 0)
         {
            ctx_appendf(buf, cap, &pos, "Hosts (%d): ", nw->host_count);
            int show = nw->host_count < 5 ? nw->host_count : 5;
            for (int i = 0; i < show && pos < cap - 128; i++)
               ctx_appendf(buf, cap, &pos, "%s%s (%s)", i > 0 ? ", " : "", nw->hosts[i].name,
                           nw->hosts[i].ip);
            if (nw->host_count > show)
               ctx_appendf(buf, cap, &pos, " +%d more", nw->host_count - show);
            ctx_appendf(buf, cap, &pos, "\n");
         }
         if (nw->network_count > 0)
         {
            for (int i = 0; i < nw->network_count && pos < cap - 128; i++)
               ctx_appendf(buf, cap, &pos, "- %s: %s (%s)\n", nw->networks[i].name,
                           nw->networks[i].cidr, nw->networks[i].desc);
         }
         ctx_appendf(buf, cap, &pos,
                     "Run `aimee agent network` or `aimee --json agent network` "
                     "for full host details.\n\n");
      }
   }

   /* Workspace-scoped project context */
   {
      if (scope_cwd[0])
      {
         char workspace_name[MAX_PATH_LEN];
         char project_name[MAX_PATH_LEN];
         hook_scope_labels_for_cwd(scope_cwd, workspace_name, sizeof(workspace_name), project_name,
                                   sizeof(project_name));

         if ((project_name[0] || workspace_name[0]) && pos < cap - 512)
         {
            int has_section = 0;

            size_t next = session_append_memory_section(buf, pos, cap, "project");
            has_section = next != pos;
            pos = next;

            /* Index stats for this project */
            int file_count = 0;
            int def_count = 0;
            if (project_name[0] &&
                kb_client_index_project_stats(project_name, &file_count, &def_count) == 0 &&
                (file_count > 0 || def_count > 0))
            {
               if (!has_section)
               {
                  ctx_appendf(buf, cap, &pos, "# Project Context (%s)\n", project_name);
                  has_section = 1;
               }
               ctx_appendf(buf, cap, &pos, "- %d files indexed, %d definitions\n", file_count,
                           def_count);
            }

            if (has_section)
               ctx_appendf(buf, cap, &pos, "\n");
         }
      }
   }

   /* Shared/global context resolved through canonical scope visibility. */
   if (verbose)
   {
      pos = session_append_memory_section(buf, pos, cap, "shared");
   }

   /* Sub-agent delegation (IMPORTANT) */
   {
      agent_config_t acfg;
      if (agent_load_config(&acfg) == 0 && acfg.agent_count > 0)
      {
         int has_tools = 0;
         for (int i = 0; i < acfg.agent_count; i++)
         {
            if (acfg.agents[i].tools_enabled)
            {
               has_tools = 1;
               break;
            }
         }
         /* Delegation guidance is driven by the persona's delegate policy
          * (full: must delegate; readonly: read-only delegates only; none: no
          * delegates). Emitted whenever delegate agents are configured, except
          * we still tell a no-delegate persona it has none. */
         if (has_tools || !persona_delegates_enabled(&persona))
         {
            char delblock[1024];
            persona_delegation_block(&persona, delblock, sizeof(delblock));
            ctx_appendf(buf, cap, &pos, "%s", delblock);
         }
      }
   }

   /* Recent delegation outcomes (DB1 agent_log). */
   if (verbose)
   {
      db1_agent_log_display_t rows[5];
      int n = db1_agent_log_list_recent(rows, 5);
      if (n > 0 && pos < cap - 256)
         ctx_appendf(buf, cap, &pos, "# Recent Delegations\n");
      for (int i = 0; i < n && pos < cap - 256; i++)
      {
         const char *drole = rows[i].role[0] ? rows[i].role : "?";
         const char *dagent = rows[i].agent_name[0] ? rows[i].agent_name : "?";
         if (rows[i].success)
            ctx_appendf(buf, cap, &pos, "- [%s] via %s: OK (%d turns, %d tools)\n", drole, dagent,
                        rows[i].turns, rows[i].tool_calls);
         else
            ctx_appendf(buf, cap, &pos, "- [%s] via %s: FAILED (%.80s)\n", drole, dagent,
                        rows[i].error[0] ? rows[i].error : "unknown");
      }
      if (n > 0 && pos < cap - 256)
         ctx_appendf(buf, cap, &pos, "\n");
   }

   /* Workspace project descriptions and style guides */
   if (verbose)
   {
      char *ws_ctx = workspace_build_context_from_config();
      if (ws_ctx && ws_ctx[0])
      {
         size_t ws_len = strlen(ws_ctx);
         if (pos + ws_len < cap)
         {
            memcpy(buf + pos, ws_ctx, ws_len);
            pos += ws_len;
         }
      }
      free(ws_ctx);
   }

   persona_free(&persona);
   if (owns_memory_scope)
      kb_client_memory_scope_context_clear();
   buf[pos] = '\0';
   return buf;
}

/* Count active sessions in DB1 excluding the current session. */
static int count_active_sessions(void)
{
   db1_session_state_summary_t rows[128];
   int n = db1_session_state_list(rows, 128);
   const char *cur = session_id();
   int count = 0;
   for (int i = 0; i < n; i++)
   {
      if (rows[i].session_id[0] && strcmp(rows[i].session_id, cur) != 0)
         count++;
   }
   return count;
}

/* Return the configured stale-session threshold in seconds.
 * Defaults to CONFIG_DEFAULT_STALE_SESSION_SECS (14400 = 4 hours) when unset. */
static int stale_session_threshold_secs(void)
{
   return config_worktree_stale_secs() > 0 ? config_worktree_stale_secs()
                                           : CONFIG_DEFAULT_STALE_SESSION_SECS;
}

/* Remove sibling worktrees for a stale session.
 * Uses worktree_cleanup() which checks each workspace's git root for the
 * standard .aimee-<project>-<short_session> sibling directory. */
static void remove_stale_worktrees(const char *sid)
{
   for (int i = 0; i < config_workspace_count(); i++)
   {
      char git_root[MAX_PATH_LEN];
      if (git_repo_root(config_workspaces(i), git_root, sizeof(git_root)) == 0)
         worktree_cleanup(git_root, sid, NULL);
   }
}

/* The memory overlay's owner maintenance lane: folds each named ended session's
 * raw memories into one summary under that owner's maintenance Operator. Absent
 * when the memory overlay is not linked; a request can never reach it. */
extern int aimee_module_memory_maintenance_extension(const char *verb, const char *principal,
                                                     const char *args_json, char *out, int cap)
    __attribute__((weak));

/* Fold the pruned sessions' memories, grouped by the owner each session
 * belongs to (at most 64 sessions per owner per call). */
static void compact_pruned_sessions(char (*ids)[DB1_SS_SID_LEN],
                                    char (*owners)[DB1_SS_PRINCIPAL_LEN], int n)
{
   if (!aimee_module_memory_maintenance_extension)
      return;
   int done[64] = {0};
   for (int i = 0; i < n && i < 64; i++)
   {
      if (done[i] || !ids[i][0] || !owners[i][0])
         continue;
      cJSON *args = cJSON_CreateObject();
      cJSON *sessions = cJSON_AddArrayToObject(args, "sessions");
      for (int j = i; j < n && j < 64; j++)
      {
         if (done[j] || !ids[j][0] || strcmp(owners[j], owners[i]) != 0)
            continue;
         cJSON_AddItemToArray(sessions, cJSON_CreateString(ids[j]));
         done[j] = 1;
      }
      char *raw = cJSON_PrintUnformatted(args);
      cJSON_Delete(args);
      static char reply[16384];
      reply[0] = '\0';
      int rc = raw ? aimee_module_memory_maintenance_extension("compact_windows", owners[i], raw,
                                                               reply, (int)sizeof(reply))
                   : -1;
      free(raw);
      cJSON *answer = rc == 0 ? cJSON_Parse(reply) : NULL;
      const cJSON *summaries = cJSON_GetObjectItemCaseSensitive(answer, "summaries");
      if (answer && strcmp(jo_cstr(answer, "status"), "ok") == 0 && cJSON_IsNumber(summaries))
         LOG_INFO("session", "folded %d ended session(s) of %s into summaries",
                  (int)summaries->valuedouble, owners[i]);
      else
         LOG_WARN("session", "ended-session memory fold for %s did not run: %.200s", owners[i],
                  reply[0] ? reply : "no reply");
      cJSON_Delete(answer);
   }
}

/* Prune stale sessions: fold their memories, run maintenance, clean up worktrees
 * and DB1 state rows. This replaces the explicit wrapup command for ended sessions. */
void prune_stale_sessions(void)
{
   int did_maintenance = 0;

   char stale_ids[64][DB1_SS_SID_LEN];
   static char owners[64][DB1_SS_PRINCIPAL_LEN];
   char pruned[64][DB1_SS_SID_LEN];
   int pruned_count = 0;
   int n = db1_session_state_list_expired(stale_session_threshold_secs(), stale_ids, 64);
   const char *cur = session_id();

   for (int i = 0; i < n; i++)
   {
      const char *stale_sid = stale_ids[i];
      if (!stale_sid[0] || strcmp(stale_sid, cur) == 0)
         continue;

      /* Remember whose session this was: its memories are folded below. */
      db1_server_session_owner_t owner;
      memset(&owner, 0, sizeof(owner));
      if (db1_server_session_owner_get(stale_sid, &owner) == 0 && owner.principal[0])
      {
         snprintf(pruned[pruned_count], sizeof(pruned[pruned_count]), "%s", stale_sid);
         snprintf(owners[pruned_count], sizeof(owners[pruned_count]), "%s", owner.principal);
         pruned_count++;
      }
      did_maintenance = 1;

      /* Remove worktrees for this session */
      remove_stale_worktrees(stale_sid);

      /* Delete the stale state row + child tables from DB1 */
      db1_session_state_delete(stale_sid);
   }

   /* Run global maintenance if any sessions were pruned */
   if (did_maintenance)
   {
      /* Scan conversations */
      char dirs[8][MAX_PATH_LEN];
      int dir_count = config_conversation_dirs(dirs, 8);
      kb_client_memory_scan_conversations(dirs, dir_count);

      /* Expire session directives */
      kb_client_directive_expire_session();

      /* Extract anti-patterns */
      kb_client_anti_pattern_extract_from_feedback();
      kb_client_anti_pattern_extract_from_failures();

      /* Learn style */
      kb_client_memory_learn_style();

      /* Fold the ended sessions' raw memories into summaries. */
      compact_pruned_sessions(pruned, owners, pruned_count);

      /* Regenerate rules — round-tripped through aimee-kb so the cache
       * inside that process gets refreshed alongside the local one. */

      char *md = kb_client_rules_generate();
      free(md);
   }

   /* Clean up expired server_sessions and their worktrees (DB1). */
   {
      int threshold = stale_session_threshold_secs();
      char expired_ids[128][DB1_SS_ID_LEN];
      int n = db1_server_session_list_expired(threshold, expired_ids, 128);
      for (int i = 0; i < n; i++)
      {
         if (expired_ids[i][0])
            remove_stale_worktrees(expired_ids[i]);
      }
      (void)db1_server_session_delete_expired(threshold);
   }
}

/* session_start_emit: shared body for cmd_session_start (CLI dispatch) and
 * the hooks.session_start RPC. Callers supply the hook payload (already
 * read) and a sink for the brief text. The CLI wrapper uses stdout; the
 * server RPC uses an open_memstream buffer so the captured brief can be
 * returned to the thin client. */

/* Changelog + index-scan results produced by session_build_changelog and
 * consumed by the brief emitter and the background re-indexer. */
typedef struct
{
   char buf[WM_MAX_VALUE_LEN];
   int has_changelog;
   char index_projects[MAX_WORKTREES][128];
   char index_roots[MAX_WORKTREES][MAX_PATH_LEN];
   char index_heads[MAX_WORKTREES][64];
   int index_count;
} session_changelog_t;

/* The startup integrity gate is gone.
 *
 * It ran a SQLite quick-check on a database file and tried to recover it in
 * place, aborting the hook if it could not. None of that is available against a
 * database server, and none of it is this process's business: a PostgreSQL
 * server checks its own consistency, and a client that found it unreachable
 * could not repair it anyway. Reachability shows up where it is actionable --
 * the first operation that needs the store fails and says so.
 */

/* Enforce the max-sessions cap: prune idle sessions when at the cap, then warn
 * (never refuse — a hook failure would block the user) if still over. */
static void session_enforce_session_cap(void)
{
   if (config_max_sessions() <= 0)
      return;
   int active = count_active_sessions();
   if (active >= config_max_sessions())
   {
      prune_stale_sessions();
      active = count_active_sessions();
      if (active >= config_max_sessions())
         fprintf(stderr,
                 "aimee: warning: %d active session(s) at cap (%d). "
                 "Run 'aimee session clean' to remove idle sessions.\n",
                 active, config_max_sessions());
   }
}

/* Collect deduplicated git roots for configured workspaces and client_cwd
 * (used for the session-start changelog and background index check). Client
 * sessions no longer provision or register client-side worktrees. */
static int session_collect_git_roots(const char *client_cwd, char roots[][MAX_PATH_LEN], int cap)
{
   int count = 0;
   for (int i = 0; i < config_workspace_count() && count < cap; i++)
   {
      struct stat ws_st;
      if (stat(config_workspaces(i), &ws_st) != 0 || !S_ISDIR(ws_st.st_mode))
         continue;
      char gr[MAX_PATH_LEN];
      if (git_repo_root(config_workspaces(i), gr, sizeof(gr)) == 0)
      {
         int dup = 0;
         for (int j = 0; j < count; j++)
            if (strcmp(roots[j], gr) == 0)
               dup = 1;
         if (!dup)
            snprintf(roots[count++], MAX_PATH_LEN, "%s", gr);
      }
   }

   char cwd[MAX_PATH_LEN];
   if (count < cap && ((client_cwd && client_cwd[0]) || getcwd(cwd, sizeof(cwd))))
   {
      if (client_cwd && client_cwd[0])
         snprintf(cwd, sizeof(cwd), "%s", client_cwd);
      char gr[MAX_PATH_LEN];
      if (git_repo_root(cwd, gr, sizeof(gr)) == 0)
      {
         int dup = 0;
         for (int j = 0; j < count; j++)
            if (strcmp(roots[j], gr) == 0)
               dup = 1;
         if (!dup)
            snprintf(roots[count++], MAX_PATH_LEN, "%s", gr);
      }
   }
   return count;
}

/* Compute the per-project changelog vs the previous session's main HEADs,
 * persist the new HEADs for next time, store the changelog in working memory,
 * and record which projects need a background main-index scan. */
static void session_build_changelog(const char *client_cwd, const char *sid,
                                    session_changelog_t *cl)
{
   cl->has_changelog = 0;
   cl->index_count = 0;

   char heads_path[MAX_PATH_LEN];
   snprintf(heads_path, sizeof(heads_path), "%s/main_heads.json", config_output_dir());

   /* Load previous main heads */
   cJSON *prev_heads = NULL;
   {
      FILE *hf = fopen(heads_path, "r");
      if (hf)
      {
         fseek(hf, 0, SEEK_END);
         long hlen = ftell(hf);
         fseek(hf, 0, SEEK_SET);
         if (hlen > 0 && hlen < 65536)
         {
            char *hbuf = malloc(hlen + 1);
            if (hbuf)
            {
               size_t nr = fread(hbuf, 1, hlen, hf);
               hbuf[nr] = '\0';
               prev_heads = cJSON_Parse(hbuf);
               free(hbuf);
            }
         }
         fclose(hf);
      }
   }

   /* For each workspace, get current main HEAD and build changelog */
   int cl_off = 0;
   cJSON *new_heads = cJSON_CreateObject();
   char roots[MAX_WORKTREES][MAX_PATH_LEN];
   int root_count = session_collect_git_roots(client_cwd, roots, MAX_WORKTREES);

   for (int i = 0; i < root_count; i++)
   {
      const char *ws_root = roots[i];
      if (!ws_root[0])
         continue;

      const char *proj_name = session_project_name_from_root(ws_root);

      /* Get current HEAD of default branch */
      char head_cmd_buf[MAX_PATH_LEN + 64];
      snprintf(head_cmd_buf, sizeof(head_cmd_buf), "%s", ws_root);
      const char *rev_argv[] = {"git", "-C", head_cmd_buf, "rev-parse", "HEAD", NULL};
      char *head_out = NULL;
      int rc = safe_exec_capture(rev_argv, &head_out, 256);
      if (rc != 0 || !head_out)
      {
         free(head_out);
         continue;
      }

      /* Trim newline */
      size_t hlen = strlen(head_out);
      while (hlen > 0 && (head_out[hlen - 1] == '\n' || head_out[hlen - 1] == '\r'))
         head_out[--hlen] = '\0';

      if (hlen == 0)
      {
         free(head_out);
         continue;
      }

      cJSON_AddStringToObject(new_heads, proj_name, head_out);

      (void)queue_main_index_scan_if_needed(proj_name, ws_root, head_out, cl->index_projects,
                                            cl->index_roots, cl->index_heads, &cl->index_count);

      /* Check for previous HEAD */
      cJSON *ph = prev_heads ? cJSON_GetObjectItem(prev_heads, proj_name) : NULL;
      if (ph && cJSON_IsString(ph) && ph->valuestring[0] && strcmp(ph->valuestring, head_out) != 0)
      {
         /* Compute changelog: git log --oneline prev..current */
         char prev_range[192];
         snprintf(prev_range, sizeof(prev_range), "%s..%s", ph->valuestring, head_out);
         const char *log_argv[] = {"git",         "-C",  ws_root,    "log", "--oneline",
                                   "--no-merges", "-20", prev_range, NULL};
         char *log_out = NULL;
         rc = safe_exec_capture(log_argv, &log_out, 4096);

         /* Compute file diff stats */
         const char *stat_argv[] = {"git",      "-C", ws_root, "diff", "--stat", "--stat-width=60",
                                    prev_range, NULL};
         char *stat_out = NULL;
         int src = safe_exec_capture(stat_argv, &stat_out, 4096);

         /* Count commits */
         const char *count_argv[] = {"git", "-C", ws_root, "rev-list", "--count", prev_range, NULL};
         char *count_out = NULL;
         safe_exec_capture(count_argv, &count_out, 64);
         int commit_count = count_out ? atoi(count_out) : 0;

         if (rc == 0 && log_out && log_out[0])
         {
            cl->has_changelog = 1;
            session_changelog_append(cl->buf, sizeof(cl->buf), &cl_off, proj_name, commit_count,
                                     log_out, src == 0 ? stat_out : NULL);
         }

         free(log_out);
         free(stat_out);
         free(count_out);
      }
      free(head_out);
   }

   /* Save current heads for next session */
   {
      char *hj = cJSON_PrintUnformatted(new_heads);
      if (hj)
      {
         FILE *hf = fopen(heads_path, "w");
         if (hf)
         {
            fputs(hj, hf);
            fclose(hf);
         }
         free(hj);
      }
   }
   cJSON_Delete(new_heads);
   if (prev_heads)
      cJSON_Delete(prev_heads);

   /* Store changelog in working memory */
   if (cl->has_changelog)
   {
      cl->buf[sizeof(cl->buf) - 1] = '\0';
      db1_wm_set(sid, "session_changelog", cl->buf, "system", 0);
   }
}

/* Ensure .mcp.json + Claude Code trust exist in the CWD so MCP-capable
 * clients get aimee tools. */
static void session_ensure_mcp_files(void)
{
   char mcp_cwd[MAX_PATH_LEN];
   if (getcwd(mcp_cwd, sizeof(mcp_cwd)))
   {
      ensure_claude_code_trust(mcp_cwd);
   }
}

/* Build and emit the session brief (context + changelog) to `out`, and persist
 * a copy to session-<sid>.brief.md for later audit. */
static void session_emit_brief(FILE *out, const char *sid, const char *client_cwd,
                               int has_changelog, const char *changelog_buf)
{
   char *brief = build_session_context(client_cwd[0] ? client_cwd : NULL);

   /* Output: for hooks, print to stdout (text mode) */
   if (brief[0])
      fputs(brief, out);

   /* Output changelog */
   if (has_changelog)
      fprintf(out, "# Changes Since Last Session\n%s\n", changelog_buf);

   /* Persist the brief so operators can audit "what did aimee inject at session
    * start?" after the fact. Per-session file; ignore errors so no hook path
    * regresses on disk-full. */
   if (brief[0] || has_changelog)
   {
      char brief_path[MAX_PATH_LEN];
      snprintf(brief_path, sizeof(brief_path), "%s/session-%s.brief.md", config_output_dir(), sid);
      FILE *bp = fopen(brief_path, "w");
      if (bp)
      {
         if (brief[0])
            fputs(brief, bp);
         if (has_changelog)
            fprintf(bp, "# Changes Since Last Session\n%s\n", changelog_buf);
         fclose(bp);
      }
   }

   free(brief);
}

typedef struct
{
   char name[256];
   time_t mtime;
} session_brief_entry_t;

static int cmp_brief_mtime_desc(const void *a, const void *b)
{
   const session_brief_entry_t *ea = a;
   const session_brief_entry_t *eb = b;
   if (eb->mtime > ea->mtime)
      return 1;
   if (eb->mtime < ea->mtime)
      return -1;
   return strcmp(eb->name, ea->name);
}

/* Keep at most `keep` newest session-*.brief.md files in `dir` so long-lived
 * servers do not accumulate unbounded per-session brief files. */
static void session_prune_briefs(const char *dir, int keep)
{
   if (!dir || !dir[0] || keep < 0)
      return;
   DIR *d = opendir(dir);
   if (!d)
      return;
   session_brief_entry_t *entries = NULL;
   int n = 0;
   int cap = 0;
   const char *prefix = "session-";
   const char *suffix = ".brief.md";
   const size_t plen = strlen(prefix);
   const size_t slen = strlen(suffix);
   struct dirent *de;
   while ((de = readdir(d)) != NULL)
   {
      size_t nlen = strlen(de->d_name);
      if (nlen <= plen + slen || strncmp(de->d_name, prefix, plen) != 0 ||
          strcmp(de->d_name + nlen - slen, suffix) != 0)
         continue;
      if (nlen >= sizeof(entries[0].name))
         continue;
      char full[MAX_PATH_LEN];
      snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
      struct stat st;
      if (stat(full, &st) != 0)
         continue;
      if (n == cap)
      {
         int new_cap = cap ? cap * 2 : 64;
         session_brief_entry_t *grown = realloc(entries, (size_t)new_cap * sizeof(*entries));
         if (!grown)
            break;
         entries = grown;
         cap = new_cap;
      }
      snprintf(entries[n].name, sizeof(entries[n].name), "%s", de->d_name);
      entries[n].mtime = st.st_mtime;
      n++;
   }
   closedir(d);
   if (n > keep)
   {
      qsort(entries, (size_t)n, sizeof(*entries), cmp_brief_mtime_desc);
      for (int i = keep; i < n; i++)
      {
         char full[MAX_PATH_LEN];
         snprintf(full, sizeof(full), "%s/%s", dir, entries[i].name);
         (void)unlink(full);
      }
   }
   free(entries);
}

/* Background janitor: throttle via a timestamp file and touch it at most once
 * every 6 hours, pruning stale session-*.brief.md files. */
static void session_run_janitor(void)
{
   const char *out_dir = config_output_dir();
   char janitor_ts[MAX_PATH_LEN];
   snprintf(janitor_ts, sizeof(janitor_ts), "%s/janitor.ts", out_dir);
   int should_run = 0;
   struct stat jst;
   if (stat(janitor_ts, &jst) != 0)
      should_run = 1; /* never run before */
   else if (difftime(time(NULL), jst.st_mtime) > 6 * 3600)
      should_run = 1;

   if (should_run)
   {
      /* Touch the timestamp file first to prevent concurrent runs */
      FILE *tf = fopen(janitor_ts, "w");
      if (tf)
         fclose(tf);

      session_prune_briefs(out_dir, 32);
   }
}

void session_start_emit(app_ctx_t *ctx, const char *hook_input, FILE *out)
{
   if (!out)
      out = stdout;
   if (!hook_input)
      hook_input = "";

   /* Default to "startup" when the source is unknown. */
   int is_startup;
   char client_cwd[MAX_PATH_LEN];
   session_start_parse_hook(hook_input, &is_startup, client_cwd, sizeof(client_cwd));

   /* Corruption detection, cap enforcement, and stale-session pruning only
    * run on "startup". On resume/compact the DB was already checked at
    * startup, the session counts don't change mid-session, and the heavy
    * cascade inside prune_stale_sessions (memory_scan_conversations,
    * anti-pattern extraction, rules_generate) would pile onto every compact
    * otherwise — a major source of CPU storms. */
   if (is_startup)
      session_enforce_session_cap();

   /* Load existing state to preserve user-set fields (session_mode, tdd_mode)
    * that must survive context compact/resume events. Client sessions do not
    * provision or register client-side worktrees, so clear any stale mapping. */
   const char *sid = session_id();
   session_state_t state;
   session_state_load(&state, sid);
   /* Reset session-start-owned fields while preserving user settings */
   state.worktree_count = 0;
   state.hook_call_count = 0;
   state.orch_direct_edits = 0;
   state.orch_nudge_sent = 0;
   snprintf(state.guardrail_mode, sizeof(state.guardrail_mode), "%s", config_guardrail_mode());

   /* Compute the changelog vs the previous session's HEADs and record any
    * projects needing a background main-index scan. */
   session_changelog_t cl;
   session_build_changelog(client_cwd, sid, &cl);

   /* Persist state to DB1. */
   state.dirty = 1;
   session_state_force_save(&state, sid);

   session_ensure_mcp_files();
   session_emit_brief(out, sid, client_cwd, cl.has_changelog, cl.buf);
   session_run_janitor();

   if (cl.index_count > 0)
      platform_hooks_background_reindex(cl.index_projects, cl.index_roots, cl.index_heads,
                                        cl.index_count);
}

/* session_brief_emit: the workspace-INDEPENDENT session brief for the remote
 * thin-client SessionStart path (Proposal 1 Phase 1 / session.brief_assemble).
 *
 * Runs only build_session_context — persona principles + learned Rules + key
 * facts — and deliberately NONE of session_start_emit's workspace side-effects
 * (no worktree checkout, no session_state persistence, no background reindex).
 * client_cwd is intentionally NOT passed: on a remote server the client's tree
 * is absent, and resolving paths from a client-supplied cwd would let a thin
 * client probe the server filesystem. The workspace-dependent half (local
 * .aimee-rules/AGENTS.md discovery) is assembled client-side in Phase 2.
 *
 * Endpoint-level never-empty floor: build_session_context already falls back to
 * persona/mode principles, but if a wholly-unconfigured server yields nothing,
 * emit a minimal neutral pointer block rather than an empty brief. */
void session_brief_emit(FILE *out)
{
   if (!out)
      out = stdout;
   char *brief = build_session_context(NULL);
   if (brief && brief[0])
      fputs(brief, out);
   else
      fputs("# Aimee Context\n"
            "- Use `aimee memory search <terms>` for prior project context.\n"
            "- Use `aimee index find <symbol>` for indexed code lookup.\n",
            out);
   free(brief);
}

/* --- cmd_launch --- */

/* --- cmd_wrapup --- */
