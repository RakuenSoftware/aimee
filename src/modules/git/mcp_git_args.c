/* mcp_git_args.c: the arguments each git tool accepts, and the refusal of any
 * other.
 *
 * Every git tool reads the keys it knows and used to ignore the rest. So
 * `aimee git push --dry-run` arrived as {"dry-run": true}, git_push never looked
 * at it, and the push went out for real (2026-12-07). A misspelt or unsupported
 * argument now stops the call before anything runs, naming the key and listing
 * what the tool does take.
 *
 * The rows below are the keys each handler in this module reads (audited
 * against mcp_git_*.c and git_verify.c). The advertised `git` tool schema in
 * mcp_tools.c is their union; test_mcp_git_args_contract.c holds the two
 * equal so neither can drift from the other. */
#include "mcp_git.h"

#include <stdio.h>
#include <string.h>

/* Keys a caller may send to every git tool. They are not per-command options:
 *  - path: which checkout (every command; clone's destination);
 *  - cwd: the caller's directory, added by the server from the request's cwd
 *    and by the CLI framing; mcp_chdir_git_root and clone resolve from it;
 *  - project: the ambient project, added by server_mcp_inject_active_project;
 *  - command: the `git` family's selector, left in place by mcp_family_demux;
 *  - no_session_redirect: set by the CLI's verify framing and by the server's
 *    own mirror reconstruction (dispatch_git_tool_inner) to pin the resolved
 *    checkout. */
static const char *const transport_keys[] = {
    "path", "cwd", "project", "command", "no_session_redirect", NULL};

#define KEYS(...)                                                                                  \
   (const char *const[])                                                                           \
   {                                                                                               \
      __VA_ARGS__, NULL                                                                            \
   }

static const struct
{
   const char *tool;
   const char *const *keys;
} git_tool_params[] = {
    {"git_status", (const char *const[]){NULL}},
    {"git_commit", KEYS("message", "files")},
    {"git_push", KEYS("force", "mirror")},
    {"git_pull", KEYS("rebase")},
    {"git_fetch", KEYS("remote", "prune")},
    {"git_branch", KEYS("action", "name", "base", "force", "remote")},
    {"git_log", KEYS("count", "ref", "diff_stat")},
    {"git_diff_summary", KEYS("ref", "stat_only", "files")},
    {"git_pr", KEYS("action", "number", "job_id", "title", "body", "base", "count", "wait", "auto",
                    "auto_merge", "merge_method", "expected_head_sha", "watch_id",
                    "poll_interval_s", "timeout_s", "wait_ms")},
    {"git_actions", KEYS("action", "repo", "url", "run_id", "job_id", "workflow", "branch", "event",
                         "status", "count", "tail", "ref", "inputs", "failed_only")},
    {"git_issue", KEYS("action", "state")},
    {"git_clone", KEYS("url", "branch", "depth")},
    {"git_stash", KEYS("action", "message", "index")},
    {"git_tag", KEYS("action", "name", "message", "ref")},
    {"git_reset", KEYS("ref", "mode")},
    {"git_restore", KEYS("files", "staged", "source")},
    /* force_in_scope is deliberately absent: git_verify documents it as never
     * settable over the wire, and no in-process caller sets it. */
    {"git_verify", KEYS("action", "async", "job_id", "base", "format", "commit")},
    /* integrate_run takes the target from `ref` or `base` for every operation. */
    {"git_merge", KEYS("action", "ref", "base", "abort_on_conflict")},
    {"git_rebase", KEYS("action", "ref", "base", "abort_on_conflict")},
    {"git_cherry_pick", KEYS("action", "ref", "base", "abort_on_conflict")},
    {"git_revert", KEYS("action", "ref", "base", "abort_on_conflict")},
    /* sync sets `ref` itself from the resolved base; a caller's ref is not read. */
    {"git_sync", KEYS("action", "base", "mode", "abort_on_conflict")},
    {"git_add", KEYS("files", "all")},
    {"git_switch", KEYS("action", "name", "ref")},
    {"git_checkout", KEYS("files", "ref", "source")},
    {NULL, NULL},
};

#undef KEYS

/* One MCP text content block, as every git tool answers. */
static cJSON *text_block(const char *text)
{
   cJSON *content = cJSON_CreateArray();
   cJSON *item = cJSON_CreateObject();
   if (!content || !item)
   {
      cJSON_Delete(content);
      cJSON_Delete(item);
      return NULL;
   }
   cJSON_AddStringToObject(item, "type", "text");
   cJSON_AddStringToObject(item, "text", text);
   cJSON_AddItemToArray(content, item);
   return content;
}

const char *const *mcp_git_tool_params(const char *tool)
{
   for (int i = 0; tool && git_tool_params[i].tool; i++)
      if (strcmp(tool, git_tool_params[i].tool) == 0)
         return git_tool_params[i].keys;
   return NULL;
}

const char *const *mcp_git_transport_params(void)
{
   return transport_keys;
}

static int listed(const char *const *keys, const char *key)
{
   for (int i = 0; keys && keys[i]; i++)
      if (strcmp(keys[i], key) == 0)
         return 1;
   return 0;
}

static size_t append(char *out, size_t cap, size_t pos, const char *text)
{
   if (pos < cap)
   {
      int n = snprintf(out + pos, cap - pos, "%s", text);
      if (n > 0)
         pos += (size_t)n;
   }
   return pos < cap ? pos : cap;
}

cJSON *mcp_git_refuse_unknown_args(const char *tool, const cJSON *args)
{
   const char *const *keys = mcp_git_tool_params(tool);
   if (!keys || !args)
      return NULL; /* not a git tool with a known contract: nothing to check */
   if (!cJSON_IsObject(args))
      return text_block("error: git arguments must be an object; nothing was run");

   char unknown[512] = "";
   size_t at = 0;
   int count = 0;
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, args)
   {
      const char *key = item->string ? item->string : "";
      if (listed(keys, key) || listed(transport_keys, key))
         continue;
      at = append(unknown, sizeof unknown, at, count ? ", '" : "'");
      at = append(unknown, sizeof unknown, at, key);
      at = append(unknown, sizeof unknown, at, "'");
      count++;
   }
   if (!count)
      return NULL;

   char accepted[512] = "";
   size_t pos = 0;
   for (int i = 0; keys[i]; i++)
   {
      pos = append(accepted, sizeof accepted, pos, i ? ", " : "");
      pos = append(accepted, sizeof accepted, pos, keys[i]);
   }
   pos = append(accepted, sizeof accepted, pos, keys[0] ? ", path" : "path");

   const char *name = strncmp(tool, "git_", 4) == 0 ? tool + 4 : tool;
   char message[1400];
   snprintf(message, sizeof message,
            "error: git %s does not take %s; nothing was run. It accepts: %s. "
            "(An unknown argument is refused rather than ignored, so a flag such as "
            "--dry-run can never be dropped while the operation runs for real.)",
            name, unknown, accepted);
   return text_block(message);
}
