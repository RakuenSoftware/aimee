/* ===================================================================
 * /v1 thin-client routing: the eval.* family — its marshallers and its
 * printers — moved out of cli_v1_routes_b.c and cli_v1_routes_c.c, which had
 * both reached the 2500-line hard limit when the regression-candidate surface
 * landed. Split by command family rather than at an arbitrary cut, the same
 * way cli_v1_routes_e.c holds memory.*, so an eval change stays in one file.
 * =================================================================== */

#include "cli_v1_routes_internal.h"
#include "cJSON.h"
#include "cli_client.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if !defined(_WIN32) && !defined(_WIN64)
#include "aimee_home.h"
#include <sys/stat.h>
#endif
/* Unconditional, as in every sibling cli_v1_routes*.c: MinGW supplies unistd.h
 * and getcwd, and guarding it out on Windows removed the declaration while
 * leaving the call -- which is exactly how this file broke the Windows build. */
#include <unistd.h>

cJSON *marshal_eval_run(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("eval.run");
   if (opts.pos_count > 0)
      cJSON_AddStringToObject(req, "suite_dir", opts.positional[0]);
   const char *ablation = cli_args_get(&opts, "ablation");
   if (ablation)
      cJSON_AddStringToObject(req, "ablation", ablation);
   const char *runs = cli_args_get(&opts, "runs");
   if (runs)
      cJSON_AddNumberToObject(req, "runs", atoi(runs));
   const char *seed = cli_args_get(&opts, "seed");
   if (seed)
      cJSON_AddNumberToObject(req, "seed", strtoul(seed, NULL, 10));
   char cwd[4096];
   if (getcwd(cwd, sizeof(cwd)))
      cJSON_AddStringToObject(req, "cwd", cwd);
   return req;
}

cJSON *marshal_eval_results(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("eval.results");
   if (opts.pos_count > 0)
      cJSON_AddStringToObject(req, "suite", opts.positional[0]);
   return req;
}

cJSON *marshal_eval_candidates(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("eval.candidates");
   const char *state = cli_args_get(&opts, "state");
   if (state)
      cJSON_AddStringToObject(req, "state", state);
   const char *limit = cli_args_get(&opts, "limit");
   if (limit)
      cJSON_AddNumberToObject(req, "limit", atoi(limit));
   return req;
}

cJSON *marshal_eval_candidates_update(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("eval.candidates-update");
   if (opts.pos_count > 0)
      cJSON_AddStringToObject(req, "op", opts.positional[0]);
   const char *dir = cli_args_get(&opts, "suite-dir");
   if (dir)
      cJSON_AddStringToObject(req, "suite_dir", dir);
   const char *suite = cli_args_get(&opts, "suite");
   if (suite)
      cJSON_AddStringToObject(req, "suite", suite);
   const char *id = cli_args_get(&opts, "id");
   if (id)
      cJSON_AddNumberToObject(req, "id", atoi(id));
   const char *reason = cli_args_get(&opts, "reason");
   if (reason)
      cJSON_AddStringToObject(req, "reason", reason);
   const char *by = cli_args_get(&opts, "by");
   if (by)
      cJSON_AddStringToObject(req, "by", by);
   const char *min_occ = cli_args_get(&opts, "min-occurrences");
   if (min_occ)
      cJSON_AddNumberToObject(req, "min_occurrences", atoi(min_occ));
   const char *windows = cli_args_get(&opts, "retire-windows");
   if (windows)
      cJSON_AddNumberToObject(req, "retire_windows", atoi(windows));
   const char *window_days = cli_args_get(&opts, "window-days");
   if (window_days)
      cJSON_AddNumberToObject(req, "window_days", atoi(window_days));
   char cwd[4096];
   if (getcwd(cwd, sizeof(cwd)))
      cJSON_AddStringToObject(req, "cwd", cwd);
   return req;
}

cJSON *marshal_learning_approaches(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("learning.approaches");
   if (opts.pos_count > 0)
      cJSON_AddStringToObject(req, "goal", opts.positional[0]);
   char cwd[4096];
   if (getcwd(cwd, sizeof cwd))
      cJSON_AddStringToObject(req, "cwd", cwd);
   return req;
}

void pt_print_learning_approaches(const char *method, cJSON *resp)
{
   (void)method;
   cJSON *arr = cJSON_GetObjectItemCaseSensitive(resp, "approaches");
   if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) == 0)
   {
      printf("No scoped configured-test approach observations are available.\n");
      return;
   }
   const char *advisory = json_str(resp, "advisory");
   if (advisory && advisory[0])
      printf("%s\n\n", advisory);
   cJSON *it = NULL;
   cJSON_ArrayForEach(it, arr)
   {
      printf("Configured tests %s; observed tool calls:", json_str(it, "verdict"));
      cJSON *action = NULL;
      cJSON_ArrayForEach(action, cJSON_GetObjectItemCaseSensitive(it, "actions"))
          printf(" %s%s%s", json_str(action, "namespace"),
                 json_str(action, "namespace")[0] ? ":" : "", json_str(action, "name"));
      printf("\n  Receipt: %s\n", json_str(it, "source_ref"));
   }
}

cJSON *marshal_learning_attribution(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("learning.attribution");
   if (opts.pos_count > 0)
      cJSON_AddStringToObject(req, "suite", opts.positional[0]);
   return req;
}

void pt_print_learning_attribution(const char *method, cJSON *resp)
{
   (void)method;
   cJSON *arr = cJSON_GetObjectItemCaseSensitive(resp, "arms");
   if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) == 0)
   {
      printf("No ablation arms recorded. Run `aimee eval run <suite> --ablation all` first.\n");
      return;
   }
   printf("Baseline: %s (a capability needs %d paired tasks to carry a claim)\n\n",
          json_str(resp, "baseline"), json_int(resp, "min_tasks", 0));
   printf("%-14s %-7s %-8s %s\n", "REMOVED", "TASKS", "DELTA", "VERDICT");
   cJSON *it = NULL;
   cJSON_ArrayForEach(it, arr)
   {
      cJSON *tasks = cJSON_GetObjectItemCaseSensitive(it, "tasks_compared");
      cJSON *delta = cJSON_GetObjectItemCaseSensitive(it, "delta");
      int attributable = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(it, "attributable"));
      double d = cJSON_IsNumber(delta) ? delta->valuedouble : 0.0;
      const char *verdict = !attributable ? "not enough paired runs"
                            : d > 0.0     ? "removing it cost us"
                            : d < 0.0     ? "runs were better without it"
                                          : "no measured effect";
      printf("%-14s %-7d %-+8.3f %s\n", json_str(it, "ablation"),
             cJSON_IsNumber(tasks) ? tasks->valueint : 0, d, verdict);
   }
}

cJSON *marshal_learning_resolve(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("learning.resolve");
   const char *budget = cli_args_get(&opts, "budget");
   if (budget)
      cJSON_AddNumberToObject(req, "budget", atoi(budget));
   return req;
}

void pt_print_learning_resolve(const char *method, cJSON *resp)
{
   (void)method;
   if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "no_probe")))
   {
      printf("No evidence probe is installed, so nothing was closed.\n"
             "Closing gaps without a way to check them would empty the backlog by assertion.\n");
      return;
   }
   printf("resolved %d of %d considered (budget %d)\n", json_int(resp, "resolved", 0),
          json_int(resp, "considered", 0), json_int(resp, "budget", 0));
   printf("  %d still open, %d undecided, %d skipped as needing a judgement\n",
          json_int(resp, "still_open", 0), json_int(resp, "unknown", 0),
          json_int(resp, "skipped", 0));
}

cJSON *marshal_learning_fate(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("learning.fate");
   if (opts.pos_count > 0)
      cJSON_AddNumberToObject(req, "id", atoi(opts.positional[0]));
   if (opts.pos_count > 1)
      cJSON_AddStringToObject(req, "fate", opts.positional[1]);
   const char *reason = cli_args_get(&opts, "reason");
   if (reason)
      cJSON_AddStringToObject(req, "reason", reason);
   return req;
}

void pt_print_learning_fate(const char *method, cJSON *resp)
{
   (void)method;
   int regret = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "counts_as_regret"));
   printf("proposal %d recorded as %s (%s)\n", json_int(resp, "id", 0), json_str(resp, "fate"),
          regret ? "counts against the detector that raised it" : "no regret");
}

static void print_eval_run(cJSON *resp)
{
   cJSON *rows = cJSON_GetObjectItemCaseSensitive(resp, "results");
   printf("%-30s %-12s %-12s %-6s %-6s %-8s %-10s\n", "Task", "Agent", "Ablation", "Pass", "Turns",
          "ToolOK", "Latency");
   if (cJSON_IsArray(rows))
   {
      cJSON *row;
      cJSON_ArrayForEach(row, rows)
      {
         double tool_ok =
             cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(row, "tool_call_success_rate"));
         printf("%-30s %-12s %-12s %-6s %-6d %-7.2f%% %-10dms\n", json_str(row, "task_name"),
                json_str(row, "agent_name"), json_str(row, "ablation"),
                json_int(row, "success", 0) ? "PASS" : "FAIL", json_int(row, "turns", 0),
                tool_ok * 100.0, json_int(row, "latency_ms", 0));
      }
   }
   printf("\n%d/%d passed.\n", json_int(resp, "passes", 0), json_int(resp, "total", 0));
}

static void print_eval_results(cJSON *resp)
{
   cJSON *rows = cJSON_GetObjectItemCaseSensitive(resp, "results");
   if (!cJSON_IsArray(rows) || cJSON_GetArraySize(rows) == 0)
   {
      printf("No eval results.\n");
      return;
   }
   printf("%-15s %-25s %-12s %-12s %-6s %-6s %-6s %-10s %s\n", "Suite", "Task", "Agent", "Ablation",
          "Pass", "Turns", "Tools", "Latency", "Time");
   cJSON *row;
   cJSON_ArrayForEach(row, rows)
   {
      printf("%-15s %-25s %-12s %-12s %-6s %-6d %-6d %-10dms %s\n", json_str(row, "suite"),
             json_str(row, "task_name"), json_str(row, "agent_name"), json_str(row, "ablation"),
             json_int(row, "success", 0) ? "PASS" : "FAIL", json_int(row, "turns", 0),
             json_int(row, "tool_calls", 0), json_int(row, "latency_ms", 0),
             json_str(row, "created_at"));
   }
}

void pt_print_eval_run(const char *method, cJSON *resp)
{
   print_eval_run(resp);
}
void pt_print_eval_results(const char *method, cJSON *resp)
{
   print_eval_results(resp);
}
void pt_print_eval_candidates(const char *method, cJSON *resp)
{
   (void)method;
   cJSON *gate = cJSON_GetObjectItemCaseSensitive(resp, "gate");
   if (gate)
   {
      const char *state = json_str(gate, "state");
      cJSON *total = cJSON_GetObjectItemCaseSensitive(gate, "committed_total");
      cJSON *ratio = cJSON_GetObjectItemCaseSensitive(gate, "exogenous_ratio");
      printf("admission gate: %s", (state && state[0]) ? state : "unknown");
      if (cJSON_IsNumber(total) && total->valuedouble > 0 && cJSON_IsNumber(ratio))
         printf(" (%.0f%% of %.0f committed proposals exogenous)", ratio->valuedouble * 100.0,
                total->valuedouble);
      else if (state && strcmp(state, "unavailable") == 0)
         printf(" (the knowledge service did not answer, so this is not a measurement)");
      else
         printf(" (no settled proposals yet)");
      printf("\n\n");
   }

   cJSON *arr = cJSON_GetObjectItemCaseSensitive(resp, "candidates");
   if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) == 0)
   {
      printf("No regression candidates.\n");
      return;
   }
   printf("%-6s %-10s %-28s %5s %5s %s\n", "ID", "STATE", "TASK", "SEEN", "SESS", "ORIGIN");
   cJSON *it = NULL;
   cJSON_ArrayForEach(it, arr)
   {
      cJSON *id = cJSON_GetObjectItemCaseSensitive(it, "id");
      cJSON *occ = cJSON_GetObjectItemCaseSensitive(it, "occurrences");
      cJSON *sess = cJSON_GetObjectItemCaseSensitive(it, "distinct_sessions");
      printf("%-6d %-10s %-28s %5d %5d %s\n", cJSON_IsNumber(id) ? id->valueint : 0,
             json_str(it, "state"), json_str(it, "task_name"),
             cJSON_IsNumber(occ) ? occ->valueint : 0, cJSON_IsNumber(sess) ? sess->valueint : 0,
             json_str(it, "origin_ref"));
   }
}

void pt_print_eval_candidates_update(const char *method, cJSON *resp)
{
   (void)method;
   const char *op = json_str(resp, "op");
   static const char *const counters[] = {"observed", "admitted", "retired", "rejected", NULL};
   for (int i = 0; counters[i]; i++)
   {
      cJSON *n = cJSON_GetObjectItemCaseSensitive(resp, counters[i]);
      if (cJSON_IsNumber(n))
         printf("%s: %d %s\n", (op && op[0]) ? op : "done", n->valueint, counters[i]);
   }
   cJSON *jobs = cJSON_GetObjectItemCaseSensitive(resp, "jobs_seen");
   if (cJSON_IsNumber(jobs))
   {
      cJSON *sig = cJSON_GetObjectItemCaseSensitive(resp, "signals_seen");
      cJSON *bad = cJSON_GetObjectItemCaseSensitive(resp, "rejected_text");
      printf("  scanned %d failed job(s), %d correction signal(s); %d refused for unsafe text\n",
             jobs->valueint, cJSON_IsNumber(sig) ? sig->valueint : 0,
             cJSON_IsNumber(bad) ? bad->valueint : 0);
   }
   const char *dir = json_str(resp, "suite_dir");
   if (dir && dir[0])
      printf("  suite: %s\n", dir);
}

static int (*delegate_source_publish)(void);

void cli_v1_set_delegate_source_publisher(int (*publish)(void))
{
   delegate_source_publish = publish;
}

/* A delegate runs on the server; publish this checkout first so the server can
 * rebuild it (cli_workspace_publish_delegate_source). A failure is reported
 * there and the request still goes out: the server's refusal names the cause. */
void cli_v1_publish_delegate_source_for(const char *method)
{
   if (delegate_source_publish && method && cli_v1_remote_endpoint_is_network() &&
       (strcmp(method, "delegate") == 0 || strcmp(method, "delegate.launch") == 0))
      (void)delegate_source_publish();
}

int git_cli_is_help_word(const char *w)
{
   return w && (strcmp(w, "help") == 0 || strcmp(w, "--help") == 0 || strcmp(w, "-h") == 0);
}

int git_cli_response_is_failure(cJSON *resp)
{
   if (!resp)
      return 0;
   if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "isError")))
      return 1;
   cJSON *content = cJSON_GetObjectItemCaseSensitive(resp, "content");
   if (!cJSON_IsArray(content))
      return 0;
   cJSON *item;
   cJSON_ArrayForEach(item, content)
   {
      cJSON *type = cJSON_GetObjectItemCaseSensitive(item, "type");
      cJSON *text = cJSON_GetObjectItemCaseSensitive(item, "text");
      if (cJSON_IsString(type) && strcmp(type->valuestring, "text") == 0 && cJSON_IsString(text) &&
          strncmp(text->valuestring, "error:", 6) == 0)
         return 1;
   }
   return 0;
}

static void manifest_cache_path(char *out, size_t cap, const char *endpoint)
{
#if defined(_WIN32) || defined(_WIN64)
   (void)endpoint;
   if (out && cap)
      out[0] = '\0';
#else
   const char *home = aimee_home();
   if (!home || !home[0])
   {
      out[0] = '\0';
      return;
   }
   uint64_t h = 1469598103934665603ULL;
   for (const char *q = endpoint ? endpoint : ""; *q; q++)
   {
      h ^= (unsigned char)*q;
      h *= 1099511628211ULL;
   }
   if ((size_t)snprintf(out, cap, "%s/cli-manifest-%016llx.json", home, (unsigned long long)h) >=
       cap)
      out[0] = '\0';
#endif
}

void cli_v1_manifest_cache_store(const char *endpoint, const cJSON *doc)
{
   char path[1024];
   manifest_cache_path(path, sizeof(path), endpoint);
   if (!path[0] || !doc)
      return;
   char *text = cJSON_PrintUnformatted(doc);
   if (!text)
      return;
   FILE *f = fopen(path, "w");
   if (f)
   {
      fputs(text, f);
      fclose(f);
#if !defined(_WIN32) && !defined(_WIN64)
      (void)chmod(path, 0600);
#endif
   }
   free(text);
}

cJSON *cli_v1_manifest_cache_load(const char *endpoint, int max_age_secs)
{
   char path[1024];
   manifest_cache_path(path, sizeof(path), endpoint);
   if (!path[0])
      return NULL;
#if !defined(_WIN32) && !defined(_WIN64)
   if (max_age_secs > 0)
   {
      struct stat st;
      time_t now = time(NULL);
      if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || now < st.st_mtime ||
          (now - st.st_mtime) > (time_t)max_age_secs)
         return NULL;
   }
#else
   if (max_age_secs > 0)
      return NULL;
#endif
   FILE *f = fopen(path, "r");
   if (!f)
      return NULL;
   char *buf = NULL;
   size_t len = 0, cap = 0;
   for (;;)
   {
      if (len + 4096 + 1 > cap)
      {
         size_t grown = cap ? cap * 2 : 8192;
         char *nb = realloc(buf, grown);
         if (!nb)
         {
            free(buf);
            fclose(f);
            return NULL;
         }
         buf = nb;
         cap = grown;
      }
      size_t got = fread(buf + len, 1, 4096, f);
      len += got;
      if (got < 4096)
         break;
      if (len > (1u << 20))
      {
         free(buf);
         fclose(f);
         return NULL;
      }
   }
   fclose(f);
   if (!buf)
      return NULL;
   buf[len] = '\0';
   cJSON *doc = cJSON_Parse(buf);
   free(buf);
   if (max_age_secs > 0 && doc)
   {
      cJSON *ver = cJSON_GetObjectItemCaseSensitive(doc, "manifest_version");
      if (!cJSON_IsNumber(ver) || (int)ver->valuedouble != 1)
      {
         cJSON_Delete(doc);
         return NULL;
      }
   }
   return doc;
}
