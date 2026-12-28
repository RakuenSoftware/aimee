/* cli_v1_print_domain.c: domain non-JSON printers split from cli_v1_routes_c.c. */
/* ===================================================================
 * /v1 thin-client routing: route CLI subcommands through the server's native /v1 HTTP endpoints.
 * Unported commands fail in cli_main before reaching the server.
 * =================================================================== */

#include "cli_v1_routes_internal.h"
#include "platform_path.h"
#include "cli_client.h"
#define V1_PROTOCOL_VERSION 1
#include "util.h"         /* safe_exec_capture (workspace.mirror-sync ships the client diff) */
#include "aimee_client.h" /* aimee_client_request: transport-agnostic /v1 client (Windows path) */
#include "code_collect.h" /* code_collect_files + code_collect_discover_repos (thin-client push) */
/* Platform-independent, and used by print_index_scan which builds everywhere —
 * so it must sit OUTSIDE the POSIX-only preamble below. */
#include "workspace_scan_indexed.h" /* one verdict for "did this scan index anything" */
#if !defined(_WIN32) && !defined(_WIN64)
#include "aimee_home.h"
#include <dirent.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif /* !_WIN32 (preamble guard) */

void print_worktree_gc(cJSON *resp)
{
   if (!resp)
      return;
   const char *git_root = json_str(resp, "git_root");
   int dry_run = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "dry_run"));
   int force = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "force"));
   cJSON *jdays = cJSON_GetObjectItemCaseSensitive(resp, "max_age_days");
   int days = cJSON_IsNumber(jdays) ? (int)jdays->valuedouble : 0;
   cJSON *jscan = cJSON_GetObjectItemCaseSensitive(resp, "scanned");
   int scanned = cJSON_IsNumber(jscan) ? (int)jscan->valuedouble : 0;
   cJSON *jrem = cJSON_GetObjectItemCaseSensitive(resp, "removed");
   int removed = cJSON_IsNumber(jrem) ? (int)jrem->valuedouble : 0;

   printf("Worktree GC — %s\n", git_root && git_root[0] ? git_root : "(unknown)");
   printf("  threshold: idle %dd%s%s\n", days, force ? ", --force" : "",
          dry_run ? ", --dry-run" : "");
   printf("  scanned:   %d worktree(s)\n", scanned);
   printf("  %s:   %d\n", dry_run ? "would remove" : "removed", removed);

   cJSON *cands = cJSON_GetObjectItemCaseSensitive(resp, "candidates");
   if (!cJSON_IsArray(cands) || cJSON_GetArraySize(cands) == 0)
   {
      printf("\n  No candidates.\n");
      return;
   }
   printf("\n  Candidates:\n");
   cJSON *c;
   cJSON_ArrayForEach(c, cands)
   {
      const char *path = json_str(c, "path");
      const char *branch = json_str(c, "branch");
      const char *reason = json_str(c, "reason");
      int eligible = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(c, "eligible"));
      printf("    [%s] %s\n", eligible ? "x" : " ", path && path[0] ? path : "(unknown)");
      if (branch && branch[0])
         printf("        branch: %s\n", branch);
      if (reason && reason[0])
         printf("        %s\n", reason);
   }
}

void print_session_close(cJSON *resp)
{
   cJSON *sid = cJSON_GetObjectItemCaseSensitive(resp, "session_id");
   if (cJSON_IsString(sid) && sid->valuestring[0])
      printf("closed session %s\n", sid->valuestring);
   else
      printf("closed session\n");
}

void print_rules_delete(cJSON *resp)
{
   cJSON *id = cJSON_GetObjectItemCaseSensitive(resp, "id");
   if (cJSON_IsNumber(id))
      printf("deleted rule %d\n", (int)id->valuedouble);
   else
      printf("deleted rule\n");
}

void print_agent_list(cJSON *resp)
{
   /* A server-side load failure now comes back as status:error (not a fake
    * empty roster). Surface it as an error, not as "No agents configured" —
    * the two are different problems and only one is fixed by adding an agent. */
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (cJSON_IsString(status) && strcmp(status->valuestring, "error") == 0)
   {
      cJSON *msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
      printf("error: %s\n", cJSON_IsString(msg) ? msg->valuestring : "agent list failed");
      return;
   }
   cJSON *agents = cJSON_GetObjectItemCaseSensitive(resp, "agents");
   if (!cJSON_IsArray(agents) || cJSON_GetArraySize(agents) == 0)
   {
      printf("No agents configured.\n");
      return;
   }
   cJSON *preferred = cJSON_GetObjectItemCaseSensitive(resp, "default_delegate");
   if (cJSON_IsString(preferred) && preferred->valuestring[0])
      printf("Preferred delegate: %s (soft preference; normal routing is fallback)\n",
             preferred->valuestring);
   cJSON *ag;
   cJSON_ArrayForEach(ag, agents)
   {
      cJSON *name = cJSON_GetObjectItemCaseSensitive(ag, "name");
      cJSON *enabled = cJSON_GetObjectItemCaseSensitive(ag, "enabled");
      cJSON *tier = cJSON_GetObjectItemCaseSensitive(ag, "cost_tier");
      cJSON *parallel = cJSON_GetObjectItemCaseSensitive(ag, "max_parallel");
      cJSON *model = cJSON_GetObjectItemCaseSensitive(ag, "model");
      cJSON *endpoint = cJSON_GetObjectItemCaseSensitive(ag, "endpoint");
      cJSON *tools = cJSON_GetObjectItemCaseSensitive(ag, "tools_enabled");
      printf("%-16s %-6s tier=%d parallel=%d model=%s endpoint=%s%s\n",
             cJSON_IsString(name) ? name->valuestring : "?", cJSON_IsTrue(enabled) ? "ON" : "OFF",
             cJSON_IsNumber(tier) ? tier->valueint : 0,
             cJSON_IsNumber(parallel) ? parallel->valueint : 0,
             cJSON_IsString(model) ? model->valuestring : "",
             cJSON_IsString(endpoint) ? endpoint->valuestring : "",
             cJSON_IsTrue(tools) ? " [tools]" : "");
      /* Roles decide what each agent may be dispatched for, and `aimee delegate
       * --list-roles` is routed to this very method — so omitting them left that
       * flag printing a roster with no roles in it, and left an operator no way
       * to see the role set `agent roles` had just rewritten. */
      cJSON *roles = cJSON_GetObjectItemCaseSensitive(ag, "roles");
      if (cJSON_IsArray(roles) && cJSON_GetArraySize(roles) > 0)
      {
         printf("                 roles:");
         cJSON *role;
         cJSON_ArrayForEach(role, roles)
         {
            if (cJSON_IsString(role) && role->valuestring[0])
               printf(" %s", role->valuestring);
         }
         printf("\n");
      }
   }
}

void print_agent_local(cJSON *resp)
{
   printf("Local delegate '%s' registered: %s @ %s\n", json_str(resp, "name"),
          json_str(resp, "model"), json_str(resp, "endpoint"));
   cJSON *parallel = cJSON_GetObjectItemCaseSensitive(resp, "max_parallel");
   cJSON *ctx = cJSON_GetObjectItemCaseSensitive(resp, "context_window");
   cJSON *tools = cJSON_GetObjectItemCaseSensitive(resp, "tools_enabled");
   printf("  max_parallel=%d", cJSON_IsNumber(parallel) ? parallel->valueint : 0);
   if (cJSON_IsNumber(ctx))
      printf(" context_window=%d", ctx->valueint);
   printf(" tools=%s\n", cJSON_IsTrue(tools) ? "on" : "off");
   cJSON *mp = cJSON_GetObjectItemCaseSensitive(resp, "model_probe");
   cJSON *sp = cJSON_GetObjectItemCaseSensitive(resp, "slot_probe");
   if (cJSON_IsString(mp) && mp->valuestring[0])
      printf("  warning: %s\n", mp->valuestring);
   if (cJSON_IsString(sp) && sp->valuestring[0])
      printf("  warning: %s\n", sp->valuestring);
}

void print_agent_add(cJSON *resp)
{
   printf("Delegate '%s' saved: %s @ %s\n", json_str(resp, "name"), json_str(resp, "model"),
          json_str(resp, "endpoint"));
}

void print_agent_remove(cJSON *resp)
{
   printf("Delegate '%s' removed.\n", json_str(resp, "name"));
}

void print_agent_enabled(cJSON *resp, int enabled)
{
   printf("Delegate '%s' %s.\n", json_str(resp, "name"), enabled ? "enabled" : "disabled");
}

/* Report the string array the server stored under `key` (roles / personas).
 * agent.roles and agent.personas are WRITES: with no csv the server resets the
 * agent to its default set, so the operator must see the resulting list to know
 * what was dropped. Both used to share the agent.enable printer, which named the
 * wrong operation and showed none of it. */
void print_agent_string_list(cJSON *resp, const char *key, const char *label)
{
   /* Both commands report on a bare `<name>` and mutate with a csv, so the wording
    * has to follow which one happened — "set to" on a read would claim a write
    * that did not occur. */
   int read_only = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "read_only"));
   printf("Delegate '%s' %s%s:", json_str(resp, "name"), label, read_only ? "" : " set to");
   cJSON *arr = cJSON_GetObjectItemCaseSensitive(resp, key);
   int printed = 0;
   cJSON *item = NULL;
   cJSON_ArrayForEach(item, arr)
   {
      if (cJSON_IsString(item) && item->valuestring[0])
      {
         printf(" %s", item->valuestring);
         printed++;
      }
   }
   if (!printed)
      printf(" (none)");
   printf("\n");
}

void print_agent_probe(cJSON *resp)
{
   printf("%s\n", json_str(resp, "name"));
   cJSON *models_status = cJSON_GetObjectItemCaseSensitive(resp, "models_status");
   cJSON *model_available = cJSON_GetObjectItemCaseSensitive(resp, "model_available");
   cJSON *slots_status = cJSON_GetObjectItemCaseSensitive(resp, "slots_status");
   cJSON *slots = cJSON_GetObjectItemCaseSensitive(resp, "detected_slots");
   cJSON *ctx = cJSON_GetObjectItemCaseSensitive(resp, "detected_context_window");
   cJSON *slots_source = cJSON_GetObjectItemCaseSensitive(resp, "slots_source");
   printf("  models: %s (%d)\n",
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "models_probe_skipped"))
              ? "not tested"
          : cJSON_IsTrue(model_available) ? "ok"
                                          : "warn",
          cJSON_IsNumber(models_status) ? models_status->valueint : 0);
   cJSON *mp = cJSON_GetObjectItemCaseSensitive(resp, "model_probe");
   if (cJSON_IsString(mp) && mp->valuestring[0])
      printf("  model_probe: %s\n", mp->valuestring);
   printf("  slots: %d", cJSON_IsNumber(slots) ? slots->valueint : 0);
   if (cJSON_IsNumber(ctx))
      printf(" context_window=%d", ctx->valueint);
   if (cJSON_IsString(slots_source) && strcmp(slots_source->valuestring, "config") == 0)
      printf(" (configured)\n");
   else
      printf(" (%d)\n", cJSON_IsNumber(slots_status) ? slots_status->valueint : 0);
   cJSON *sp = cJSON_GetObjectItemCaseSensitive(resp, "slot_probe");
   if (cJSON_IsString(sp) && sp->valuestring[0])
      printf("  slot_probe: %s\n", sp->valuestring);
   cJSON *run = cJSON_GetObjectItemCaseSensitive(resp, "execution_ok");
   if (run)
   {
      cJSON *lat = cJSON_GetObjectItemCaseSensitive(resp, "latency_ms");
      printf("  execution: %s latency=%dms %s\n", cJSON_IsTrue(run) ? "ok" : "failed",
             cJSON_IsNumber(lat) ? lat->valueint : 0, json_str(resp, "execution_message"));
   }
   else if (cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(resp, "execution_tested")))
      printf("  execution: not tested %s\n", json_str(resp, "execution_message"));
}

void print_trigger_list(cJSON *resp)
{
   cJSON *triggers = cJSON_GetObjectItemCaseSensitive(resp, "triggers");
   if (!cJSON_IsArray(triggers) || cJSON_GetArraySize(triggers) == 0)
   {
      printf("No trigger runs found.\n");
      return;
   }

   printf("%-16s %-16s %-10s %-40s %s\n", "ID", "SOURCE", "STATUS", "TASK", "QUEUED_AT");
   printf("%-16s %-16s %-10s %-40s %s\n", "--", "------", "------", "----", "---------");
   cJSON *t;
   cJSON_ArrayForEach(t, triggers)
   {
      const char *task = json_str(t, "task");
      char task_buf[41];
      if (strlen(task) > 40)
      {
         memcpy(task_buf, task, 37);
         task_buf[37] = '.';
         task_buf[38] = '.';
         task_buf[39] = '.';
         task_buf[40] = '\0';
         task = task_buf;
      }
      printf("%-16s %-16s %-10s %-40s %s\n", json_str(t, "id"), json_str(t, "source"),
             json_str(t, "status"), task, json_str(t, "queued_at"));
   }
}

static cJSON *trigger_object(cJSON *resp)
{
   cJSON *trigger = cJSON_GetObjectItemCaseSensitive(resp, "trigger");
   return cJSON_IsObject(trigger) ? trigger : resp;
}

void print_trigger_status(cJSON *resp)
{
   cJSON *t = trigger_object(resp);
   printf("id:          %s\n", json_str(t, "id"));
   printf("source:      %s\n", json_str(t, "source"));
   printf("event:       %s\n", json_str(t, "event"));
   printf("status:      %s\n", json_str(t, "status"));
   printf("task:        %s\n", json_str(t, "task"));
   printf("workspace:   %s\n", json_str(t, "workspace"));
   printf("pipeline_id: %s\n", json_str(t, "pipeline_id"));
   printf("queued_at:   %s\n", json_str(t, "queued_at"));
   printf("started_at:  %s\n", json_str(t, "started_at"));
   printf("finished_at: %s\n", json_str(t, "finished_at"));
   if (json_str(t, "error")[0])
      printf("error:       %s\n", json_str(t, "error"));
}

void print_trigger_fire(cJSON *resp)
{
   /* Proposals one-at-a-time fire returns a filed work item, not a trigger/pipeline pair. */
   if (json_str(resp, "work_item_id")[0])
   {
      printf("filed proposal: %s\n", json_str(resp, "proposal"));
      printf("work_item_id: %s\n", json_str(resp, "work_item_id"));
      return;
   }
   printf("trigger_id: %s\n", json_str(resp, "trigger_id"));
   if (json_str(resp, "pipeline_id")[0])
      printf("pipeline_id: %s\n", json_str(resp, "pipeline_id"));
   printf("status: %s\n", json_str(resp, "trigger_status")[0] ? json_str(resp, "trigger_status")
                                                              : json_str(resp, "status"));
}

void print_trigger_cancel(cJSON *resp)
{
   const char *id = json_str(resp, "trigger_id");
   if (id[0])
      printf("cancelled trigger %s\n", id);
   else
      printf("cancelled trigger\n");
}

void print_cron_list(cJSON *resp)
{
   cJSON *jobs = cJSON_GetObjectItemCaseSensitive(resp, "jobs");
   if (!cJSON_IsArray(jobs) || cJSON_GetArraySize(jobs) == 0)
   {
      printf("No cron jobs configured.\n");
      return;
   }

   printf("%-24s %-12s %-14s %-8s %-18s %s\n", "ID", "MODE", "SCHEDULE", "ENABLED", "LAST_STATUS",
          "TARGET");
   cJSON *job;
   cJSON_ArrayForEach(job, jobs)
   {
      cJSON *enabled = cJSON_GetObjectItemCaseSensitive(job, "enabled");
      printf("%-24s %-12s %-14s %-8s %-18s %s\n", json_str(job, "id"), json_str(job, "mode"),
             json_str(job, "schedule"), cJSON_IsTrue(enabled) ? "yes" : "no",
             json_str(job, "last_run_status"), json_str(job, "deliver_target"));
   }
}

void print_cron_show(cJSON *resp)
{
   cJSON *job = cJSON_GetObjectItemCaseSensitive(resp, "job");
   if (!cJSON_IsObject(job))
      job = resp;
   printf("id:                    %s\n", json_str(job, "id"));
   printf("schedule:              %s\n", json_str(job, "schedule"));
   printf("mode:                  %s\n", json_str(job, "mode"));
   printf("enabled:               %s\n",
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(job, "enabled")) ? "true" : "false");
   printf("workdir:               %s\n", json_str(job, "workdir"));
   printf("deliver_target:        %s\n", json_str(job, "deliver_target"));
   printf("skills:                %s\n", json_str(job, "skills_csv"));
   printf("context_from:          %s\n", json_str(job, "context_from"));
   printf("when_context_contains: %s\n", json_str(job, "when_context_contains"));
}

void print_cron_history(cJSON *resp)
{
   cJSON *runs = cJSON_GetObjectItemCaseSensitive(resp, "runs");
   if (!cJSON_IsArray(runs) || cJSON_GetArraySize(runs) == 0)
   {
      printf("No cron job runs found.\n");
      return;
   }

   printf("%-6s %-24s %-10s %-7s %-9s %s\n", "ID", "JOB", "STATUS", "SILENT", "DELIVERED",
          "COMPLETED");
   cJSON *run;
   cJSON_ArrayForEach(run, runs)
   {
      printf("%-6d %-24s %-10s %-7s %-9s %d\n", json_int(run, "id", 0), json_str(run, "job_id"),
             json_str(run, "status"),
             cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(run, "silent")) ? "yes" : "no",
             cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(run, "delivered")) ? "yes" : "no",
             json_int(run, "completed_at", 0));
   }
}

void print_cron_run(cJSON *resp)
{
   printf("job_id: %s\n", json_str(resp, "job_id"));
   printf("run_id: %d\n", json_int(resp, "run_id", 0));
   printf("status: %s\n", json_str(resp, "run_status"));
   printf("silent: %s\n",
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "silent")) ? "true" : "false");
   if (json_str(resp, "trigger_id")[0])
      printf("trigger_id: %s\n", json_str(resp, "trigger_id"));
   if (json_str(resp, "pipeline_id")[0])
      printf("pipeline_id: %s\n", json_str(resp, "pipeline_id"));
   if (json_str(resp, "error")[0])
      printf("error: %s\n", json_str(resp, "error"));
}

void print_index_scan(cJSON *resp)
{
   /* An error response (e.g. KB unavailable) carries no projects/files counts;
    * surface the message instead of formatting absent numbers, which would
    * otherwise print INT_MIN via (int)cJSON_GetNumberValue(NULL) == (int)NaN. */
   if (strcmp(json_str(resp, "status"), "error") == 0)
   {
      const char *msg = json_str(resp, "message");
      printf("==> Scan failed: %s\n", msg[0] ? msg : "knowledge service unavailable");
      return;
   }

   cJSON *skipped = cJSON_GetObjectItemCaseSensitive(resp, "skipped");
   if (cJSON_IsTrue(skipped))
   {
      const char *reason = json_str(resp, "reason");
      cJSON *retry = cJSON_GetObjectItemCaseSensitive(resp, "retry_after");
      if (strcmp(reason, "cooldown") == 0 && cJSON_IsNumber(retry))
         printf("==> Scan skipped: cooldown active (%lds remaining)\n", (long)retry->valuedouble);
      else if (strcmp(reason, "busy") == 0)
         printf("==> Scan skipped: another scan is already running\n");
      else
         printf("==> Scan skipped: %s\n", reason[0] ? reason : "no reason given");
      return;
   }

   int projects = json_int(resp, "projects", 0);
   int files = json_int(resp, "files", 0);
   int inspected = json_int(resp, "inspected", 0);
   int unchanged = inspected - files;
   if (inspected > 0 && unchanged > 0)
      printf("==> Scan complete: %d project(s), %d file(s) re-indexed (%d unchanged)\n", projects,
             files, unchanged);
   else
      printf("==> Scan complete: %d project(s), %d file(s) re-indexed\n", projects, files);

   /* A scan that walked a project and indexed nothing is not a success worth
    * reporting as one. It is what a caller sees when kb cannot read the tree —
    * a path it does not share, or one owned by another uid — and the bare
    * "Scan complete: 1 project(s), 0 file(s)" reads as done. `workspace add`
    * already warns in exactly this case; this makes the two agree. */
   if (projects > 0 && !workspace_scan_indexed(0, 0, inspected, files))
      printf("    warning: nothing was indexed — %s\n", WORKSPACE_SCAN_EMPTY_REASON);
}

void print_index_verify(cJSON *resp)
{
   const char *workspace = json_str(resp, "workspace_state");
   printf("index_state=%s revision=%lld workspace_state=%s verification=%s\n",
          json_str(resp, "index_state"), (long long)json_int(resp, "index_revision", 0),
          workspace[0] ? workspace : "unavailable", json_str(resp, "verification"));
   printf("modified=%d missing=%d unindexed=%d\n", json_int(resp, "modified_files", 0),
          json_int(resp, "missing_files", 0), json_int(resp, "unindexed_files", 0));
   cJSON *examples = cJSON_GetObjectItemCaseSensitive(resp, "examples");
   cJSON *example;
   cJSON_ArrayForEach(example, examples) if (cJSON_IsString(example))
       printf("  %s\n", example->valuestring);
}

void print_index_list(cJSON *resp)
{
   cJSON *projects = cJSON_GetObjectItemCaseSensitive(resp, "projects");
   if (!cJSON_IsArray(projects) || cJSON_GetArraySize(projects) == 0)
   {
      printf("No indexed projects.\n");
      return;
   }
   printf("%-30s %s\n", "PROJECT", "ROOT");
   printf("%-30s %s\n", "-------", "----");
   cJSON *p;
   cJSON_ArrayForEach(p, projects)
   {
      printf("%-30s %s\n", json_str(p, "name"), json_str(p, "root"));
   }
}

void print_index_find(cJSON *resp)
{
   cJSON *hits = cJSON_GetObjectItemCaseSensitive(resp, "hits");
   if (!cJSON_IsArray(hits) || cJSON_GetArraySize(hits) == 0)
   {
      printf("No matches.\n");
      return;
   }
   cJSON *h;
   cJSON_ArrayForEach(h, hits)
   {
      cJSON *line = cJSON_GetObjectItemCaseSensitive(h, "line");
      printf("  %s:%d  %-12s [%s]\n", json_str(h, "file_path"),
             cJSON_IsNumber(line) ? (int)line->valuedouble : 0, json_str(h, "kind"),
             json_str(h, "project"));
   }
}

void print_index_blast_radius(cJSON *resp)
{
   printf("Blast radius for %s:\n", json_str(resp, "file"));
   cJSON *dependents = cJSON_GetObjectItemCaseSensitive(resp, "dependents");
   cJSON *dependencies = cJSON_GetObjectItemCaseSensitive(resp, "dependencies");
   int shown = 0;
   if (cJSON_IsArray(dependents) && cJSON_GetArraySize(dependents) > 0)
   {
      printf("  Dependents (%d):\n", cJSON_GetArraySize(dependents));
      cJSON *d;
      cJSON_ArrayForEach(d, dependents)
      {
         if (cJSON_IsString(d))
            printf("    %s\n", d->valuestring);
      }
      shown = 1;
   }
   if (cJSON_IsArray(dependencies) && cJSON_GetArraySize(dependencies) > 0)
   {
      printf("  Dependencies (%d):\n", cJSON_GetArraySize(dependencies));
      cJSON *d;
      cJSON_ArrayForEach(d, dependencies)
      {
         if (cJSON_IsString(d))
            printf("    %s\n", d->valuestring);
      }
      shown = 1;
   }
   if (!shown)
      printf("  No dependents or dependencies found.\n");
}

void print_index_structure(cJSON *resp)
{
   cJSON *defs = cJSON_GetObjectItemCaseSensitive(resp, "definitions");
   if (!cJSON_IsArray(defs) || cJSON_GetArraySize(defs) == 0)
   {
      printf("No definitions found.\n");
      return;
   }
   cJSON *d;
   cJSON_ArrayForEach(d, defs)
   {
      cJSON *line = cJSON_GetObjectItemCaseSensitive(d, "line");
      printf("  %4d  %-12s %s\n", cJSON_IsNumber(line) ? (int)line->valuedouble : 0,
             json_str(d, "kind"), json_str(d, "name"));
   }
}

void print_index_callers(cJSON *resp)
{
   cJSON *hits = cJSON_GetObjectItemCaseSensitive(resp, "hits");
   if (!cJSON_IsArray(hits) || cJSON_GetArraySize(hits) == 0)
   {
      printf("No callers found.\n");
      return;
   }
   cJSON *h;
   cJSON_ArrayForEach(h, hits)
   {
      cJSON *line = cJSON_GetObjectItemCaseSensitive(h, "line");
      const char *caller = json_str(h, "caller");
      if (caller[0])
         printf("  %s:%d in %s() [%s]\n", json_str(h, "file_path"),
                cJSON_IsNumber(line) ? (int)line->valuedouble : 0, caller, json_str(h, "project"));
      else
         printf("  %s:%d (file scope) [%s]\n", json_str(h, "file_path"),
                cJSON_IsNumber(line) ? (int)line->valuedouble : 0, json_str(h, "project"));
   }
}

/* Print the AMBIGUOUS candidate rows shared by the --review view and the --dry-run
 * inline section. */
static void print_index_deps_ambiguous(cJSON *amb)
{
   cJSON *a;
   cJSON_ArrayForEach(a, amb)
   {
      cJSON *score = cJSON_GetObjectItemCaseSensitive(a, "evidence_score");
      printf("  %s -> %s  [%s, score %.2f]  %s\n", json_str(a, "caller_repo"),
             json_str(a, "candidate_definer"), json_str(a, "review_class"),
             cJSON_IsNumber(score) ? score->valuedouble : 0.0, json_str(a, "symbol"));
   }
}

/* S6: `aimee index deps`. Three response shapes: the AMBIGUOUS review queue
 * (--review / status=ambiguous) carries an `ambiguous` array + `overflow.dropped`;
 * --dry-run carries BOTH a `deps` array (down to LOW) and an inline `ambiguous`
 * array with `dry_run:true`; the default carries a `deps` edge array + `truncated`. */
void print_index_deps(cJSON *resp)
{
   int dry_run = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "dry_run"));
   cJSON *amb = cJSON_GetObjectItemCaseSensitive(resp, "ambiguous");
   /* --review view: an `ambiguous` array with no `deps` (dry-run has both). */
   if (cJSON_IsArray(amb) && !dry_run)
   {
      if (cJSON_GetArraySize(amb) == 0)
         printf("No ambiguous candidates in the review queue.\n");
      print_index_deps_ambiguous(amb);
      cJSON *ov = cJSON_GetObjectItemCaseSensitive(resp, "overflow");
      cJSON *dropped = ov ? cJSON_GetObjectItemCaseSensitive(ov, "dropped") : NULL;
      if (cJSON_IsNumber(dropped) && dropped->valuedouble > 0)
         printf("WARNING: %d ambiguous candidate(s) dropped from the review queue (overflow); "
                "tune distinctiveness or widen review_queue_max.\n",
                (int)dropped->valuedouble);
      return;
   }

   if (dry_run)
      printf("[dry-run: candidate inspection — every band incl. LOW/AMBIGUOUS; nothing written]\n");

   cJSON *deps = cJSON_GetObjectItemCaseSensitive(resp, "deps");
   if (!cJSON_IsArray(deps) || cJSON_GetArraySize(deps) == 0)
   {
      printf("No cross-repo dependencies found.\n");
      if (!dry_run)
         return;
   }
   cJSON *d;
   cJSON_ArrayForEach(d, deps)
   {
      cJSON *sc = cJSON_GetObjectItemCaseSensitive(d, "symbol_count");
      cJSON *cc = cJSON_GetObjectItemCaseSensitive(d, "call_site_count");
      cJSON *ex = cJSON_GetObjectItemCaseSensitive(d, "example");
      const char *etype = json_str(d, "evidence_type");
      const char *bkind = json_str(d, "build_kind");
      char evtag[48] = "";
      if (etype[0] && strcmp(etype, "symbol_resolved") != 0)
         snprintf(evtag, sizeof(evtag), "  [%s%s%s]", etype, bkind[0] ? ":" : "", bkind);
      printf("  %s -> %s  %-7s  (%d symbol(s), %d call site(s))%s\n", json_str(d, "caller_repo"),
             json_str(d, "definer_repo"), json_str(d, "tier"),
             cJSON_IsNumber(sc) ? (int)sc->valuedouble : 0,
             cJSON_IsNumber(cc) ? (int)cc->valuedouble : 0, evtag);
      if (ex && json_str(ex, "symbol")[0])
      {
         cJSON *line = cJSON_GetObjectItemCaseSensitive(ex, "line");
         printf("      e.g. %s at %s:%d\n", json_str(ex, "symbol"), json_str(ex, "file"),
                cJSON_IsNumber(line) ? (int)line->valuedouble : 0);
      }
   }
   cJSON *trunc = cJSON_GetObjectItemCaseSensitive(resp, "truncated");
   if (cJSON_IsBool(trunc) && cJSON_IsTrue(trunc))
      printf("(results truncated; narrow the query)\n");

   /* --dry-run: also print the AMBIGUOUS candidates the pipeline held back. */
   if (dry_run && cJSON_IsArray(amb))
   {
      int na = cJSON_GetArraySize(amb);
      printf("ambiguous candidates (%d):\n", na);
      if (na == 0)
         printf("  (none)\n");
      print_index_deps_ambiguous(amb);
   }
}

void print_hud_status(cJSON *resp)
{
   cJSON *mode = cJSON_GetObjectItemCaseSensitive(resp, "mode");
   cJSON *total_calls = cJSON_GetObjectItemCaseSensitive(resp, "total_calls");
   cJSON *successful_calls = cJSON_GetObjectItemCaseSensitive(resp, "successful_calls");
   cJSON *failed_calls = cJSON_GetObjectItemCaseSensitive(resp, "failed_calls");
   cJSON *prompt = cJSON_GetObjectItemCaseSensitive(resp, "total_prompt_tokens");
   cJSON *completion = cJSON_GetObjectItemCaseSensitive(resp, "total_completion_tokens");
   cJSON *cache_w = cJSON_GetObjectItemCaseSensitive(resp, "total_cache_write_tokens");
   cJSON *cache_r = cJSON_GetObjectItemCaseSensitive(resp, "total_cache_read_tokens");
   cJSON *cost = cJSON_GetObjectItemCaseSensitive(resp, "total_estimated_cost_usd");
   cJSON *turns = cJSON_GetObjectItemCaseSensitive(resp, "total_turns");
   cJSON *tools = cJSON_GetObjectItemCaseSensitive(resp, "total_tool_calls");
   cJSON *latency = cJSON_GetObjectItemCaseSensitive(resp, "avg_latency_ms");
   cJSON *recent = cJSON_GetObjectItemCaseSensitive(resp, "recent_calls");
   cJSON *recent_ok = cJSON_GetObjectItemCaseSensitive(resp, "recent_successes");

   long long prompt_tokens = cJSON_IsNumber(prompt) ? (long long)prompt->valuedouble : 0;
   long long completion_tokens =
       cJSON_IsNumber(completion) ? (long long)completion->valuedouble : 0;
   long long cache_write = cJSON_IsNumber(cache_w) ? (long long)cache_w->valuedouble : 0;
   long long cache_read = cJSON_IsNumber(cache_r) ? (long long)cache_r->valuedouble : 0;
   const char *mode_value = "unknown";

   if (cJSON_IsString(mode) && mode->valuestring[0])
      mode_value = mode->valuestring;

   printf("Session Status\n");
   printf("  Mode:        %s\n", mode_value);
   printf("  Delegates:   %d total  (%d ok, %d failed)\n",
          cJSON_IsNumber(total_calls) ? (int)total_calls->valuedouble : 0,
          cJSON_IsNumber(successful_calls) ? (int)successful_calls->valuedouble : 0,
          cJSON_IsNumber(failed_calls) ? (int)failed_calls->valuedouble : 0);
   printf("  Tokens:      %lld prompt / %lld completion", prompt_tokens, completion_tokens);
   if (cache_write > 0 || cache_read > 0)
      printf(" | cache: %lldw / %lldr", cache_write, cache_read);
   if (cJSON_IsNumber(cost) && cost->valuedouble > 0.0)
      printf(" | ~$%.4f", cost->valuedouble);
   printf("\n");
   printf("  Turns:       %d  |  Tool calls: %d\n",
          cJSON_IsNumber(turns) ? (int)turns->valuedouble : 0,
          cJSON_IsNumber(tools) ? (int)tools->valuedouble : 0);
   printf("  Avg latency: %.0f ms\n", cJSON_IsNumber(latency) ? latency->valuedouble : 0.0);
   printf("  Recent (5m): %d calls  (%d ok)\n",
          cJSON_IsNumber(recent) ? (int)recent->valuedouble : 0,
          cJSON_IsNumber(recent_ok) ? (int)recent_ok->valuedouble : 0);
}

void print_init_run(cJSON *resp)
{
   cJSON *local = cJSON_GetObjectItemCaseSensitive(resp, "local_ready");
   cJSON *knowledge = cJSON_GetObjectItemCaseSensitive(resp, "knowledge_ready");
   cJSON *rules_generated = cJSON_GetObjectItemCaseSensitive(resp, "rules_generated");
   cJSON *rules_exists = cJSON_GetObjectItemCaseSensitive(resp, "rules_already_exists");

   printf("Initialized\n");
   printf("  Local:      %s\n", cJSON_IsTrue(local) ? "ready" : "unavailable");
   printf("  Knowledge:  %s\n", cJSON_IsTrue(knowledge) ? "ready" : "not ready");
   if (cJSON_IsTrue(rules_generated))
      printf("  Rules:      generated .aimee-rules\n");
   else if (cJSON_IsTrue(rules_exists))
      printf("  Rules:      existing .aimee-rules preserved\n");

   cJSON *k = cJSON_GetObjectItemCaseSensitive(resp, "knowledge");
   cJSON *msg = cJSON_IsObject(k) ? cJSON_GetObjectItemCaseSensitive(k, "message") : NULL;
   cJSON *rem = cJSON_IsObject(k) ? cJSON_GetObjectItemCaseSensitive(k, "remediation") : NULL;
   if (!cJSON_IsTrue(knowledge) && cJSON_IsString(msg) && msg->valuestring[0])
      printf("  Note:       %s\n", msg->valuestring);
   if (!cJSON_IsTrue(knowledge) && cJSON_IsString(rem) && rem->valuestring[0])
      printf("  Fix:        %s\n", rem->valuestring);
}

void print_episode_list(cJSON *resp)
{
   cJSON *episodes = cJSON_GetObjectItemCaseSensitive(resp, "episodes");
   if (!cJSON_IsArray(episodes) || cJSON_GetArraySize(episodes) == 0)
   {
      printf("No episodes recorded.\n");
      return;
   }
   cJSON *ep;
   cJSON_ArrayForEach(ep, episodes)
   {
      const char *agent = json_str(ep, "agent");
      const char *role = json_str(ep, "role");
      const char *ts = json_str(ep, "created_at");
      int turns = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ep, "turns"));
      int tools = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ep, "tool_calls"));
      int conf = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ep, "confidence"));
      int lat = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(ep, "latency_ms"));
      int ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ep, "success"));
      printf("%-16s [%-8s] %2d turns %2d tools %s conf=%d %dms  %s\n", agent[0] ? agent : "?",
             role[0] ? role : "?", turns, tools, ok ? "ok  " : "FAIL", conf, lat, ts[0] ? ts : "?");
   }
}

void print_delegate_status_object(cJSON *job, cJSON *full_result, cJSON *result_limit)
{
   cJSON *id = cJSON_GetObjectItemCaseSensitive(job, "job_id");
   cJSON *status = cJSON_GetObjectItemCaseSensitive(job, "job_status");
   cJSON *role = cJSON_GetObjectItemCaseSensitive(job, "role");
   cJSON *agent = cJSON_GetObjectItemCaseSensitive(job, "agent_name");
   cJSON *turns = cJSON_GetObjectItemCaseSensitive(job, "cursor_turn");
   cJSON *result = cJSON_GetObjectItemCaseSensitive(job, "result");
   cJSON *tool = cJSON_GetObjectItemCaseSensitive(job, "current_tool");
   cJSON *calls = cJSON_GetObjectItemCaseSensitive(job, "api_call_count");
   cJSON *default_max_turns = cJSON_GetObjectItemCaseSensitive(job, "default_max_turns");
   cJSON *final_after_turns = cJSON_GetObjectItemCaseSensitive(job, "final_after_turns");
   cJSON *heartbeat = cJSON_GetObjectItemCaseSensitive(job, "heartbeat_at");
   cJSON *created = cJSON_GetObjectItemCaseSensitive(job, "created_at");
   cJSON *updated = cJSON_GetObjectItemCaseSensitive(job, "updated_at");

   printf("job_id: %d\n", cJSON_IsNumber(id) ? id->valueint : 0);
   printf("status: %s\n", cJSON_IsString(status) ? status->valuestring : "unknown");
   if (cJSON_IsString(role) && role->valuestring[0])
      printf("role: %s\n", role->valuestring);
   if (cJSON_IsString(agent) && agent->valuestring[0])
      printf("agent: %s\n", agent->valuestring);
   if (cJSON_IsNumber(turns))
      printf("turns: %d\n", turns->valueint);
   if (cJSON_IsString(tool) && tool->valuestring[0])
      printf("tool: %s\n", tool->valuestring);
   if (cJSON_IsNumber(calls) && calls->valueint > 0)
      printf("api_calls: %d\n", calls->valueint);
   if (cJSON_IsNumber(default_max_turns) && default_max_turns->valueint > 0)
      printf("max_turns: %d\n", default_max_turns->valueint);
   if (cJSON_IsNumber(final_after_turns) && final_after_turns->valueint > 0)
      printf("final_after: turn %d\n", final_after_turns->valueint);
   if (cJSON_IsString(heartbeat) && heartbeat->valuestring[0])
      printf("heartbeat_at: %s\n", heartbeat->valuestring);
   if (cJSON_IsString(updated) && updated->valuestring[0])
      printf("updated_at: %s\n", updated->valuestring);
   if (cJSON_IsString(created) && created->valuestring[0])
      printf("created_at: %s\n", created->valuestring);
   if (cJSON_IsString(result) && result->valuestring[0])
   {
      if (cJSON_IsTrue(full_result))
      {
         printf("result: %s\n", result->valuestring);
      }
      else
      {
         int limit = cJSON_IsNumber(result_limit) ? result_limit->valueint : 200;
         if (limit < 0)
            limit = 0;
         int len = (int)strlen(result->valuestring);
         printf("result: %.*s\n", limit, result->valuestring);
         if (len > limit)
            printf("result_truncated: true\nresult_chars: %d\n", len);
      }
   }
}

void print_workspace_add(cJSON *resp)
{
   const char *path = json_str(resp, "path");
   cJSON *projects = cJSON_GetObjectItemCaseSensitive(resp, "projects");
   int count = cJSON_IsArray(projects) ? cJSON_GetArraySize(projects) : 0;
   printf("workspace: added %s (%d project(s) discovered)\n", path, count);
   if (cJSON_IsArray(projects))
   {
      cJSON *p;
      cJSON_ArrayForEach(p, projects)
      {
         const char *name = json_str(p, "name");
         if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(p, "indexed")))
            printf("  indexed: %s\n", name);
         else
            printf("  %s (not indexed: %s)\n", name, json_str(p, "reason"));
      }
   }
}

void print_workspace_get(cJSON *resp)
{
   cJSON *m = cJSON_GetObjectItemCaseSensitive(resp, "manifest");
   if (!cJSON_IsObject(m))
   {
      printf("workspace: no manifest returned\n");
      return;
   }
   printf("root:     %s\n", json_str(m, "root"));
   printf("provider: %s\n", json_str(m, "provider"));
   printf("exists:   %s\n",
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "exists")) ? "yes" : "no");
   cJSON *vcs = cJSON_GetObjectItemCaseSensitive(m, "vcs");
   if (cJSON_IsObject(vcs))
   {
      const char *remote = json_str(vcs, "remote");
      const char *head = json_str(vcs, "head");
      const char *branch = json_str(vcs, "branch");
      if ((remote && remote[0]) || (head && head[0]) || (branch && branch[0]))
      {
         printf("vcs:\n");
         if (remote && remote[0])
            printf("  remote: %s\n", remote);
         if (branch && branch[0])
            printf("  branch: %s\n", branch);
         if (head && head[0])
            printf("  head:   %s\n", head);
      }
      else
         printf("vcs:      (not a git repo)\n");
   }
}

void print_workspace_list(cJSON *resp)
{
   cJSON *workspaces = cJSON_GetObjectItemCaseSensitive(resp, "workspaces");
   if (!cJSON_IsArray(workspaces) || cJSON_GetArraySize(workspaces) == 0)
   {
      printf("No workspaces configured. Use 'aimee workspace add <path>' to add one.\n");
      return;
   }
   cJSON *ws;
   cJSON_ArrayForEach(ws, workspaces)
   {
      /* Surface a non-default provider and (for mirror) its vcs coordinates so a
       * detached/mirror workspace is distinguishable from a plain co-located one. */
      const char *prov = json_str(ws, "provider");
      const char *remote = json_str(ws, "remote");
      const char *head = json_str(ws, "head");
      if (prov && prov[0] && strcmp(prov, "shared") != 0)
      {
         printf("%s  [%s", json_str(ws, "path"), prov);
         if (remote && remote[0])
            printf(" remote=%s", remote);
         if (head && head[0])
            printf(" head=%.10s", head);
         printf("]\n");
      }
      else
         printf("%s\n", json_str(ws, "path"));
      cJSON *projs = cJSON_GetObjectItemCaseSensitive(ws, "projects");
      if (cJSON_IsArray(projs))
      {
         cJSON *pr;
         cJSON_ArrayForEach(pr, projs) if (cJSON_IsString(pr)) printf("  %s\n", pr->valuestring);
      }
   }
}
