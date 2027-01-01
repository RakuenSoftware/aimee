/* ===================================================================
 * /v1 thin-client routing: route CLI subcommands through the server's native /v1 HTTP endpoints.
 * Unported commands fail in cli_main before reaching the server.
 * =================================================================== */
#include "cli_argspec.h"
#include "cli_v1_routes_internal.h"
#include "platform_path.h"
#include "../lib/hex_codec.h"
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

static cJSON *marshal_agent_episodes(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);

   cJSON *req = marshal_no_args("model.episodes");

   const char *agent = opts.pos_count > 0 ? opts.positional[0] : cli_args_get(&opts, "agent");
   if (agent && agent[0])
      cJSON_AddStringToObject(req, "agent", agent);

   return req;
}

static char *cli_read_file_limited(const char *path, size_t limit, char *err, size_t err_len)
{
   FILE *f = fopen(path, "rb");
   if (!f)
   {
      snprintf(err, err_len, "cannot open %s", path ? path : "(null)");
      return NULL;
   }
   if (fseek(f, 0, SEEK_END) != 0)
   {
      fclose(f);
      snprintf(err, err_len, "cannot seek %s", path);
      return NULL;
   }
   long sz = ftell(f);
   if (sz <= 0 || (size_t)sz > limit)
   {
      fclose(f);
      snprintf(err, err_len, "plan file is empty or too large");
      return NULL;
   }
   rewind(f);
   char *buf = malloc((size_t)sz + 1);
   if (!buf)
   {
      fclose(f);
      snprintf(err, err_len, "out of memory reading plan");
      return NULL;
   }
   size_t n = fread(buf, 1, (size_t)sz, f);
   if (n != (size_t)sz && ferror(f))
   {
      fclose(f);
      free(buf);
      snprintf(err, err_len, "failed reading plan file");
      return NULL;
   }
   fclose(f);
   buf[n] = '\0';
   return buf;
}

static cJSON *marshal_skill_request(const char *method, int argc, char **argv)
{
   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "method", method);
   cJSON_AddNumberToObject(req, "protocol_version", V1_PROTOCOL_VERSION);
   char cwd[4096];
   if (getcwd(cwd, sizeof(cwd)))
      cJSON_AddStringToObject(req, "cwd", cwd);

   if (strcmp(method, "skill.list") == 0)
      return req;

   if (strcmp(method, "skill.lint") == 0)
   {
      if (argc >= 1 && strcmp(argv[0], "--all") == 0)
         cJSON_AddBoolToObject(req, "all", 1);
      else if (argc >= 1)
         cJSON_AddStringToObject(req, "name", argv[0]);
      return req;
   }

   if (strcmp(method, "skill.eval") == 0)
   {
      if (argc >= 1)
         cJSON_AddStringToObject(req, "name", argv[0]);
      return req;
   }

   if (strcmp(method, "skill.eval_exec") == 0)
   {
      const char *name = NULL;
      for (int i = 0; i < argc; i++)
      {
         if (strcmp(argv[i], "--agent") == 0 && i + 1 < argc)
            cJSON_AddStringToObject(req, "agent", argv[++i]);
         else if (strcmp(argv[i], "--repeats") == 0 && i + 1 < argc)
            cJSON_AddNumberToObject(req, "repeats", atoi(argv[++i]));
         else if (strcmp(argv[i], "--max-tokens") == 0 && i + 1 < argc)
            cJSON_AddNumberToObject(req, "max_tokens", atoi(argv[++i]));
         else if (strcmp(argv[i], "--min-delta") == 0 && i + 1 < argc)
            cJSON_AddNumberToObject(req, "minimum_delta", strtod(argv[++i], NULL));
         else if (strcmp(argv[i], "--max-case-cost") == 0 && i + 1 < argc)
            cJSON_AddNumberToObject(req, "max_case_cost", strtod(argv[++i], NULL));
         else if (strcmp(argv[i], "--max-cost") == 0 && i + 1 < argc)
            cJSON_AddNumberToObject(req, "max_total_cost", strtod(argv[++i], NULL));
         else if (!name && argv[i][0] != '-')
            name = argv[i];
      }
      if (name)
         cJSON_AddStringToObject(req, "name", name);
      return req;
   }

   if (strcmp(method, "skill.lifecycle") == 0)
   {
      for (int i = 0; i < argc; i++)
      {
         if (strcmp(argv[i], "--stale-days") == 0 && i + 1 < argc)
            cJSON_AddNumberToObject(req, "stale_after_days", atoi(argv[++i]));
         else if (strcmp(argv[i], "--archive-days") == 0 && i + 1 < argc)
            cJSON_AddNumberToObject(req, "archive_after_days", atoi(argv[++i]));
      }
      return req;
   }

   if (strcmp(method, "skill.autostub") == 0)
   {
      for (int i = 0; i < argc; i++)
      {
         if (strcmp(argv[i], "--force") == 0)
            cJSON_AddBoolToObject(req, "force", 1);
         else if (strcmp(argv[i], "--snapshot") == 0 && i + 1 < argc)
            cJSON_AddStringToObject(req, "snapshot_path", argv[++i]);
      }
      return req;
   }

   if (argc < 1)
      return req;
   cJSON_AddStringToObject(req, "name", argv[0]);

   if (strcmp(method, "skill.show") == 0)
   {
      if (argc == 3 && strcmp(argv[1], "--file") == 0)
         cJSON_AddStringToObject(req, "file_path", argv[2]);
      return req;
   }

   if (strcmp(method, "skill.create") == 0 || strcmp(method, "skill.edit") == 0)
   {
      if (argc >= 2)
      {
         char err[256] = "";
         char *content = cli_read_file_limited(argv[1], 100 * 1024, err, sizeof(err));
         if (content)
         {
            cJSON_AddStringToObject(req, "content", content);
            free(content);
         }
      }
      return req;
   }

   if (strcmp(method, "skill.patch") == 0)
   {
      if (argc >= 3)
      {
         cJSON_AddStringToObject(req, "old_string", argv[1]);
         cJSON_AddStringToObject(req, "new_string", argv[2]);
      }
      if (argc > 3 && strcmp(argv[3], "--all") == 0)
         cJSON_AddBoolToObject(req, "replace_all", 1);
      return req;
   }

   if (strcmp(method, "skill.archive") == 0)
   {
      if (argc > 2 && strcmp(argv[1], "--absorbed-into") == 0)
         cJSON_AddStringToObject(req, "absorbed_into", argv[2]);
      return req;
   }

   if (strcmp(method, "skill.pin") == 0 || strcmp(method, "skill.unpin") == 0)
      cJSON_AddBoolToObject(req, "pinned", strcmp(method, "skill.pin") == 0);

   return req;
}

static cJSON *marshal_delegate_launch(int argc, char **argv)
{
   static const char *bool_flags[] = {"json", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);

   const char *path = opts.pos_count > 0 ? opts.positional[0] : NULL;
   if (!path || !path[0])
   {
      fprintf(stderr, "aimee: usage: aimee delegate launch <plan.json> [--parallel N]\n");
      return NULL;
   }

   char err[256] = "";
   char *text = cli_read_file_limited(path, 2 * 1024 * 1024, err, sizeof(err));
   if (!text)
   {
      fprintf(stderr, "aimee: delegate launch failed: %s\n", err[0] ? err : "cannot read plan");
      return NULL;
   }
   cJSON *plan = cJSON_Parse(text);
   free(text);
   if (!cJSON_IsObject(plan))
   {
      cJSON_Delete(plan);
      fprintf(stderr, "aimee: delegate launch failed: invalid plan JSON\n");
      return NULL;
   }

   cJSON *req = marshal_no_args("delegate.launch");
   cJSON_AddStringToObject(req, "plan_path", path);
   cJSON_AddItemToObject(req, "plan", plan);

   int parallel = cli_args_get_int(&opts, "parallel", 3);
   if (parallel > 0)
      cJSON_AddNumberToObject(req, "parallel", parallel);

   /* Anchor the coord launch worktree. handle_delegate_launch reads "cwd" as the
    * git-root anchor (resolution order: caller-supplied cwd first), under which it
    * creates the .aimee/worktrees/<id> the delegates write into. --workdir lets a
    * caller target a repo the SERVER can see (e.g. a benchmark checkout on the
    * remote host) instead of the client's own cwd; default to getcwd() so ordinary
    * local use is unchanged. */
   const char *workdir = cli_args_get(&opts, "workdir");
   char cwd_buf[4096];
   if (workdir && workdir[0])
      cJSON_AddStringToObject(req, "cwd", workdir);
   else if (getcwd(cwd_buf, sizeof(cwd_buf)))
      cJSON_AddStringToObject(req, "cwd", cwd_buf);
   return req;
}

static cJSON *marshal_trigger_list(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);

   cJSON *req = marshal_no_args("trigger.list");
   const char *status = cli_args_get(&opts, "status");
   if (status && status[0])
      cJSON_AddStringToObject(req, "status", status);
   return req;
}

static cJSON *marshal_trigger_id(const char *method, int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);

   const char *id = opts.pos_count > 0 ? opts.positional[0] : cli_args_get(&opts, "id");
   if (!id || !id[0])
   {
      fprintf(stderr, "aimee: usage: aimee trigger %s <id>\n",
              strcmp(method, "trigger.status") == 0 ? "status" : "cancel");
      return NULL;
   }

   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "method", method);
   cJSON_AddNumberToObject(req, "protocol_version", V1_PROTOCOL_VERSION);
   cJSON_AddStringToObject(req, "id", id);
   return req;
}

static cJSON *marshal_trigger_fire(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);

   const char *source = cli_args_get(&opts, "source");
   const char *task = cli_args_get(&opts, "task");
   const char *proposal = cli_args_get(&opts, "proposal");

   /* Proposals one-at-a-time fire: `--source proposals --proposal <name> --workspace <ws>`
    * files exactly that pending proposal through the WFE pipeline (no --task needed). */
   int is_proposal_fire = source && strcmp(source, "proposals") == 0 && proposal && proposal[0];

   if (!source || !source[0] || (!is_proposal_fire && (!task || !task[0])))
   {
      fprintf(stderr,
              "aimee: usage:\n"
              "  aimee trigger fire --source <source> --task <task> [--event <e>] "
              "[--workspace <ws>] [--token <t>]\n"
              "  aimee trigger fire --source proposals --proposal <name> --workspace <ws> "
              "[--pipeline <wf>] [--ref <ref>] [--mode <m>] [--event <dir>] [--token <t>]\n");
      return NULL;
   }

   cJSON *req = marshal_no_args("trigger.fire");
   cJSON_AddStringToObject(req, "source", source);
   if (task && task[0])
      cJSON_AddStringToObject(req, "task", task);

   const char *v;
   if ((v = cli_args_get(&opts, "proposal")) && v[0])
      cJSON_AddStringToObject(req, "proposal", v);
   if ((v = cli_args_get(&opts, "pipeline")) && v[0])
      cJSON_AddStringToObject(req, "pipeline", v);
   if ((v = cli_args_get(&opts, "ref")) && v[0])
      cJSON_AddStringToObject(req, "ref", v);
   if ((v = cli_args_get(&opts, "mode")) && v[0])
      cJSON_AddStringToObject(req, "mode", v);
   if ((v = cli_args_get(&opts, "event")) && v[0])
      cJSON_AddStringToObject(req, "event", v);
   if ((v = cli_args_get(&opts, "workspace")) && v[0])
      cJSON_AddStringToObject(req, "workspace", v);
   if ((v = cli_args_get(&opts, "token")) && v[0])
      cJSON_AddStringToObject(req, "auth_token", v);
   if ((v = cli_args_get(&opts, "metadata")) && v[0])
      cJSON_AddStringToObject(req, "metadata", v);
   return req;
}

static cJSON *marshal_cron_id(const char *method, int argc, char **argv)
{
   static const char *bools[] = {"all", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bools, &opts);

   const char *id = opts.pos_count > 0 ? opts.positional[0] : cli_args_get(&opts, "id");
   int all = (strcmp(method, "cron.enable") == 0 || strcmp(method, "cron.disable") == 0) &&
             cli_args_get(&opts, "all") != NULL;
   if (!id || !id[0])
   {
      if (all)
      {
         cJSON *req = cJSON_CreateObject();
         cJSON_AddStringToObject(req, "method", method);
         cJSON_AddNumberToObject(req, "protocol_version", V1_PROTOCOL_VERSION);
         cJSON_AddBoolToObject(req, "all", 1);
         return req;
      }
      const char *sub = "show";
      if (strcmp(method, "cron.history") == 0)
         sub = "history";
      else if (strcmp(method, "cron.run") == 0)
         sub = "run";
      else if (strcmp(method, "cron.enable") == 0)
         sub = "enable";
      else if (strcmp(method, "cron.disable") == 0)
         sub = "disable";
      fprintf(stderr, "aimee: usage: aimee cron %s <id>\n", sub);
      return NULL;
   }

   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "method", method);
   cJSON_AddNumberToObject(req, "protocol_version", V1_PROTOCOL_VERSION);
   cJSON_AddStringToObject(req, "job_id", id);
   if (strcmp(method, "cron.history") == 0)
      cJSON_AddNumberToObject(req, "limit", cli_args_get_int(&opts, "limit", 20));
   return req;
}

static cJSON *marshal_cron_add(int argc, char **argv)
{
   static const char *bools[] = {"only-if-changed", "first-run-silent", "pre-wake-gate", "disabled",
                                 NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bools, &opts);

   const char *id = opts.pos_count > 0 ? opts.positional[0] : cli_args_get(&opts, "id");
   const char *schedule = cli_args_get(&opts, "schedule");
   if (!id || !id[0] || !schedule || !schedule[0])
   {
      fprintf(stderr, "aimee: usage: aimee cron add <id> --schedule S [--mode llm|script|hybrid] "
                      "[--script CMD] [--prompt TEXT]\n");
      return NULL;
   }

   cJSON *req = marshal_no_args("cron.add");
   cJSON_AddStringToObject(req, "job_id", id);
   cJSON_AddStringToObject(req, "schedule", schedule);

   const char *v;
   if ((v = cli_args_get(&opts, "mode")) && v[0])
      cJSON_AddStringToObject(req, "mode", v);
   if ((v = cli_args_get(&opts, "script")) && v[0])
      cJSON_AddStringToObject(req, "script", v);
   if ((v = cli_args_get(&opts, "prompt")) && v[0])
      cJSON_AddStringToObject(req, "prompt", v);
   if ((v = cli_args_get(&opts, "workdir")) && v[0])
      cJSON_AddStringToObject(req, "workdir", v);
   if ((v = cli_args_get(&opts, "target")) && v[0])
      cJSON_AddStringToObject(req, "deliver_target", v);
   if ((v = cli_args_get(&opts, "context-from")) && v[0])
      cJSON_AddStringToObject(req, "context_from", v);
   if ((v = cli_args_get(&opts, "when-context-contains")) && v[0])
      cJSON_AddStringToObject(req, "when_context_contains", v);
   if (cli_args_get(&opts, "only-if-changed"))
      cJSON_AddBoolToObject(req, "deliver_only_if_changed", 1);
   if (cli_args_get(&opts, "first-run-silent"))
      cJSON_AddBoolToObject(req, "deliver_first_run_silent", 1);
   if (cli_args_get(&opts, "pre-wake-gate"))
      cJSON_AddBoolToObject(req, "pre_wake_gate", 1);
   if (cli_args_get(&opts, "disabled"))
      cJSON_AddBoolToObject(req, "enabled", 0);

   cJSON *skills = cJSON_CreateArray();
   for (int i = 0; i < opts.flag_count; i++)
   {
      const char *raw = opts.flags[i].raw;
      const char *eq = strchr(raw, '=');
      size_t rlen = eq ? (size_t)(eq - raw) : strlen(raw);
      if (rlen == strlen("skill") && memcmp(raw, "skill", rlen) == 0 && opts.flags[i].value &&
          opts.flags[i].value[0])
         cJSON_AddItemToArray(skills, cJSON_CreateString(opts.flags[i].value));
   }
   if (cJSON_GetArraySize(skills) > 0)
      cJSON_AddItemToObject(req, "skills", skills);
   else
      cJSON_Delete(skills);
   return req;
}

cJSON *marshal_agent_args(const char *method, int argc, char **argv)
{
   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "method", method);
   cJSON_AddNumberToObject(req, "protocol_version", V1_PROTOCOL_VERSION);
   cJSON *args = cJSON_CreateArray();
   for (int i = 0; i < argc; i++)
      cJSON_AddItemToArray(args, cJSON_CreateString(argv[i]));
   cJSON_AddItemToObject(req, "args", args);
   return req;
}

/* `aimee workspace mirror-sync <root>`: ship the client's full working-tree patch
 * (see mirror_compute_diff) to the server, which stores it for the mirror
 * workspace's next reconstruct (workspace-resource-plane §3). A clean tree ships
 * an empty diff (the reconstruct is then a clean checkout at head). */
static cJSON *marshal_workspace_mirror_sync(int argc, char **argv)
{
   if (argc < 1 || !argv[0][0])
   {
      fprintf(stderr, "usage: aimee workspace mirror-sync <root>\n");
      return NULL;
   }
   const char *root = argv[0];
   /* The patch and the commit it applies to are one fact, so both are sent. The
    * base is the newest ancestor of HEAD that a remote has: unpushed commits
    * cannot be fetched server-side, so they travel inside the patch instead. */
   char base[64] = "";
   if (workspace_client_mirror_base(root, base, sizeof(base)) != 0)
   {
      fprintf(stderr,
              "aimee: %s has no commit that exists on a remote, so the server has nothing to "
              "reconstruct from. Push a commit (even an old one) and retry.\n",
              root);
      return NULL;
   }
   char *patch = workspace_client_diff_compute(root, base);
   if (!patch)
      fprintf(stderr,
              "warning: could not compute a diff for %s against %.10s; shipping an empty diff\n",
              root, base);

   cJSON *req = marshal_no_args("workspace.mirror-sync");
   cJSON *args = cJSON_CreateArray();
   cJSON_AddItemToArray(args, cJSON_CreateString(root));
   cJSON_AddItemToObject(req, "args", args);
   cJSON_AddStringToObject(req, "head", base);
   cJSON_AddStringToObject(req, "diff", patch ? patch : "");
   char *line = NULL;
   const char *br[] = {"git", "-C", root, "symbolic-ref", "--quiet", "--short", "HEAD", NULL};
   if (safe_exec_capture(br, &line, 512) == 0 && line)
   {
      line[strcspn(line, "\r\n")] = '\0';
      cJSON_AddStringToObject(req, "branch", line);
   }
   free(line);
   line = NULL;
   const char *up[] = {
       "git", "-C", root, "rev-parse", "--abbrev-ref", "--symbolic-full-name", "@{upstream}", NULL};
   if (safe_exec_capture(up, &line, 512) == 0 && line)
   {
      line[strcspn(line, "\r\n")] = '\0';
      cJSON_AddStringToObject(req, "upstream", line);
   }
   free(line);
   free(patch);
   return req;
}

static void add_verify_arg(cJSON *args, const char *name, const char *val)
{
   if (!name || !name[0] || !val)
      return;
   if (strcmp(name, "repo") == 0)
      name = "path";
   if (strcmp(name, "path") == 0 || strcmp(name, "cwd") == 0)
      cJSON_AddStringToObject(args, name, val);
   else if (strcmp(val, "true") == 0)
      cJSON_AddBoolToObject(args, name, 1);
   else if (strcmp(val, "false") == 0)
      cJSON_AddBoolToObject(args, name, 0);
   else
   {
      char *end = NULL;
      long long n = strtoll(val, &end, 10);
      if (val[0] && end && *end == '\0')
         cJSON_AddNumberToObject(args, name, (double)n);
      else
         cJSON_AddStringToObject(args, name, val);
   }
}

/* Every git subcommand except verify, from the CLI.
 *
 * The shape is uniform on purpose — `aimee git <command> [primary] [key=value]`,
 * the same form `aimee git verify action=... key=value` already taught — so there
 * is ONE parser here rather than a hand-written flag grammar per subcommand. The
 * only per-command knowledge is what a bare first (and sometimes second) word
 * means, which is the table below; everything else is key=value and is typed the
 * same way verify's arguments are.
 *
 * `aimee git merge origin/testing`, `aimee git sync`, `aimee git rebase continue`,
 * `aimee git add -A`, `aimee git pr create title="..."`. */
static const struct
{
   const char *sub;    /* CLI subcommand (dashes allowed) */
   const char *tool;   /* MCP tool it dispatches to */
   const char *first;  /* what a bare first word means, NULL if none */
   const char *second; /* what a bare second word means, NULL if none */
   int rest_files;     /* remaining bare words accumulate into `files` */
   const char *usage;  /* printed for a bare call when the first word is required */
} GIT_CLI[] = {
    {"status", "git_status", NULL, NULL, 0, NULL},
    {"commit", "git_commit", "message", NULL, 1, "usage: aimee git commit <message> [files...]\n"},
    {"push", "git_push", NULL, NULL, 0, NULL},
    {"pull", "git_pull", NULL, NULL, 0, NULL},
    {"fetch", "git_fetch", "remote", NULL, 0, NULL},
    {"branch", "git_branch", "action", "name", 0,
     "usage: aimee git branch <list|create|switch|claim|delete|orphan> [name] [key=value ...]\n"},
    {"log", "git_log", NULL, NULL, 0, NULL},
    {"diff", "git_diff_summary", "ref", NULL, 1, NULL},
    {"diff_summary", "git_diff_summary", "ref", NULL, 1, NULL},
    {"pr", "git_pr", "action", NULL, 0,
     "usage: aimee git pr <action> [key=value ...]; actions and keys: aimee get-help git\n"},
    {"actions", "git_actions", "action", NULL, 0,
     "usage: aimee git actions <runs|jobs|logs|rerun|dispatch> [repo=owner/repo|url=...] "
     "[run_id=N] [job_id=N]\n"},
    {"issue", "git_issue", "action", NULL, 0, NULL},
    {"clone", "git_clone", "url", "path", 0, "usage: aimee git clone <url> [path]\n"},
    {"stash", "git_stash", "action", NULL, 0, NULL},
    {"tag", "git_tag", "action", "name", 0, NULL},
    {"reset", "git_reset", "ref", "mode", 0, NULL},
    {"restore", "git_restore", NULL, NULL, 1, NULL},
    {"add", "git_add", NULL, NULL, 1, NULL},
    {"merge", "git_merge", "ref", NULL, 0, NULL},
    {"rebase", "git_rebase", "base", NULL, 0, NULL},
    {"sync", "git_sync", "base", NULL, 0, NULL},
    {"cherry-pick", "git_cherry_pick", "ref", NULL, 0, NULL},
    {"cherry_pick", "git_cherry_pick", "ref", NULL, 0, NULL},
    {"revert", "git_revert", "ref", NULL, 0, NULL},
    {"switch", "git_switch", "ref", NULL, 0, "usage: aimee git switch <ref> [path=DIR]\n"},
    {"checkout", "git_checkout", NULL, NULL, 1, NULL},
    {NULL, NULL, NULL, NULL, 0, NULL},
};

/* Bare words that mean an action rather than a ref, for the operations that can
 * stop mid-flight. Spelled with or without dashes. */
static int git_cli_is_resume_word(const char *w)
{
   while (*w == '-')
      w++;
   return strcmp(w, "continue") == 0 || strcmp(w, "abort") == 0 || strcmp(w, "skip") == 0;
}

/* Short flags worth keeping, because typing them is reflex. Everything else is
 * key=value, which needs no aliasing. */
static int git_cli_flag_alias(const char *arg, cJSON *args)
{
   static const struct
   {
      const char *flag;
      const char *key;
      int value;
   } aliases[] = {
       {"-A", "all", 1},
       {"--all", "all", 1},
       {"-f", "force", 1},
       {"--force", "force", 1},
       {"--rebase", "rebase", 1},
       {"--prune", "prune", 1},
       {"--auto", "auto", 1},
       {"--staged", "staged", 1},
       {"--keep-conflicts", "abort_on_conflict", 0},
       {NULL, NULL, 0},
   };
   for (int i = 0; aliases[i].flag; i++)
      if (strcmp(arg, aliases[i].flag) == 0)
      {
         cJSON_AddBoolToObject(args, aliases[i].key, aliases[i].value);
         return 1;
      }
   if (strcmp(arg, "--merge") == 0)
   {
      cJSON_AddStringToObject(args, "mode", "merge");
      return 1;
   }
   return 0;
}

static cJSON *marshal_git_cli(int argc, char **argv)
{
   if (argc < 1 || !argv[0] || !argv[0][0] ||
       (git_cli_is_help_word(argv[0]) && (argc < 2 || !argv[1] || !argv[1][0])))
   {
      fprintf(stderr, "usage: aimee git <command> [primary] [key=value ...]\n"
                      "  status commit push pull fetch branch log diff pr issue clone stash\n"
                      "  tag reset restore verify add merge rebase sync cherry-pick revert\n"
                      "  switch checkout\n");
      return NULL;
   }

   int want_help = git_cli_is_help_word(argv[0]);
   const char *sub = want_help ? argv[1] : argv[0];
   int row = -1;
   for (int i = 0; GIT_CLI[i].sub; i++)
      if (strcmp(sub, GIT_CLI[i].sub) == 0)
      {
         row = i;
         break;
      }
   if (row < 0)
   {
      fprintf(stderr,
              "aimee: '%s' is not a git command. Try: status commit push pull fetch "
              "branch log diff pr issue clone stash tag reset restore verify add merge "
              "rebase sync cherry-pick revert switch checkout\n",
              sub);
      return NULL;
   }
   if (want_help || (argc >= 2 && git_cli_is_help_word(argv[1])))
   {
      if (GIT_CLI[row].usage)
         fputs(GIT_CLI[row].usage, stderr);
      else
         fprintf(stderr, "usage: aimee git %s [key=value ...] (schema: aimee get-help git)\n", sub);
      return NULL;
   }
   if (argc == 1 && GIT_CLI[row].usage)
   {
      fputs(GIT_CLI[row].usage, stderr);
      return NULL;
   }

   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "method", "mcp.call");
   cJSON_AddStringToObject(req, "tool", GIT_CLI[row].tool);
   const char *sid = getenv("AIMEE_SESSION_ID");
   if (!sid || !sid[0])
      sid = getenv("CLAUDE_SESSION_ID");
   if (sid && sid[0])
      cJSON_AddStringToObject(req, "session_id", sid);

   cJSON *args = cJSON_CreateObject();
   cJSON *files = NULL;
   int bare = 0;

   for (int i = 1; i < argc; i++)
   {
      char *arg = argv[i];

      if (git_cli_flag_alias(arg, args))
         continue;

      /* key=value / --key=value, typed exactly as verify types its arguments. */
      char *raw = arg;
      if (strncmp(raw, "--", 2) == 0)
         raw += 2;
      char *eq = strchr(raw, '=');
      if (eq)
      {
         *eq = '\0';
         add_verify_arg(args, raw, eq + 1);
         *eq = '=';
         continue;
      }

      if (arg[0] == '-')
      {
         /* A bare --flag is a boolean, which is how every boolean in the git
          * schema reads anyway. */
         cJSON_AddBoolToObject(args, raw, 1);
         continue;
      }

      /* continue/abort/skip is an action wherever an operation can stop. */
      if (git_cli_is_resume_word(arg) && !cJSON_GetObjectItemCaseSensitive(args, "action"))
      {
         cJSON_AddStringToObject(args, "action", arg);
         continue;
      }

      bare++;
      const char *key = (bare == 1) ? GIT_CLI[row].first : (bare == 2 ? GIT_CLI[row].second : NULL);
      if (key && !cJSON_GetObjectItemCaseSensitive(args, key))
      {
         cJSON_AddStringToObject(args, key, arg);
         continue;
      }
      if (GIT_CLI[row].rest_files)
      {
         if (!files)
            files = cJSON_AddArrayToObject(args, "files");
         cJSON_AddItemToArray(files, cJSON_CreateString(arg));
         continue;
      }
      fprintf(stderr,
              "aimee: `aimee git %s` does not take '%s' as a bare word; pass it as "
              "key=value (see `aimee git %s` with no arguments, or the git tool schema)\n",
              sub, arg, sub);
      cJSON_Delete(args);
      cJSON_Delete(req);
      return NULL;
   }

   /* Which checkout this is, as everywhere else: the caller's directory unless
    * they named one. Added last — cJSON keeps duplicates and readers take the
    * first, so an explicit path= must not be shadowed. */
   if (!(strcmp(sub, "actions") == 0 && (cJSON_GetObjectItemCaseSensitive(args, "repo") ||
                                         cJSON_GetObjectItemCaseSensitive(args, "url"))) &&
       !cJSON_GetObjectItemCaseSensitive(args, "path"))
   {
      char cwd[4096];
      if (getcwd(cwd, sizeof(cwd)))
         cJSON_AddStringToObject(args, "path", cwd);
   }

   cJSON_AddItemToObject(req, "arguments", args);
   return req;
}

static cJSON *marshal_git_verify(int argc, char **argv)
{
   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "method", "mcp.call");
   cJSON_AddStringToObject(req, "tool", "git_verify");
   const char *sid = getenv("AIMEE_SESSION_ID");
   if (!sid || !sid[0])
      sid = getenv("CLAUDE_SESSION_ID");
   if (sid && sid[0])
      cJSON_AddStringToObject(req, "session_id", sid);

   cJSON *args = cJSON_CreateObject();
   cJSON_AddBoolToObject(args, "no_session_redirect", 1);
   /* The cwd default is filled in AFTER the caller's arguments, not before.
    *
    * cJSON permits duplicate keys and cJSON_GetObjectItemCaseSensitive returns
    * the FIRST match, so adding path=<cwd> up here made an explicit
    * `aimee git verify path=<repo>` a second, unreachable entry. The server read
    * the cwd every time and the user's path was silently discarded -- which made
    * the error message's own advice ("pass path=<repo> to target it explicitly")
    * impossible to act on. */

   int has_async = 0;
   for (int i = 0; i < argc; i++)
   {
      if (strcmp(argv[i], "--status") == 0)
      {
         if (i + 1 >= argc)
         {
            cJSON_Delete(req);
            cJSON_Delete(args);
            return NULL;
         }
         cJSON_AddStringToObject(args, "action", "status");
         cJSON_AddNumberToObject(args, "job_id", atoi(argv[++i]));
         continue;
      }
      if (strncmp(argv[i], "--status=", 9) == 0)
      {
         cJSON_AddStringToObject(args, "action", "status");
         cJSON_AddNumberToObject(args, "job_id", atoi(argv[i] + 9));
         continue;
      }

      char *raw = argv[i];
      if (strncmp(raw, "--", 2) == 0)
         raw += 2;

      char *eq = strchr(raw, '=');
      if (!eq)
      {
         cJSON_Delete(req);
         cJSON_Delete(args);
         return NULL;
      }

      *eq = '\0';
      const char *val = eq + 1;
      if (strcmp(raw, "async") == 0)
         has_async = 1;
      add_verify_arg(args, raw, val);
      *eq = '=';
   }

   /* Default the target to the caller's shell directory only when they did not
    * name one. The server prefers a git root over a bare directory, so sending
    * the cwd is a useful default and a poor override. */
   if (!cJSON_GetObjectItemCaseSensitive(args, "path"))
   {
      char cwd[4096];
      if (getcwd(cwd, sizeof(cwd)))
         cJSON_AddStringToObject(args, "path", cwd);
   }

   if (!has_async)
      cJSON_AddBoolToObject(args, "async", 0);
   cJSON_AddItemToObject(req, "arguments", args);
   return req;
}

static cJSON *marshal_get_help(int argc, char **argv)
{
   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "method", "help.get");
   cJSON_AddStringToObject(req, "tool", "get_help");

   cJSON *args = cJSON_CreateObject();
   if (argc > 0)
   {
      size_t total = 1;
      for (int i = 0; i < argc; i++)
         total += strlen(argv[i]) + 1;
      char *topic = malloc(total);
      if (!topic)
      {
         cJSON_Delete(req);
         cJSON_Delete(args);
         return NULL;
      }
      size_t pos = 0;
      for (int i = 0; i < argc; i++)
      {
         if (i > 0)
            topic[pos++] = ' ';
         size_t n = strlen(argv[i]);
         memcpy(topic + pos, argv[i], n);
         pos += n;
      }
      topic[pos] = '\0';
      cJSON_AddStringToObject(args, "topic", topic);
      free(topic);
   }

   cJSON_AddItemToObject(req, "arguments", args);
   return req;
}

static const struct
{
   const char *method;
   const char *keys[3];
   int allow_empty;
} MARSHAL_POSITIONAL_SPECS[] = {
    {"cert.revoke", {"serial", NULL, NULL}, 1},
    {"graph.sync_code", {"project", NULL, NULL}, 1},
    {"provider.quota", {"name", NULL, NULL}, 0},
    {"provider.show", {"name", NULL, NULL}, 0},
    {"provider.test", {"name", NULL, NULL}, 0},
    {"vault.capability", {"action", "principal", NULL}, 1},
    {"vault.delete", {"agent", "cred", NULL}, 1},
    {"vault.set", {"agent", "cred", "secret"}, 1},
    {"vault.set_server", {"agent", "cred", "secret"}, 1},
};

static cJSON *marshal_positional_route(const char *method, int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args(method);
   if (!req)
      return NULL;
   for (size_t i = 0; i < sizeof(MARSHAL_POSITIONAL_SPECS) / sizeof(MARSHAL_POSITIONAL_SPECS[0]);
        i++)
   {
      if (strcmp(MARSHAL_POSITIONAL_SPECS[i].method, method) != 0)
         continue;
      for (int k = 0; k < 3 && MARSHAL_POSITIONAL_SPECS[i].keys[k] && k < opts.pos_count; k++)
      {
         const char *val = opts.positional[k];
         if (val && (MARSHAL_POSITIONAL_SPECS[i].allow_empty || val[0]))
            cJSON_AddStringToObject(req, MARSHAL_POSITIONAL_SPECS[i].keys[k], val);
      }
      return req;
   }
   return req;
}

static cJSON *marshal_provider_name_method(const char *method, int argc, char **argv)
{
   return marshal_positional_route(method, argc, argv);
}

static cJSON *marshal_provider_set(int argc, char **argv)
{
   cJSON *req = marshal_no_args("provider.set");
   if (argc > 0 && argv[0] && argv[0][0])
      cJSON_AddStringToObject(req, "name", argv[0]);
   return req;
}

static cJSON *marshal_provider_list(int argc, char **argv)
{
   static const char *bool_flags[] = {"available", "all", "json", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);
   cJSON *req = marshal_no_args("provider.list");
   if (!req)
      return NULL;
   if (cli_args_get(&opts, "available"))
      cJSON_AddTrueToObject(req, "available_only");
   if (cli_args_get(&opts, "all"))
      cJSON_AddTrueToObject(req, "all");
   if (cli_args_get(&opts, "json"))
      cJSON_AddTrueToObject(req, "json");
   return req;
}

static cJSON *marshal_provider_models(int argc, char **argv)
{
   static const char *bool_flags[] = {"json", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);
   cJSON *req = marshal_no_args("provider.models");
   if (!req)
      return NULL;
   if (opts.pos_count > 0 && opts.positional[0] && opts.positional[0][0])
      cJSON_AddStringToObject(req, "name", opts.positional[0]);
   if (cli_args_get(&opts, "json"))
      cJSON_AddTrueToObject(req, "json");
   return req;
}

static cJSON *marshal_model_list(int argc, char **argv)
{
   static const char *bool_flags[] = {"json", "open-weights", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);
   cJSON *req = marshal_no_args("catalog.list");
   if (!req)
      return NULL;
   const char *capability = cli_args_get(&opts, "capability");
   if (capability && capability[0])
      cJSON_AddStringToObject(req, "capability", capability);
   if (cli_args_get(&opts, "json"))
      cJSON_AddTrueToObject(req, "json");
   if (cli_args_has_flag(&opts, "open-weights"))
      cJSON_AddBoolToObject(req, "open_weights_only", 1);
   return req;
}

static cJSON *marshal_model_show(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   if (opts.pos_count < 1)
   {
      fprintf(stderr, "aimee: usage: aimee catalog show [provider:]<model>\n");
      return NULL;
   }
   cJSON *req = marshal_no_args("catalog.show");
   if (!req)
      return NULL;
   const char *spec = opts.positional[0];
   cJSON_AddStringToObject(req, "name", spec);
   const char *colon = strchr(spec, ':');
   if (colon && colon != spec && colon[1])
   {
      char provider[64];
      size_t plen = (size_t)(colon - spec);
      if (plen >= sizeof(provider))
         plen = sizeof(provider) - 1;
      memcpy(provider, spec, plen);
      provider[plen] = '\0';
      cJSON_AddStringToObject(req, "provider", provider);
      cJSON_AddStringToObject(req, "model", colon + 1);
   }
   else
      cJSON_AddStringToObject(req, "model", spec);
   return req;
}

static cJSON *marshal_dogfood_tag(int argc, char **argv)
{
   static const char *bool_flags[] = {"surprise", "no-surprise", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);
   cJSON *req = marshal_no_args("dogfood.tag");
   if (opts.pos_count > 0)
      cJSON_AddStringToObject(req, "record_id", opts.positional[0]);
   const char *outcome = cli_args_get(&opts, "outcome");
   if (outcome)
      cJSON_AddStringToObject(req, "outcome", outcome);
   const char *notes = cli_args_get(&opts, "notes");
   if (notes)
      cJSON_AddStringToObject(req, "notes", notes);
   const char *richness = cli_args_get(&opts, "richness");
   if (richness)
      cJSON_AddNumberToObject(req, "richness", atoi(richness));
   if (cli_args_get(&opts, "surprise"))
      cJSON_AddTrueToObject(req, "surprise");
   else if (cli_args_get(&opts, "no-surprise"))
      cJSON_AddFalseToObject(req, "surprise");
   return req;
}

static cJSON *marshal_dogfood_report(int argc, char **argv)
{
   static const char *bool_flags[] = {"json", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);
   cJSON *req = marshal_no_args("dogfood.report");
   const char *month = cli_args_get(&opts, "month");
   if (month)
      cJSON_AddStringToObject(req, "month", month);
   const char *dir = cli_args_get(&opts, "dir");
   if (dir)
      cJSON_AddStringToObject(req, "dir", dir);
   return req;
}

static cJSON *marshal_dogfood_review(int argc, char **argv)
{
   static const char *bool_flags[] = {"json", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);
   cJSON *req = marshal_no_args("dogfood.review");
   const char *month = cli_args_get(&opts, "month");
   if (month)
      cJSON_AddStringToObject(req, "month", month);
   const char *dir = cli_args_get(&opts, "dir");
   if (dir)
      cJSON_AddStringToObject(req, "dir", dir);
   const char *limit = cli_args_get(&opts, "limit");
   if (limit)
      cJSON_AddNumberToObject(req, "limit", atoi(limit));
   return req;
}

static cJSON *marshal_identity_snapshot(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("identity.snapshot");
   const char *out = cli_args_get(&opts, "out");
   if (out)
      cJSON_AddStringToObject(req, "out", out);
   char cwd[4096];
   if (getcwd(cwd, sizeof(cwd)))
      cJSON_AddStringToObject(req, "cwd", cwd);
   return req;
}

static cJSON *marshal_identity_diff(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("identity.diff");
   if (opts.pos_count > 0)
      cJSON_AddStringToObject(req, "a", opts.positional[0]);
   if (opts.pos_count > 1)
      cJSON_AddStringToObject(req, "b", opts.positional[1]);
   const char *ft = cli_args_get(&opts, "flip-threshold");
   if (ft)
      cJSON_AddNumberToObject(req, "flip_threshold", atof(ft));
   char cwd[4096];
   if (getcwd(cwd, sizeof(cwd)))
      cJSON_AddStringToObject(req, "cwd", cwd);
   return req;
}

/* api.enable: forward the --vscode / --port / --rate-limit flags so the server
 * can apply them (the server owns the aimee.api config and mints the bearer). */
static cJSON *marshal_api_enable(int argc, char **argv)
{
   const char *bool_flags[] = {"vscode", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);

   cJSON *req = marshal_no_args("api.enable");
   if (!req)
      return NULL;
   if (cli_args_has_flag(&opts, "vscode"))
      cJSON_AddBoolToObject(req, "vscode", 1);
   int port = cli_args_get_int(&opts, "port", 0);
   if (port > 0)
      cJSON_AddNumberToObject(req, "port", port);
   int rate = cli_args_get_int(&opts, "rate-limit", 0);
   if (rate > 0)
      cJSON_AddNumberToObject(req, "rate_limit", rate);
   return req;
}

/* graph explain <entity> [--limit N] → graph.explain. */
static cJSON *marshal_graph_explain(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("graph.explain");
   if (opts.pos_count >= 1)
      cJSON_AddStringToObject(req, "entity", opts.positional[0]);
   cJSON_AddNumberToObject(req, "limit", cli_args_get_int(&opts, "limit", 40));
   return req;
}

/* Roundtable authoring pipeline (pipeline.*). */
static cJSON *marshal_pipeline_request(const char *method, int argc, char **argv)
{
   /* No bool flags: `--admin` was removed — a merge needing an admin override of
    * branch protection is human-only (operator ruling 2026-07-15). */
   static const char *bool_flags[] = {NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);

   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "method", method);
   cJSON_AddNumberToObject(req, "protocol_version", V1_PROTOCOL_VERSION);
   const char *v;

   if (strcmp(method, "pipeline.start") == 0)
   {
      if (opts.pos_count > 0)
         cJSON_AddStringToObject(req, "idea", opts.positional[0]);
      if ((v = cli_args_get(&opts, "done-bar")) && v[0])
         cJSON_AddStringToObject(req, "done_bar", v);
      if ((v = cli_args_get(&opts, "base-branch")) && v[0])
         cJSON_AddStringToObject(req, "base_branch", v);
      if ((v = cli_args_get(&opts, "repo-root")) && v[0])
         cJSON_AddStringToObject(req, "repo_root", v);
      if ((v = cli_args_get(&opts, "brief")) && v[0])
         cJSON_AddStringToObject(req, "brief", v);
      /* PR-lifecycle fields (#2). */
      if ((v = cli_args_get(&opts, "head-branch")) && v[0])
         cJSON_AddStringToObject(req, "head_branch", v);
      if ((v = cli_args_get(&opts, "remote")) && v[0])
         cJSON_AddStringToObject(req, "remote", v);
      if ((v = cli_args_get(&opts, "worktree-path")) && v[0])
         cJSON_AddStringToObject(req, "worktree_path", v);
      /* strict question-count gate (#3): --questions "q1||q2||q3" -> array. */
      if ((v = cli_args_get(&opts, "questions")) && v[0])
      {
         cJSON *qarr = cJSON_AddArrayToObject(req, "questions");
         char *dup = strdup(v);
         if (dup)
         {
            char *s = dup;
            while (s && *s)
            {
               char *sep = strstr(s, "||");
               if (sep)
                  *sep = '\0';
               while (*s == ' ')
                  s++;
               if (*s)
                  cJSON_AddItemToArray(qarr, cJSON_CreateString(s));
               s = sep ? sep + 2 : NULL;
            }
            free(dup);
         }
      }
   }
   else if (strcmp(method, "pipeline.list") == 0)
   {
      if ((v = cli_args_get(&opts, "state")) && v[0])
         cJSON_AddStringToObject(req, "state", v);
   }
   else if (strcmp(method, "pipeline.gate") == 0)
   {
      if (opts.pos_count > 0)
         cJSON_AddNumberToObject(req, "pipeline_id", atoi(opts.positional[0]));
      if (opts.pos_count > 1)
         cJSON_AddStringToObject(req, "verdict", opts.positional[1]);
      if ((v = cli_args_get(&opts, "reason")) && v[0])
         cJSON_AddStringToObject(req, "reason", v);
      if ((v = cli_args_get(&opts, "operator-principal")) && v[0])
         cJSON_AddStringToObject(req, "operator_principal", v);
   }
   else /* status / cancel / resume / advance */
   {
      if (opts.pos_count > 0)
         cJSON_AddNumberToObject(req, "pipeline_id", atoi(opts.positional[0]));
      if ((v = cli_args_get(&opts, "artifact")) && v[0])
         cJSON_AddStringToObject(req, "artifact", v);
      if ((v = cli_args_get(&opts, "artifact-hash")) && v[0])
         cJSON_AddStringToObject(req, "artifact_hash", v);
      /* resume can repair repo/workspace metadata after an impl-workspace failure
       * (#3): the same fields accepted by start. */
      if ((v = cli_args_get(&opts, "repo-root")) && v[0])
         cJSON_AddStringToObject(req, "repo_root", v);
      if ((v = cli_args_get(&opts, "remote")) && v[0])
         cJSON_AddStringToObject(req, "remote", v);
      if ((v = cli_args_get(&opts, "head-branch")) && v[0])
         cJSON_AddStringToObject(req, "head_branch", v);
      if ((v = cli_args_get(&opts, "worktree-path")) && v[0])
         cJSON_AddStringToObject(req, "worktree_path", v);
   }
   return req;
}

/* Load the client-held 32-byte vault root key (hex), generating + persisting it
 * at <aimee_home>/vault-root.key (0600) on first use. The root key NEVER leaves
 * the client except as the unlock payload (WP-C: the server stores only the
 * salt + ciphertext, never the root key). Returns 0 on success. */
static int vault_client_root_key_hex(char out[65])
{
   const char *home = aimee_home();
   if (!home || !home[0])
      return -1;
   char path[1024];
   if ((size_t)snprintf(path, sizeof(path), "%s/vault-root.key", home) >= sizeof(path))
      return -1;
   FILE *f = fopen(path, "r");
   if (f)
   {
      size_t n = fread(out, 1, 64, f);
      fclose(f);
      if (n == 64)
      {
         out[64] = '\0';
         return 0;
      }
   }
   /* Read 32 bytes of kernel entropy directly — the thin client links no crypto
    * or platform-random library. (On a platform without /dev/urandom this fails
    * closed: unlock sends no root key and the server rejects it.) */
   unsigned char raw[32];
   FILE *ur = fopen("/dev/urandom", "rb");
   if (!ur)
      return -1;
   size_t got = fread(raw, 1, sizeof(raw), ur);
   fclose(ur);
   if (got != sizeof(raw))
      return -1;
   aimee_hex_encode_lower(raw, sizeof(raw), out);
   f = fopen(path, "w");
   if (!f)
      return -1;
   size_t w = fwrite(out, 1, 64, f);
   fclose(f);
   if (w != 64)
      return -1;
   chmod(path, 0600);
   return 0;
}

/* `aimee vault unlock` — derive + cache the KEK server-side from the client root
 * key. The key is generated on first use and persisted at 0600 client-side. */
static cJSON *marshal_vault_unlock(int argc, char **argv)
{
   (void)argc;
   (void)argv;
   cJSON *req = marshal_no_args("vault.unlock");
   char rk[65];
   if (vault_client_root_key_hex(rk) == 0)
      cJSON_AddStringToObject(req, "root_key_hex", rk);
   return req;
}

/* `aimee cert issue <cn> [--days N]` */
static cJSON *marshal_cert_issue(int argc, char **argv)
{
   cli_args_t opts;
   cli_args_parse(argc, argv, NULL, &opts);
   cJSON *req = marshal_no_args("cert.issue");
   if (opts.pos_count > 0)
      cJSON_AddStringToObject(req, "cn", opts.positional[0]);
   const char *days = cli_args_get(&opts, "days");
   if (days && days[0])
      cJSON_AddNumberToObject(req, "days", atoi(days));
   return req;
}

typedef cJSON *(*marshal_argv_fn)(int argc, char **argv);
typedef cJSON *(*marshal_method_fn)(const char *method, int argc, char **argv);

/* marshal_request dispatch tables. Generated-from and completeness-verified
 * against the original if/strcmp chain (see git history / the PR). Methods are
 * unique across all tables, so lookup order is irrelevant for correctness; the
 * exact tables are consulted before the prefix fallbacks so an exact method
 * (e.g. agent.episodes) is never shadowed by a prefix (agent.*). */
static const char *const MARSHAL_NO_ARGS[] = {
/* Rows live in server/cli_marshal_defs_data.h: the server serves them, and
 * this compiled-in copy is the last resort when it cannot be asked. */
#include "../server/cli_marshal_defs_data.h"
};

static const struct
{
   const char *method;
   marshal_argv_fn fn;
} MARSHAL_ARGV[] = {
    {"model.episodes", marshal_agent_episodes},
    {"model.generate", marshal_model_generate},
    {"api.enable", marshal_api_enable},
    {"aux.test", marshal_aux_test},
    {"cert.issue", marshal_cert_issue},
    {"config.get", marshal_config_get},
    {"config.set", marshal_config_set},
    {"cron.add", marshal_cron_add},
    {"curator.contradictions", marshal_curator_contradictions},
    {"delegate", marshal_delegate},
    {"delegate.aggregate", marshal_delegate_aggregate},
    {"delegate.backend_exec", marshal_delegate_backend_exec},
    {"delegate.launch", marshal_delegate_launch},
    {"delegate.log", marshal_delegate_log},
    {"roundtable.review", marshal_roundtable_review},
    {"delegate.sandbox_gc", marshal_delegate_sandbox_gc},
    {"delegate.status", marshal_delegate_status},
    {"dogfood.report", marshal_dogfood_report},
    {"dogfood.review", marshal_dogfood_review},
    {"dogfood.tag", marshal_dogfood_tag},
    {"eval.candidates", marshal_eval_candidates},
    {"eval.candidates-update", marshal_eval_candidates_update},
    {"learning.approaches", marshal_learning_approaches},
    {"learning.attribution", marshal_learning_attribution},
    {"learning.fate", marshal_learning_fate},
    {"learning.resolve", marshal_learning_resolve},
    {"eval.results", marshal_eval_results},
    {"eval.run", marshal_eval_run},
    {"evidence.fidelity_retrieval_event", marshal_audit_fidelity},
    {"evidence.provenance_retrieval_event", marshal_audit_provenance},
    {"evidence.trace_retrieval_event", marshal_audit_trace},
    {"get_help", marshal_get_help},
    {"git.cli", marshal_git_cli},
    {"git.verify", marshal_git_verify},
    {"graph.explain", marshal_graph_explain},
    {"identity.diff", marshal_identity_diff},
    {"identity.snapshot", marshal_identity_snapshot},
    {"index.blast_radius", marshal_index_blast_radius},
    {"index.ast_grep", marshal_index_ast_grep},
    {"index.deps", marshal_index_deps},
    {"index.find", marshal_index_find},
    {"index.find_callers", marshal_index_find_callers},
    {"index.list", marshal_index_list},
    {"index.scan", marshal_index_scan},
    {"index.verify", marshal_index_verify},
    {"index.structure", marshal_index_structure},
    {"index.span", marshal_index_span},
    {"index.investigate", marshal_index_investigate},
    {"index.hybrid", marshal_index_hybrid},
    {"insights.overview", marshal_insights_overview},
    {"job.list", marshal_coord_jobs_list},
    {"job.start", marshal_coord_job_start},
    {"jobs.list", marshal_jobs_list},
    {"kb.build", marshal_kb_build},
    {"kb.docs.push", marshal_kb_docs_push},
    {"kb.pipeline.drain", marshal_kb_pipeline_drain},
    {"kb.ingest", marshal_kb_ingest},
    {"kb.reembed", marshal_kb_reembed},
    {"kb.health", marshal_kb_status},
    {"kb.search", marshal_kb_search},
    {"kb.status", marshal_kb_status},
    {"kb.update", marshal_kb_update},
    {"mcp.recheck", marshal_mcp_recheck},
    {"tool.call", marshal_tool_call},
    {"memory.embed", marshal_memory_embed},
    {"memory.archive", marshal_memory_archive},
    {"memory.benchmark", marshal_memory_benchmark},
    {"memory.delete", marshal_memory_delete},
    {"memory.supersede", marshal_memory_supersede},
    {"memory.validity", marshal_memory_validity},
    {"memory.health", marshal_memory_health},
    {"memory.receipt", marshal_memory_receipt},
    {"learning.application", marshal_learning_application},
    {"learning.task_cost", marshal_learning_task_cost},
    {"memory.hygiene", marshal_memory_hygiene},
    {"memory.get", marshal_memory_get},
    {"memory.evidence", marshal_memory_evidence},
    {"task.projection", marshal_task_projection},
    {"action.receipt", marshal_action_receipt},
    {"memory.serve", marshal_memory_serve},
    {"memory.claim_card", marshal_memory_claim_card},
    {"memory.identity", marshal_memory_identity},
    {"memory.list", marshal_memory_list},
    {"memory.prefer", marshal_memory_prefer},
    {"memory.read", marshal_memory_read},
    {"memory.recall", marshal_memory_recall},
    {"memory.search", marshal_memory_search},
    {"memory.store", marshal_memory_store},
    {"memory.stats", marshal_memory_stats},
    {"catalog.list", marshal_model_list},
    {"catalog.show", marshal_model_show},
    {"notes.search", marshal_notes_search},
    {"primary.set", marshal_primary},
    {"provider.list", marshal_provider_list},
    {"provider.models", marshal_provider_models},
    {"provider.set", marshal_provider_set},
    {"rules.delete", marshal_rules_delete},
    {"session.attach", marshal_session_attach},
    {"session.brief", marshal_session_brief},
    {"session.close", marshal_session_close},
    {"session.detach", marshal_session_detach},
    {"session.get", marshal_session_get},
    {"session.list", marshal_session_list},
    {"session.presence", marshal_session_presence},
    {"trajectory.batch", marshal_trajectory_batch},
    {"trajectory.export", marshal_trajectory_export},
    {"trigger.fire", marshal_trigger_fire},
    {"trigger.list", marshal_trigger_list},
    {"vault.unlock", marshal_vault_unlock},
    {"wm.get", marshal_wm_get},
    {"wm.list", marshal_wm_list},
    {"wm.set", marshal_wm_set},
    {"workspace.add", marshal_workspace_add},
    {"workspace.prepare", marshal_workspace_prepare},
    {"workspace.mirror-sync", marshal_workspace_mirror_sync},
    {"worktree.gc", marshal_worktree_gc},
};

static const struct
{
   const char *method;
   marshal_method_fn fn;
} MARSHAL_METHOD_ARGV[] = {
    {"cert.revoke", marshal_positional_route},
    {"cron.disable", marshal_cron_id},
    {"cron.enable", marshal_cron_id},
    {"cron.history", marshal_cron_id},
    {"cron.remove", marshal_cron_id},
    {"cron.run", marshal_cron_id},
    {"cron.show", marshal_cron_id},
    {"curator.implements", marshal_curator_topic},
    {"curator.synthesize", marshal_curator_topic},
    {"graph.sync_code", marshal_positional_route},
    {"job.cancel", marshal_job_id_request},
    {"job.status", marshal_job_id_request},
    {"jobs.cancel", marshal_job_id_request},
    {"jobs.logs", marshal_job_id_request},
    {"jobs.status", marshal_job_id_request},
    {"provider.quota", marshal_provider_name_method},
    {"provider.show", marshal_provider_name_method},
    {"provider.test", marshal_provider_name_method},
    {"trigger.cancel", marshal_trigger_id},
    {"trigger.status", marshal_trigger_id},
    {"vault.capability", marshal_positional_route},
    {"vault.delete", marshal_positional_route},
    {"vault.set", marshal_positional_route},
    {"vault.set_server", marshal_positional_route},
    {"workspace.get", marshal_agent_args},
    {"workspace.remove", marshal_agent_args},
};

/* See marshal_request_take_reported in the header. Not thread-local: the CLI marshals one
 * command per process, and a global keeps the contract visible in one place. */
static int g_marshal_reported;

void marshal_request_note_reported(void)
{
   g_marshal_reported = 1;
}

int marshal_request_take_reported(void)
{
   int reported = g_marshal_reported;
   g_marshal_reported = 0;
   return reported;
}

/* Read the flag WITHOUT clearing it. marshal_request itself has to distinguish
 * "a served spec already told the operator what was missing" from "the spec was
 * uninterpretable", and taking the flag here would swallow the message the
 * forwarder is about to check for. */
int marshal_request_peek_reported(void)
{
   return g_marshal_reported;
}

cJSON *marshal_request(const char *method, int argc, char **argv)
{
   /* Cleared on entry so a previous command's flag cannot suppress this one's message. */
   g_marshal_reported = 0;

   /* What the SERVER says the body is, BEFORE anything this build compiled in --
    * including the custom bodies below.
    *
    * This consult used to sit under them, which made a served spec for
    * init.run, kb.grant.* or toolset.show/resolve dead code: the compiled body
    * answered first and the server could never override it. That contradicts
    * the property the whole exercise rests on -- a served row wins, which is
    * what lets the server change a command without a new client. It held for
    * every other method and silently did not for these.
    *
    * Safe at the top: cli_argspec_try_served returns 0 unless a spec exists AND
    * this build can interpret it, so anything unserved falls through to exactly
    * the code that ran before. */
   {
      cJSON *served = NULL;
      if (cli_argspec_try_served(method, argc, argv, &served))
         return served;
   }

   /* Custom-body cases (handled before the compiled tables). */
   if (strcmp(method, "init.run") == 0)
   {
      (void)argc;
      (void)argv;
      cJSON *req = marshal_no_args(method);
      char cwd[4096];
      if (req && getcwd(cwd, sizeof(cwd)))
         cJSON_AddStringToObject(req, "cwd", cwd);
      return req;
   }
   /* Write-tier grant administration. Flags rather than positionals, because four of them
    * are mandatory and their order would otherwise be load-bearing and unmemorable.
    *
    * team_id is parsed STRICTLY and refused rather than coerced: it selects the
    * authorization scope, so "770001x" quietly becoming 770001 would administer a team the
    * operator did not type. A missing or malformed one yields NULL, which the caller
    * reports as a usage error rather than sending to the server. */
   if (strncmp(method, "kb.grant.", 9) == 0)
   {
      const char *subject = NULL, *server_id = NULL, *team = NULL, *tier = NULL;
      int include_revoked = 0;
      for (int i = 0; i < argc; i++)
      {
         if (!strcmp(argv[i], "--include-revoked"))
            include_revoked = 1;
         else if (i + 1 < argc && !strcmp(argv[i], "--subject"))
            subject = argv[++i];
         else if (i + 1 < argc && !strcmp(argv[i], "--server"))
            server_id = argv[++i];
         else if (i + 1 < argc && !strcmp(argv[i], "--team"))
            team = argv[++i];
         else if (i + 1 < argc && !strcmp(argv[i], "--tier"))
            tier = argv[++i];
      }
      char *tail = NULL;
      long long team_id = team ? strtoll(team, &tail, 10) : 0;
      /* A marshal failure is a silent exit 2 in the shared forwarder, so each refusal says
       * what was wrong HERE: an operator who mistypes a flag on a security command must not
       * be left guessing whether anything happened. */
      if (!server_id || !team || !tail || *tail || team_id < 1)
      {
         fprintf(stderr, "aimee kb grant: --server ID and an integer --team N are required\n");
         if (team && (!tail || *tail))
            fprintf(stderr,
                    "  '%s' is not an integer. team_id selects the authorization scope, so\n"
                    "  it is refused rather than rounded.\n",
                    team);
         marshal_request_note_reported();
         return NULL;
      }
      int is_set = strcmp(method, "kb.grant.set") == 0;
      int is_revoke = strcmp(method, "kb.grant.revoke") == 0;
      /* `show` MUST keep its own identity through marshalling. It resolves to the same route
       * as `list` — it is that listing filtered to one subject — but if it shared the same
       * METHOD this marshaller could not tell them apart, and
       * `aimee kb grant show --server s --team 1` would silently issue an UNFILTERED LIST: a
       * command naming one subject answering with every grant on the server. A review caught
       * exactly that. */
      int is_show = strcmp(method, "kb.grant.show") == 0;
      /* set and revoke both name a subject; list does not require one, and uses it as a
       * filter when given (that is `show`). */
      if ((is_set || is_revoke || is_show) && !subject)
      {
         fprintf(stderr, "aimee kb grant %s: --subject S is required\n",
                 is_set ? "set" : (is_revoke ? "revoke" : "show"));
         fprintf(stderr,
                 "  A subject is owner, oidc:<iss>:<sub>, cert:<issuer>:<serial>, or a bare\n"
                 "  host account.\n");
         marshal_request_note_reported();
         return NULL;
      }
      if (is_set &&
          (!tier || (strcmp(tier, "off") && strcmp(tier, "data") && strcmp(tier, "full"))))
      {
         fprintf(stderr, "aimee kb grant set: --tier must be off, data or full%s%s%s\n",
                 tier ? " (got '" : "", tier ? tier : "", tier ? "')" : "");
         fprintf(stderr,
                 "  off is a real tier meaning explicitly denied, which is not the same as\n"
                 "  having no grant at all.\n");
         marshal_request_note_reported();
         return NULL;
      }
      cJSON *req = marshal_no_args(method);
      if (!req)
         return NULL;
      cJSON_AddStringToObject(req, "server_id", server_id);
      cJSON_AddNumberToObject(req, "team_id", (double)team_id);
      if (subject)
         cJSON_AddStringToObject(req, "subject", subject);
      if (is_set)
         cJSON_AddStringToObject(req, "tier", tier);
      if (!is_set && !is_revoke && include_revoked)
         cJSON_AddBoolToObject(req, "include_revoked", 1);
      return req;
   }
   if (strcmp(method, "toolset.show") == 0 || strcmp(method, "toolset.resolve") == 0)
   {
      if (argc < 1)
         return NULL;
      cJSON *req = marshal_no_args(method);
      cJSON_AddStringToObject(req, "name", argv[0]);
      return req;
   }
   /* What the SERVER says the body should be, before this build's own list.
    *
    * Without this, serving routes/catalogue/dispatch still left a new no-arg
    * command unusable: the client could find it and address it, then refused to
    * send anything because it had no row saying the body is empty. A client
    * preferring its own list here would reintroduce exactly that. */
   if (cli_v1_manifest_method_takes_no_args(method))
      return marshal_no_args(method);

   /* Exact-method tables (before the prefix fallbacks). */
   for (size_t i = 0; i < sizeof(MARSHAL_NO_ARGS) / sizeof(MARSHAL_NO_ARGS[0]); i++)
      if (strcmp(method, MARSHAL_NO_ARGS[i]) == 0)
         return marshal_no_args(method);
   for (size_t i = 0; i < sizeof(MARSHAL_METHOD_ARGV) / sizeof(MARSHAL_METHOD_ARGV[0]); i++)
      if (strcmp(method, MARSHAL_METHOD_ARGV[i].method) == 0)
         return MARSHAL_METHOD_ARGV[i].fn(method, argc, argv);
   for (size_t i = 0; i < sizeof(MARSHAL_ARGV) / sizeof(MARSHAL_ARGV[0]); i++)
      if (strcmp(method, MARSHAL_ARGV[i].method) == 0)
         return MARSHAL_ARGV[i].fn(argc, argv);
   /* Prefix fallbacks (after all exact matches). */
   if (strncmp(method, "skill.", 6) == 0)
      return marshal_skill_request(method, argc, argv);
   if (strncmp(method, "model.", 6) == 0 || strncmp(method, "agent.", 6) == 0)
      return marshal_agent_args(method, argc, argv);
   if (strncmp(method, "pipeline.", 9) == 0)
      return marshal_pipeline_request(method, argc, argv);
   if (strncmp(method, "re.", 3) == 0 || cli_v1_manifest_route_is_module(method))
      return marshal_module_command(method, argc, argv);
   return NULL;
}
