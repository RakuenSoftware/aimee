/* cli_v1_print_core.c: core non-JSON output printers split from cli_v1_routes_b.c. */
/* ===================================================================
 * /v1 thin-client routing: route CLI subcommands through the server's native /v1 HTTP endpoints.
 * Unported commands fail in cli_main before reaching the server.
 * =================================================================== */
#include "cli_argspec.h"
#include "cli_v1_routes_internal.h"
#include "platform_path.h"
#include "cli_client.h"
#define V1_PROTOCOL_VERSION 1
#include "util.h"
#include <aimee/workspace/client_diff.h> /* workspace.mirror-sync ships the client diff */
#include "aimee_client.h" /* aimee_client_request: transport-agnostic /v1 client (Windows path) */
#include "code_collect.h" /* code_collect_files + code_collect_discover_repos (thin-client push) */
#if !defined(_WIN32) && !defined(_WIN64)
#include "aimee_home.h"
#include <dirent.h>
#include <stdio.h> /* fprintf: the grant marshaller explains its own refusals */
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif /* !_WIN32 (preamble guard) */

/* --- Non-JSON output formatting --- */

void print_mcp_content(cJSON *resp)
{
   cJSON *content = cJSON_GetObjectItemCaseSensitive(resp, "content");
   if (!cJSON_IsArray(content))
      return;
   cJSON *item;
   cJSON_ArrayForEach(item, content)
   {
      cJSON *type = cJSON_GetObjectItemCaseSensitive(item, "type");
      cJSON *text = cJSON_GetObjectItemCaseSensitive(item, "text");
      if (cJSON_IsString(type) && strcmp(type->valuestring, "text") == 0 && cJSON_IsString(text))
      {
         printf("%s", text->valuestring);
         size_t len = strlen(text->valuestring);
         if (len == 0 || text->valuestring[len - 1] != '\n')
            putchar('\n');
      }
   }
}

static int git_verify_text_is_failure(const char *text)
{
   if (!text)
      return 0;
   /* format=json structured verdict: a JSON payload whose verdict is not "passed"
    * (i.e. failed or unavailable) is a failure for the CLI exit code, so a scripted
    * `aimee git verify ... format=json` still exits nonzero. The autonomous driver
    * reads the verdict field directly and does not rely on the exit code. Only the
    * leading region is scanned (the top-level verdict is the 2nd key, after
    * schema_version) so a `"verdict":"failed"` substring inside a step's log tail
    * cannot spuriously flip the exit code. */
   if (text[0] == '{')
   {
      char head[96];
      snprintf(head, sizeof head, "%s", text);
      if (strstr(head, "\"verdict\":\"failed\"") != NULL ||
          strstr(head, "\"verdict\":\"unavailable\"") != NULL)
         return 1;
   }
   return strncmp(text, "FAIL:", 5) == 0 || strncmp(text, "error:", 6) == 0 ||
          strncmp(text, "verify busy:", 12) == 0 || strstr(text, ": FAIL (exit ") != NULL ||
          strstr(text, " step(s) failed -- verified with failures") != NULL;
}

int git_verify_response_is_failure(cJSON *resp)
{
   cJSON *content = cJSON_GetObjectItemCaseSensitive(resp, "content");
   if (!cJSON_IsArray(content))
      return 0;

   cJSON *item;
   cJSON_ArrayForEach(item, content)
   {
      cJSON *type = cJSON_GetObjectItemCaseSensitive(item, "type");
      cJSON *text = cJSON_GetObjectItemCaseSensitive(item, "text");
      if (cJSON_IsString(type) && strcmp(type->valuestring, "text") == 0 && cJSON_IsString(text) &&
          git_verify_text_is_failure(text->valuestring))
         return 1;
   }
   return 0;
}

void print_server_health(cJSON *resp)
{
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   cJSON *state = cJSON_GetObjectItemCaseSensitive(resp, "state");
   cJSON *uptime = cJSON_GetObjectItemCaseSensitive(resp, "uptime");
   cJSON *connections = cJSON_GetObjectItemCaseSensitive(resp, "connections");

   cJSON *ready = cJSON_GetObjectItemCaseSensitive(resp, "ready");
   cJSON *not_ready = cJSON_GetObjectItemCaseSensitive(resp, "not_ready");
   /* A server that answers but is not ready is not "ok": that is the state in
    * which every governed action is refused, and the one this command is run in. */
   int unready = cJSON_IsFalse(ready);
   printf("aimee-server: %s\n", unready                  ? "not ready"
                                : cJSON_IsString(status) ? status->valuestring
                                                         : "unknown");
   printf("  state:       %s\n", cJSON_IsString(state) ? state->valuestring : "unknown");
   if (unready)
      printf("  not ready:   %s\n", cJSON_IsString(not_ready) && not_ready->valuestring[0]
                                        ? not_ready->valuestring
                                        : "unknown");
   if (cJSON_IsNumber(uptime))
      printf("  uptime:      %.0fs\n", uptime->valuedouble);
   if (cJSON_IsNumber(connections))
      printf("  connections: %d\n", (int)connections->valuedouble);

   /* The kb line is the point of running this command on a sick install; print it
    * whenever the server sent one, and say plainly when the kb is unreachable
    * rather than leaving its absence to be interpreted. */
   /* Delegation is refused outright when no container runtime is reachable; the
    * server knew at boot, but used to say so only in its log. */
   cJSON *sandbox = cJSON_GetObjectItemCaseSensitive(resp, "delegate_sandbox");
   if (cJSON_IsObject(sandbox))
   {
      const char *ss = json_str(sandbox, "posture");
      const char *sd = json_str(sandbox, "detail");
      printf("delegates: %s\n", ss && ss[0] ? ss : "unknown");
      if (sd && sd[0])
         printf("  %s\n", sd);
   }

   cJSON *kb = cJSON_GetObjectItemCaseSensitive(resp, "kb");
   /* No KB configured is a normal standalone Server: personal memory is local,
    * and only shared-knowledge commands need a KB. Reporting it as a KB that
    * "did not answer" and claiming memory would not work was simply false. */
   if (cJSON_IsObject(kb) && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(kb, "configured")))
   {
      printf("aimee-kb: not configured (optional)\n");
      printf("  personal memory is served by this Server; shared-knowledge commands\n");
      printf("  (rules, notes, `--store kb`) need a connected KB.\n");
      return;
   }
   if (cJSON_IsObject(kb))
   {
      const char *kbs = json_str(kb, "status");
      printf("aimee-kb: %s\n", (kbs && kbs[0]) ? kbs : "unknown");
      /* Why the kb cannot work, straight from the kb, before any detail line.
       * These are the sentences someone is running this command to find; burying
       * them under the store/vector/embedder triple means reading "ok" first and
       * inferring the rest. */
      cJSON *blockers = cJSON_GetObjectItemCaseSensitive(kb, "blockers");
      if (cJSON_IsArray(blockers) && cJSON_GetArraySize(blockers) > 0)
      {
         cJSON *b;
         cJSON_ArrayForEach(b, blockers) if (cJSON_IsString(b))
             printf("  BLOCKED: %s\n", b->valuestring);
      }
      /* Advisory findings. They do not move the verdict, which is exactly why they
       * need printing: a kb that is genuinely "ok" can still be accumulating work
       * nothing will process, and a status line that only ever renders blockers
       * reports that as a clean bill of health. Measured: a typed-fact backlog of
       * 4 jobs, unclaimable for 11.5 hours, with `aimee status` showing "aimee-kb:
       * ok" and nothing else. */
      cJSON *kbwarn = cJSON_GetObjectItemCaseSensitive(kb, "warnings");
      if (cJSON_IsArray(kbwarn) && cJSON_GetArraySize(kbwarn) > 0)
      {
         cJSON *w;
         cJSON_ArrayForEach(w, kbwarn) if (cJSON_IsString(w))
             printf("  note: %s\n", w->valuestring);
      }
      /* An open transport breaker refuses every call locally, so the kb can be
       * "ok" here while nothing works. Print it before the detail lines: this is
       * the line that explains an index that answers "unavailable" on a server
       * whose kb looks healthy. */
      if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(kb, "queries_suppressed")))
      {
         cJSON *retry = cJSON_GetObjectItemCaseSensitive(kb, "retry_after_ms");
         printf("  QUERIES SUPPRESSED: the transport breaker is open, so kb calls are being\n");
         printf("  refused locally without reaching the kb%s.\n",
                cJSON_IsNumber(retry) && retry->valuedouble > 0 ? "" : " (retrying shortly)");
         if (cJSON_IsNumber(retry) && retry->valuedouble > 0)
            printf("  next retry in %lldms; see the server log for the cause.\n",
                   (long long)retry->valuedouble);
      }
      /* "degraded" means the kb ANSWERED and told us what is broken, so the detail
       * lines below are real and worth printing. Only a kb that never answered
       * gets the "did not answer" text — testing `== "ok"` would have sent every
       * degraded install down that branch and reported a running kb as absent. */
      if (kbs && (strcmp(kbs, "ok") == 0 || strcmp(kbs, "degraded") == 0))
      {
         cJSON *vec = cJSON_GetObjectItemCaseSensitive(kb, "vectors");
         printf("  store:       %s\n",
                cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(kb, "store_ok")) ? "ok"
                                                                               : "unavailable");
         printf("  vector index:%s\n",
                cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(kb, "vectors_ok")) ? "ok"
                                                                                 : "unavailable");
         printf("  embedder:    %s\n",
                cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(kb, "embed_configured"))
                    ? "configured"
                    : "not configured");
         if (cJSON_IsNumber(vec))
            printf("  vectors:     %d\n", (int)vec->valuedouble);
      }
      else
      {
         printf("  the knowledge base did not answer; memory and kb search will not work.\n");
         printf("  `aimee kb status` has the detail.\n");
         /* "did not answer" reads as a network problem, and the most common cause
          * is not. A kb that refuses to start fails CLOSED before it ever binds
          * the health port, so its diagnosis never reaches this response and
          * exists only in the container log. Measured: booting a 768-dimension
          * embedder over a corpus recorded at 384 logs the width, both sides, and
          * the remedy, then holds KB_STORE unready until the container crashloops --
          * and every operator-facing surface said "unreachable", pointing away
          * from the one place that already knew the answer. Name that place. */
         printf("  if it never became healthy, the reason is in its own log and not\n");
         printf("  on the network: `docker logs aimee-kb` (compose) or the kb\n");
         printf("  service log for your deployment.\n");
      }
   }
}

const char *json_str(cJSON *obj, const char *key)
{
   cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
   return cJSON_IsString(v) ? v->valuestring : "";
}

int json_int(cJSON *obj, const char *key, int def)
{
   cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
   return cJSON_IsNumber(v) ? v->valueint : def;
}

double json_double(cJSON *obj, const char *key, double def)
{
   cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
   return cJSON_IsNumber(v) ? v->valuedouble : def;
}

void print_jobs_list(cJSON *resp)
{
   cJSON *jobs = cJSON_GetObjectItemCaseSensitive(resp, "jobs");
   if (!cJSON_IsArray(jobs) || cJSON_GetArraySize(jobs) == 0)
   {
      printf("No jobs.\n");
      return;
   }

   printf("%-6s %-12s %-10s %-6s %-12s %s\n", "ID", "Role", "Status", "Turn", "Agent", "Created");
   cJSON *job;
   cJSON_ArrayForEach(job, jobs)
   {
      int turn = json_int(job, "cursor_turn", 0);
      char turn_buf[16];
      if (turn > 0)
         snprintf(turn_buf, sizeof(turn_buf), "%d", turn);
      else
         snprintf(turn_buf, sizeof(turn_buf), "--");
      printf("%-6d %-12s %-10s %-6s %-12s %s\n", json_int(job, "id", 0), json_str(job, "role"),
             json_str(job, "status"), turn_buf, json_str(job, "agent_name"),
             json_str(job, "created_at"));
   }
}

void print_mcp_audit(cJSON *resp)
{
   cJSON *items = cJSON_GetObjectItemCaseSensitive(resp, "items");
   if (!cJSON_IsArray(items) || cJSON_GetArraySize(items) == 0)
   {
      printf("No MCP clients registered.\n");
      return;
   }
   printf("%-20s %-8s %-36s %-12s %-20s %s\n", "client", "eco", "package", "verdict", "checked_at",
          "advisories");
   cJSON *item;
   cJSON_ArrayForEach(item, items)
   {
      printf("%-20s %-8s %-36s %-12s %-20s %s\n", json_str(item, "client"),
             json_str(item, "ecosystem")[0] ? json_str(item, "ecosystem") : "-",
             json_str(item, "name")[0] ? json_str(item, "name") : "-", json_str(item, "verdict"),
             json_str(item, "checked_at"), json_str(item, "advisory_ids"));
   }
}

void print_mcp_recheck(cJSON *resp)
{
   cJSON *items = cJSON_GetObjectItemCaseSensitive(resp, "items");
   if (!cJSON_IsArray(items) || cJSON_GetArraySize(items) == 0)
   {
      printf("No matching MCP clients.\n");
      return;
   }
   cJSON *item;
   cJSON_ArrayForEach(item, items)
   {
      if (strcmp(json_str(item, "verdict"), "skipped") == 0)
      {
         printf("%s: skipped\n", json_str(item, "client"));
         continue;
      }
      printf("%s: %s:%s %s%s%s\n", json_str(item, "client"), json_str(item, "ecosystem"),
             json_str(item, "name"), json_str(item, "verdict"),
             json_str(item, "advisory_ids")[0] ? " " : "", json_str(item, "advisory_ids"));
   }
}

void print_jobs_status(cJSON *resp)
{
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "job_status");
   cJSON *id = cJSON_GetObjectItemCaseSensitive(resp, "job_id");
   if (cJSON_IsString(status) && strcmp(status->valuestring, "not_found") == 0)
   {
      printf("Job %d not found.\n", cJSON_IsNumber(id) ? id->valueint : 0);
      return;
   }

   cJSON *job = cJSON_GetObjectItemCaseSensitive(resp, "job");
   if (!cJSON_IsObject(job))
      return;

   printf("Job #%d\n", json_int(job, "id", 0));
   printf("Role:      %s\n", json_str(job, "role"));
   const char *prompt = json_str(job, "prompt");
   if (prompt[0])
      printf("Prompt:    %.200s\n", prompt);
   printf("Status:    %s\n", json_str(job, "status"));
   int cursor = json_int(job, "cursor_turn", 0);
   if (cursor > 0)
      printf("Cursor:    turn %d\n", cursor);
   printf("Agent:     %s\n", json_str(job, "agent_name"));
   const char *lease = json_str(job, "lease_owner");
   if (lease[0])
      printf("Lease:     %s\n", lease);
   const char *tool = json_str(job, "current_tool");
   if (tool[0])
      printf("Tool:      %s\n", tool);
   int calls = json_int(job, "api_call_count", 0);
   if (calls > 0)
      printf("API calls: %d\n", calls);
   int default_max_turns = json_int(job, "default_max_turns", 0);
   int final_after_turns = json_int(job, "final_after_turns", 0);
   if (default_max_turns > 0)
      printf("Max turns: %d\n", default_max_turns);
   if (final_after_turns > 0)
      printf("Final after: turn %d\n", final_after_turns);
   const char *result = json_str(job, "result");
   if (result[0])
      printf("Result:    %.500s\n", result);
   const char *heartbeat = json_str(job, "heartbeat_at");
   if (heartbeat[0])
      printf("Heartbeat: %s\n", heartbeat);
   printf("Created:   %s\n", json_str(job, "created_at"));
   printf("Updated:   %s\n", json_str(job, "updated_at"));
}

void print_jobs_logs(cJSON *resp)
{
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "job_status");
   cJSON *id = cJSON_GetObjectItemCaseSensitive(resp, "job_id");
   int job_id = cJSON_IsNumber(id) ? id->valueint : 0;
   if (cJSON_IsString(status) && strcmp(status->valuestring, "not_found") == 0)
   {
      printf("Job %d not found.\n", job_id);
      return;
   }

   const char *log = json_str(resp, "log");
   if (!log[0])
   {
      cJSON *job = cJSON_GetObjectItemCaseSensitive(resp, "job");
      log = json_str(job, "result");
   }
   if (log[0])
      printf("%s%s", log, log[strlen(log) - 1] == '\n' ? "" : "\n");
   else
      printf("Job %d has no recorded result yet.\n", job_id);
}

void print_jobs_cancel(cJSON *resp)
{
   int job_id = json_int(resp, "job_id", 0);
   cJSON *cancelled = cJSON_GetObjectItemCaseSensitive(resp, "cancelled");
   if (cJSON_IsTrue(cancelled))
      printf("Job %d cancelled.\n", job_id);
   else
   {
      const char *msg = json_str(resp, "message");
      printf("%s\n", msg[0] ? msg : "No pending or running job found.");
   }
}

void print_toolset_list(cJSON *resp)
{
   cJSON *sets = cJSON_GetObjectItemCaseSensitive(resp, "toolsets");
   cJSON *item = NULL;
   cJSON_ArrayForEach(item, sets)
   {
      printf("%-16s %3d%s\n", json_str(item, "name"), json_int(item, "count", 0),
             cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "builtin")) ? "  built-in" : "");
   }
}

void print_toolset_show(cJSON *resp)
{
   printf("%s%s\n", json_str(resp, "name"),
          cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "builtin")) ? " (built-in)" : "");
   cJSON *includes = cJSON_GetObjectItemCaseSensitive(resp, "include");
   if (cJSON_IsArray(includes) && cJSON_GetArraySize(includes) > 0)
   {
      printf("include:");
      cJSON *item = NULL;
      cJSON_ArrayForEach(item, includes)
      {
         if (cJSON_IsString(item))
            printf(" %s", item->valuestring);
      }
      putchar('\n');
   }
   cJSON *tools = cJSON_GetObjectItemCaseSensitive(resp, "tools");
   if (cJSON_IsArray(tools) && cJSON_GetArraySize(tools) > 0)
   {
      printf("tools:");
      cJSON *item = NULL;
      cJSON_ArrayForEach(item, tools)
      {
         if (cJSON_IsString(item))
            printf(" %s", item->valuestring);
      }
      putchar('\n');
   }
}

void print_toolset_resolve(cJSON *resp)
{
   cJSON *tools = cJSON_GetObjectItemCaseSensitive(resp, "tools");
   cJSON *item = NULL;
   cJSON_ArrayForEach(item, tools)
   {
      if (cJSON_IsString(item))
         printf("%s\n", item->valuestring);
   }
}

void print_coord_jobs_list(cJSON *resp)
{
   cJSON *jobs = cJSON_GetObjectItemCaseSensitive(resp, "jobs");
   if (!cJSON_IsArray(jobs) || cJSON_GetArraySize(jobs) == 0)
   {
      printf("No coordinated jobs found.\n");
      return;
   }

   printf("%-6s %-8s %-12s %-6s %s\n", "ID", "Plan", "Status", "Para", "Created");
   cJSON *job;
   cJSON_ArrayForEach(job, jobs)
   {
      printf("%-6d %-8d %-12s %-6d %s\n", json_int(job, "id", 0), json_int(job, "plan_id", 0),
             json_str(job, "status"), json_int(job, "max_concurrent", 0),
             json_str(job, "created_at"));
   }
}

void print_coord_job_status(cJSON *resp)
{
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "job_status");
   cJSON *id = cJSON_GetObjectItemCaseSensitive(resp, "job_id");
   if (cJSON_IsString(status) && strcmp(status->valuestring, "not_found") == 0)
   {
      printf("Coordinated job %d not found.\n", cJSON_IsNumber(id) ? id->valueint : 0);
      return;
   }

   cJSON *job = cJSON_GetObjectItemCaseSensitive(resp, "job");
   if (!cJSON_IsObject(job))
      return;

   int total = json_int(job, "total", 0);
   int done = json_int(job, "done", 0);
   int failed = json_int(job, "failed", 0);
   int running = json_int(job, "running", 0);

   printf("Coordinated job #%d (plan #%d): %s\n", json_int(job, "id", 0),
          json_int(job, "plan_id", 0), json_str(job, "status"));
   printf("  Max concurrent: %d\n", json_int(job, "max_concurrent", 0));
   printf("  Total:   %d\n", total);
   printf("  Done:    %d\n", done);
   printf("  Running: %d\n", running);
   printf("  Failed:  %d\n", failed);
   printf("  Pending: %d\n", total - done - failed - running);

   cJSON *tasks = cJSON_GetObjectItemCaseSensitive(resp, "tasks");
   if (cJSON_IsArray(tasks) && cJSON_GetArraySize(tasks) > 0)
   {
      printf("\nTasks:\n");
      cJSON *task;
      cJSON_ArrayForEach(task, tasks)
      {
         printf("  #%-4d %-10s", json_int(task, "id", 0), json_str(task, "status"));
         const char *claimed = json_str(task, "claimed_by");
         if (claimed[0])
            printf(" [%s]", claimed);
         int step_id = json_int(task, "step_id", 0);
         if (step_id > 0)
            printf(" step:%d", step_id);
         const char *files = json_str(task, "files");
         if (files[0] && strcmp(files, "[]") != 0)
            printf(" files:%s", files);
         const char *error = json_str(task, "error");
         if (error[0])
            printf(" error:%.120s", error);
         printf("\n");
      }
   }
}

void print_coord_job_cancel(cJSON *resp)
{
   int job_id = json_int(resp, "job_id", 0);
   cJSON *cancelled = cJSON_GetObjectItemCaseSensitive(resp, "cancelled");
   if (cJSON_IsTrue(cancelled))
      printf("Coordinated job %d cancelled.\n", job_id);
   else
   {
      const char *msg = json_str(resp, "message");
      printf("%s\n", msg[0] ? msg : "No coordinated job found.");
   }
}

void print_coord_job_start(cJSON *resp)
{
   int job_id = json_int(resp, "job_id", 0);
   printf("Queued coord job #%d from plan #%d: %d tasks, max %d concurrent\n", job_id,
          json_int(resp, "plan_id", 0), json_int(resp, "tasks", 0),
          json_int(resp, "max_concurrent", 0));
   printf("Inspect packet progress with: aimee job status %d\n", job_id);
}

void print_aux_config(cJSON *resp)
{
   cJSON *aux = cJSON_GetObjectItemCaseSensitive(resp, "auxiliary");
   if (!cJSON_IsObject(aux))
      return;

   cJSON *enabled = cJSON_GetObjectItemCaseSensitive(aux, "enabled");
   const char *provider = json_str(aux, "default_provider");
   const char *model = json_str(aux, "default_model");
   printf("auxiliary.enabled:          %s\n", cJSON_IsTrue(enabled) ? "true" : "false");
   printf("auxiliary.default_provider: %s\n", provider[0] ? provider : "(none)");
   printf("auxiliary.default_model:    %s\n", model[0] ? model : "(none)");
   printf("auxiliary.default_max_tokens: %d\n", json_int(aux, "default_max_tokens", 0));

   cJSON *tasks = cJSON_GetObjectItemCaseSensitive(aux, "tasks");
   if (!cJSON_IsArray(tasks) || cJSON_GetArraySize(tasks) == 0)
   {
      printf("(no per-task overrides)\n");
      return;
   }

   printf("\n%-30s  %-20s  %-40s  %s\n", "task", "provider", "model", "max_tokens");
   printf("%-30s  %-20s  %-40s  %s\n", "----", "--------", "-----", "----------");
   cJSON *task;
   cJSON_ArrayForEach(task, tasks)
   {
      const char *name = json_str(task, "task");
      const char *prov = json_str(task, "provider");
      const char *mod = json_str(task, "model");
      int max_tokens = json_int(task, "max_tokens", 0);
      if (max_tokens > 0)
         printf("%-30s  %-20s  %-40s  %d\n", name, prov[0] ? prov : "(default)",
                mod[0] ? mod : "(default)", max_tokens);
      else
         printf("%-30s  %-20s  %-40s  (default)\n", name, prov[0] ? prov : "(default)",
                mod[0] ? mod : "(default)");
   }
}

void print_session_list(cJSON *resp)
{
   cJSON *sessions = cJSON_GetObjectItemCaseSensitive(resp, "sessions");
   if (!cJSON_IsArray(sessions) || cJSON_GetArraySize(sessions) == 0)
   {
      printf("No sessions.\n");
      return;
   }

   printf("%-36s %-10s %-19s %-19s %s\n", "SESSION", "CLIENT", "CREATED", "LAST ACTIVE", "TITLE");
   printf("%-36s %-10s %-19s %-19s %s\n", "-------", "------", "-------", "-----------", "-----");
   cJSON *s;
   cJSON_ArrayForEach(s, sessions)
   {
      const char *title = json_str(s, "title");
      printf("%-36s %-10s %-19s %-19s %s\n", json_str(s, "id"), json_str(s, "client_type"),
             json_str(s, "created_at"), json_str(s, "last_activity_at"), title[0] ? title : "-");
   }
}

void print_session_get(cJSON *resp)
{
   cJSON *s = cJSON_GetObjectItemCaseSensitive(resp, "session");
   if (!cJSON_IsObject(s))
      return;

   printf("session: %s\n", json_str(s, "id"));
   printf("  client:      %s\n", json_str(s, "client_type"));
   printf("  principal:   %s\n", json_str(s, "principal"));
   printf("  created:     %s\n", json_str(s, "created_at"));
   printf("  last active: %s\n", json_str(s, "last_activity_at"));

   const char *title = json_str(s, "title");
   const char *outcome = json_str(s, "outcome");
   const char *claude = json_str(s, "claude_session_id");
   if (title[0])
      printf("  title:       %s\n", title);
   if (outcome[0])
      printf("  outcome:     %s\n", outcome);
   if (claude[0])
      printf("  claude sid:  %s\n", claude);
}

void print_session_brief(cJSON *resp)
{
   cJSON *briefs = cJSON_GetObjectItemCaseSensitive(resp, "briefs");
   if (cJSON_IsArray(briefs))
   {
      if (cJSON_GetArraySize(briefs) == 0)
      {
         printf("No session briefs found.\n");
         return;
      }

      cJSON *b;
      cJSON_ArrayForEach(b, briefs)
      {
         cJSON *bytes = cJSON_GetObjectItemCaseSensitive(b, "bytes");
         printf("%s  %s  %lld bytes\n", json_str(b, "session_id"), json_str(b, "modified_at"),
                cJSON_IsNumber(bytes) ? (long long)bytes->valuedouble : 0LL);
      }
      return;
   }

   cJSON *brief = cJSON_GetObjectItemCaseSensitive(resp, "brief");
   if (cJSON_IsString(brief))
      printf("%s", brief->valuestring);
   else
   {
      cJSON *message = cJSON_GetObjectItemCaseSensitive(resp, "message");
      if (cJSON_IsString(message))
         printf("%s\n", message->valuestring);
   }
}

void print_insights_overview(cJSON *resp)
{
   if (!resp)
      return;

   cJSON *jdays = cJSON_GetObjectItemCaseSensitive(resp, "days");
   int days = cJSON_IsNumber(jdays) ? (int)jdays->valuedouble : 0;

   long long total_calls = 0, prompt = 0, completion = 0, cw = 0, cr = 0;
   double cost = 0.0;
   cJSON *j;
   if ((j = cJSON_GetObjectItemCaseSensitive(resp, "total_calls")) && cJSON_IsNumber(j))
      total_calls = (long long)j->valuedouble;
   if ((j = cJSON_GetObjectItemCaseSensitive(resp, "prompt_tokens")) && cJSON_IsNumber(j))
      prompt = (long long)j->valuedouble;
   if ((j = cJSON_GetObjectItemCaseSensitive(resp, "completion_tokens")) && cJSON_IsNumber(j))
      completion = (long long)j->valuedouble;
   if ((j = cJSON_GetObjectItemCaseSensitive(resp, "cache_write_tokens")) && cJSON_IsNumber(j))
      cw = (long long)j->valuedouble;
   if ((j = cJSON_GetObjectItemCaseSensitive(resp, "cache_read_tokens")) && cJSON_IsNumber(j))
      cr = (long long)j->valuedouble;
   if ((j = cJSON_GetObjectItemCaseSensitive(resp, "estimated_cost_usd")) && cJSON_IsNumber(j))
      cost = j->valuedouble;

   printf("Insights — last %d days\n", days);
   printf("  calls:           %lld\n", total_calls);
   printf("  prompt tokens:   %lld\n", prompt);
   printf("  completion:      %lld\n", completion);
   printf("  cache write:     %lld\n", cw);
   printf("  cache read:      %lld\n", cr);
   printf("  cost:            $%.4f\n", cost);

   /* Spend breakdown by usage_kind (§7), when the server reports it. The
    * billable figure is spend.total (excludes dedup-avoided cost). */
   cJSON *spend = cJSON_GetObjectItemCaseSensitive(resp, "spend");
   if (cJSON_IsObject(spend))
   {
      double s_real = 0.0, s_est = 0.0, s_avoid = 0.0, s_total = 0.0;
      if ((j = cJSON_GetObjectItemCaseSensitive(spend, "realized")) && cJSON_IsNumber(j))
         s_real = j->valuedouble;
      if ((j = cJSON_GetObjectItemCaseSensitive(spend, "estimated")) && cJSON_IsNumber(j))
         s_est = j->valuedouble;
      if ((j = cJSON_GetObjectItemCaseSensitive(spend, "avoided")) && cJSON_IsNumber(j))
         s_avoid = j->valuedouble;
      if ((j = cJSON_GetObjectItemCaseSensitive(spend, "total")) && cJSON_IsNumber(j))
         s_total = j->valuedouble;
      printf("  spend (billable):$%.4f  (realized $%.4f, estimated $%.4f", s_total, s_real, s_est);
      if (s_avoid > 0.0)
         printf(", avoided $%.4f", s_avoid);
      printf(")\n");
   }

   cJSON *models = cJSON_GetObjectItemCaseSensitive(resp, "models");
   int n_models = cJSON_IsArray(models) ? cJSON_GetArraySize(models) : 0;
   if (n_models == 0)
      printf("\n  Models: (none)\n");
   else
   {
      printf("\n  Models (top %d):\n", n_models);
      cJSON *m;
      cJSON_ArrayForEach(m, models)
      {
         const char *name = json_str(m, "model");
         long long mc = 0, mp = 0, mco = 0;
         double mcost = 0.0;
         if ((j = cJSON_GetObjectItemCaseSensitive(m, "calls")) && cJSON_IsNumber(j))
            mc = (long long)j->valuedouble;
         if ((j = cJSON_GetObjectItemCaseSensitive(m, "prompt_tokens")) && cJSON_IsNumber(j))
            mp = (long long)j->valuedouble;
         if ((j = cJSON_GetObjectItemCaseSensitive(m, "completion_tokens")) && cJSON_IsNumber(j))
            mco = (long long)j->valuedouble;
         if ((j = cJSON_GetObjectItemCaseSensitive(m, "estimated_cost_usd")) && cJSON_IsNumber(j))
            mcost = j->valuedouble;
         printf("    %-40s calls=%lld prompt=%lld completion=%lld cost=$%.4f\n",
                name && name[0] ? name : "(unknown)", mc, mp, mco, mcost);
      }
   }

   cJSON *roles = cJSON_GetObjectItemCaseSensitive(resp, "roles");
   int n_roles = cJSON_IsArray(roles) ? cJSON_GetArraySize(roles) : 0;
   if (n_roles > 0)
   {
      printf("\n  Roles (top %d):\n", n_roles);
      cJSON *r;
      cJSON_ArrayForEach(r, roles)
      {
         const char *name = json_str(r, "role");
         long long rc2 = 0;
         double rcost = 0.0;
         if ((j = cJSON_GetObjectItemCaseSensitive(r, "calls")) && cJSON_IsNumber(j))
            rc2 = (long long)j->valuedouble;
         if ((j = cJSON_GetObjectItemCaseSensitive(r, "estimated_cost_usd")) && cJSON_IsNumber(j))
            rcost = j->valuedouble;
         printf("    %-24s calls=%lld cost=$%.4f\n", name && name[0] ? name : "(unknown)", rc2,
                rcost);
      }
   }

   cJSON *tools = cJSON_GetObjectItemCaseSensitive(resp, "tools");
   int n_tools = cJSON_IsArray(tools) ? cJSON_GetArraySize(tools) : 0;
   if (n_tools > 0)
   {
      printf("\n  Tools (top %d):\n", n_tools);
      cJSON *t;
      cJSON_ArrayForEach(t, tools)
      {
         const char *name = json_str(t, "tool");
         long long tc = 0;
         double tcost = 0.0;
         if ((j = cJSON_GetObjectItemCaseSensitive(t, "calls")) && cJSON_IsNumber(j))
            tc = (long long)j->valuedouble;
         if ((j = cJSON_GetObjectItemCaseSensitive(t, "estimated_cost_usd")) && cJSON_IsNumber(j))
            tcost = j->valuedouble;
         printf("    %-32s calls=%lld cost=$%.4f\n", name && name[0] ? name : "(unknown)", tc,
                tcost);
      }
   }

   cJSON *platforms = cJSON_GetObjectItemCaseSensitive(resp, "platforms");
   int n_platforms = cJSON_IsArray(platforms) ? cJSON_GetArraySize(platforms) : 0;
   if (n_platforms > 0)
   {
      printf("\n  Platforms:\n");
      cJSON *p;
      cJSON_ArrayForEach(p, platforms)
      {
         const char *name = json_str(p, "platform");
         int sc = 0;
         if ((j = cJSON_GetObjectItemCaseSensitive(p, "session_count")) && cJSON_IsNumber(j))
            sc = (int)j->valuedouble;
         printf("    %-20s sessions=%d\n", name && name[0] ? name : "(unknown)", sc);
      }
   }

   cJSON *top_sessions = cJSON_GetObjectItemCaseSensitive(resp, "top_sessions");
   int n_top = cJSON_IsArray(top_sessions) ? cJSON_GetArraySize(top_sessions) : 0;
   if (n_top > 0)
   {
      printf("\n  Top sessions by cost:\n");
      cJSON *s;
      cJSON_ArrayForEach(s, top_sessions)
      {
         const char *sid = json_str(s, "session_id");
         const char *title = json_str(s, "title");
         double scost = 0.0;
         if ((j = cJSON_GetObjectItemCaseSensitive(s, "estimated_cost_usd")) && cJSON_IsNumber(j))
            scost = j->valuedouble;
         char sid8[9] = "(none)  ";
         if (sid && sid[0])
            snprintf(sid8, sizeof(sid8), "%.8s", sid);
         printf("    %-8s %-32s cost=$%.4f\n", sid8, (title && title[0]) ? title : "(untitled)",
                scost);
      }
   }

   cJSON *delegates = cJSON_GetObjectItemCaseSensitive(resp, "delegates");
   int n_deleg = cJSON_IsArray(delegates) ? cJSON_GetArraySize(delegates) : 0;
   if (n_deleg > 0)
   {
      printf("\n  Delegates by role:\n");
      cJSON *d;
      cJSON_ArrayForEach(d, delegates)
      {
         const char *name = json_str(d, "role");
         int dtotal = 0, dcompleted = 0;
         if ((j = cJSON_GetObjectItemCaseSensitive(d, "total")) && cJSON_IsNumber(j))
            dtotal = (int)j->valuedouble;
         if ((j = cJSON_GetObjectItemCaseSensitive(d, "completed")) && cJSON_IsNumber(j))
            dcompleted = (int)j->valuedouble;
         printf("    %-20s total=%d completed=%d\n", name && name[0] ? name : "(unknown)", dtotal,
                dcompleted);
      }
   }
}
