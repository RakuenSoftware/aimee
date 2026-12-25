/* cli_attention_guard.c: see cli_attention_guard.h.
 *
 * Per-session attention log lives at $AIMEE_HOME/.cache/attention/<session>.json
 * as an array of {path, weight, ts}. On each PreToolUse the guard accrues the
 * current tool's attention (Read=2, edit-class=8) and, for a hard-destructive
 * Bash command, blocks (exit 2) when the command text mentions a path the log
 * scores at/above the high-attention threshold. Substring-matching known
 * high-attention paths against the command avoids fragile shell parsing.
 * The raw-scan redirect is OPT-IN: it is inert unless ingress_max_raw_scans is
 * set to a positive cap, in which case a session may run that many recursive
 * raw scans before further ones are redirected toward Aimee's indexed
 * exploration tools. With no cap configured (the default, and what a thin-client
 * host with no aimee.yaml sees) raw scans are never blocked. The guard has no
 * env-var off switch: disabling it is a deliberate operator config action
 * (require_session_worktree: false), never something the guarded agent can do.
 */
#include "cli_attention_guard.h"
#include "worktree_scope.h"
#include "aimee_git_command.h"
#include "cli_session_start.h" /* read_stdin */
#include "client_config.h"
#include "aimee_home.h"
#include "agent_code_capabilities.h"
#include "platform_path.h"
#include "cJSON.h"
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h> /* strncasecmp */
#include <time.h>
#include <sys/stat.h> /* stat */
#include <unistd.h>   /* getcwd */

static const char *attn_hook_cwd(const cJSON *hook, char *fallback, size_t cap)
{
   const char *cwd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hook, "cwd"));
   if (cwd && cwd[0])
      return cwd;
   if (getcwd(fallback, cap))
      return fallback;
   fallback[0] = '\0';
   return fallback;
}

static const char *attn_hook_sid(const cJSON *hook, char *fallback, size_t cap)
{
   const char *sid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hook, "session_id"));
   static const char *const envs[] = {"AIMEE_SESSION_ID", "CLAUDE_SESSION_ID", "CODEX_THREAD_ID",
                                      NULL};
   for (int i = 0; (!sid || !sid[0]) && envs[i]; i++)
      sid = getenv(envs[i]);
   if (!sid || !sid[0])
      return NULL;
   snprintf(fallback, cap, "%s", sid);
   return fallback;
}

static int attn_tool_is_shell(const char *tool)
{
   return tool && (strcmp(tool, "Bash") == 0 || strcmp(tool, "terminal") == 0 ||
                   strcmp(tool, "shell") == 0 || strcmp(tool, "exec_command") == 0 ||
                   strcmp(tool, "execute_command") == 0);
}

/* The tool's explicit working directory outranks the session launch directory. */
const char *attn_tool_cwd(const char *cwd, const cJSON *input)
{
   static const char *const keys[] = {"workdir", "cwd", "working_dir", "working_directory", NULL};
   for (int i = 0; keys[i]; i++)
   {
      const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, keys[i]));
      if (value && value[0])
         return value;
   }
   return cwd;
}

double attn_score(const attn_record_t *recs, int n, const char *path, long now_ts)
{
   if (!recs || !path)
      return 0.0;
   double total = 0.0;
   for (int i = 0; i < n; i++)
   {
      if (!recs[i].path || strcmp(recs[i].path, path) != 0)
         continue;
      double age_hours = (double)(now_ts - recs[i].ts) / 3600.0;
      if (age_hours < 0.0)
         age_hours = 0.0;
      total += (double)recs[i].weight * pow(0.5, age_hours);
   }
   return total;
}

int attn_weight_for(attn_op_t op)
{
   return op == ATTN_OP_READ ? 2 : 8;
}

/* True if `cmd` contains a hard-destructive pattern. Conservative. */
static int bash_is_hard(const char *cmd)
{
   if (!cmd || !cmd[0])
      return 0;
   /* rm with both -r and -f (in any order / combined form). */
   const char *rm = strstr(cmd, "rm ");
   if (rm)
   {
      int has_r = (strstr(rm, "-r") || strstr(rm, "-fr") || strstr(rm, "-rf") || strstr(rm, "-R"));
      int has_f = (strstr(rm, "-f") || strstr(rm, "-fr") || strstr(rm, "-rf"));
      if (has_r && has_f)
         return 1;
   }
   if (strstr(cmd, "truncate ") || strstr(cmd, "shred ") || strstr(cmd, "mkfs") ||
       strstr(cmd, "dd if=/dev/zero") || strstr(cmd, ": >") || strstr(cmd, ":>"))
      return 1;
   return 0;
}

static int cmd_has_token(const char *cmd, const char *tok)
{
   if (!cmd || !tok || !tok[0])
      return 0;
   size_t n = strlen(tok);
   const char *p = cmd;
   while ((p = strstr(p, tok)) != NULL)
   {
      int left = (p == cmd || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n');
      char r = p[n];
      int right = (r == '\0' || r == ' ' || r == '\t' || r == '\n');
      if (left && right)
         return 1;
      p += n;
   }
   return 0;
}

static int bash_is_raw_recursive_scan(const char *cmd)
{
   if (!cmd || !cmd[0])
      return 0;
   /* An efficiency cap must not mistake a compound edit or an effectful find
    * for pure discovery. Baseline worktree/destructive guards still apply. */
   if (strpbrk(cmd, ";&|<>`$\n\r\\"))
      return 0;
   char normalized[4096];
   size_t used = 0;
   for (const char *p = cmd; *p; ++p)
   {
      if (*p == '\'' || *p == '"')
         continue;
      if (used + 1 >= sizeof(normalized))
         return 0;
      normalized[used++] = *p;
   }
   normalized[used] = '\0';
   cmd = normalized;
   if (cmd_has_token(cmd, "-delete") || cmd_has_token(cmd, "-exec") ||
       cmd_has_token(cmd, "-execdir") || cmd_has_token(cmd, "-ok") ||
       cmd_has_token(cmd, "-okdir") || cmd_has_token(cmd, "-fprint") ||
       cmd_has_token(cmd, "-fprintf") || cmd_has_token(cmd, "-fls") || strstr(cmd, "--pre"))
      return 0;
   int names_tool = (cmd_has_token(cmd, "grep") || cmd_has_token(cmd, "rg") ||
                     cmd_has_token(cmd, "find") || cmd_has_token(cmd, "ls"));
   if (!names_tool)
      return 0;
   return strstr(cmd, "grep -r") || strstr(cmd, "grep -R") || strstr(cmd, "rg --files") ||
          strstr(cmd, "find .") || strstr(cmd, "ls -R") || strstr(cmd, "cat $(find") ||
          strstr(cmd, "xargs grep");
}

int attn_is_raw_scan(const char *tool_name, const char *bash_cmd)
{
   if (!tool_name)
      return 0;
   if (strcmp(tool_name, "Grep") == 0 || strcmp(tool_name, "Glob") == 0)
      return 1;
   if (attn_tool_is_shell(tool_name))
      return bash_is_raw_recursive_scan(bash_cmd);
   return 0;
}

attn_op_t attn_classify(const char *tool_name, const char *bash_cmd)
{
   if (!tool_name)
      return ATTN_OP_READ;
   if (strcmp(tool_name, "Read") == 0)
      return ATTN_OP_READ;
   if (strcmp(tool_name, "Edit") == 0 || strcmp(tool_name, "Write") == 0 ||
       strcmp(tool_name, "MultiEdit") == 0 || strcmp(tool_name, "NotebookEdit") == 0)
      return ATTN_OP_SOFT;
   if (strcmp(tool_name, "Bash") == 0)
   {
      if (bash_is_hard(bash_cmd))
         return ATTN_OP_HARD;
      if (attn_is_raw_scan(tool_name, bash_cmd))
         return ATTN_OP_RAW_SCAN;
      if (bash_cmd && (strstr(bash_cmd, "rm ") || strstr(bash_cmd, " > ")))
         return ATTN_OP_SOFT;
      return ATTN_OP_READ;
   }
   if (attn_is_raw_scan(tool_name, bash_cmd))
      return ATTN_OP_RAW_SCAN;
   return ATTN_OP_READ;
}

/* ---- JSON log persistence (impure) ---- */

#define ATTN_MAX_RECORDS    1024
#define ATTN_PRUNE_AGE_SECS (24 * 3600)
#define ATTN_RAW_SCAN_PATH  "__aimee_raw_scan__"
#define ATTN_DISCOVERY_PATH "__aimee_discovery__"

static void attn_log_path(const char *session_id, char *out, size_t cap)
{
   const char *home = aimee_home();
   if (!home || !home[0])
      home = "/tmp";
   /* Sanitize the session id into a filename. */
   char sid[128];
   int j = 0;
   const char *s = (session_id && session_id[0]) ? session_id : "default";
   for (; *s && j < (int)sizeof(sid) - 1; s++)
   {
      char c = *s;
      sid[j++] = ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_')
                     ? c
                     : '_';
   }
   sid[j] = '\0';
   snprintf(out, cap, "%s/.cache/attention/%s.json", home, sid);
}

static cJSON *attn_load(const char *path)
{
   FILE *f = fopen(path, "rb");
   if (!f)
      return cJSON_CreateArray();
   fseek(f, 0, SEEK_END);
   long sz = ftell(f);
   fseek(f, 0, SEEK_SET);
   cJSON *arr = NULL;
   if (sz > 0 && sz < (1 << 20))
   {
      char *buf = malloc((size_t)sz + 1);
      if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz)
      {
         buf[sz] = '\0';
         arr = cJSON_Parse(buf);
      }
      free(buf);
   }
   fclose(f);
   if (!cJSON_IsArray(arr))
   {
      cJSON_Delete(arr);
      arr = cJSON_CreateArray();
   }
   return arr;
}

static void attn_save(const char *path, cJSON *arr, long now_ts)
{
   /* Prune old/excess records: drop entries older than 24h, cap total. */
   int n = cJSON_GetArraySize(arr);
   for (int i = n - 1; i >= 0; i--)
   {
      cJSON *e = cJSON_GetArrayItem(arr, i);
      cJSON *ts = cJSON_GetObjectItemCaseSensitive(e, "ts");
      if (cJSON_IsNumber(ts) && (now_ts - (long)ts->valuedouble) > ATTN_PRUNE_AGE_SECS)
         cJSON_DeleteItemFromArray(arr, i);
   }
   while (cJSON_GetArraySize(arr) > ATTN_MAX_RECORDS)
      cJSON_DeleteItemFromArray(arr, 0);

   char dir[1024];
   snprintf(dir, sizeof(dir), "%s", path);
   char *slash = strrchr(dir, '/');
   if (slash)
   {
      *slash = '\0';
      platform_mkdir_p(dir, 0700);
   }
   char *json = cJSON_PrintUnformatted(arr);
   if (json)
   {
      FILE *f = fopen(path, "wb");
      if (f)
      {
         fputs(json, f);
         fclose(f);
      }
      free(json);
   }
}

/* Build a flat attn_record_t view over the JSON array (path pointers borrow the
 * cJSON strings, valid while `arr` lives). Returns count. */
static int attn_records_from_json(cJSON *arr, attn_record_t *out, int max)
{
   int n = 0;
   cJSON *e = NULL;
   cJSON_ArrayForEach(e, arr)
   {
      if (n >= max)
         break;
      cJSON *p = cJSON_GetObjectItemCaseSensitive(e, "path");
      cJSON *w = cJSON_GetObjectItemCaseSensitive(e, "weight");
      cJSON *ts = cJSON_GetObjectItemCaseSensitive(e, "ts");
      if (!cJSON_IsString(p) || !cJSON_IsNumber(w) || !cJSON_IsNumber(ts))
         continue;
      out[n].path = p->valuestring;
      out[n].weight = (int)w->valuedouble;
      out[n].ts = (long)ts->valuedouble;
      n++;
   }
   return n;
}

static void attn_record(cJSON *arr, const char *path, int weight, long now_ts)
{
   if (!path || !path[0])
      return;
   cJSON *e = cJSON_CreateObject();
   cJSON_AddStringToObject(e, "path", path);
   cJSON_AddNumberToObject(e, "weight", weight);
   cJSON_AddNumberToObject(e, "ts", (double)now_ts);
   cJSON_AddItemToArray(arr, e);
}

static int attn_has_recent_marker(cJSON *arr, const char *marker, long now_ts)
{
   cJSON *e = NULL;
   cJSON_ArrayForEach(e, arr)
   {
      const char *path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(e, "path"));
      cJSON *ts = cJSON_GetObjectItemCaseSensitive(e, "ts");
      if (!path || strcmp(path, marker) != 0 || !cJSON_IsNumber(ts))
         continue;
      long age = now_ts - (long)ts->valuedouble;
      if (age >= 0 && age <= ATTN_PRUNE_AGE_SECS)
         return 1;
   }
   return 0;
}

static int attn_cli_discovery(const char *tool_name, const char *command)
{
   if (!tool_name || !command || !command[0])
      return 0;
   if (strcasecmp(tool_name, "Bash") != 0 && strcasecmp(tool_name, "shell") != 0 &&
       strcasecmp(tool_name, "command_execution") != 0)
      return 0;
   return strstr(command, "aimee index investigate") != NULL;
}

static int attn_contains_ci(const char *text, const char *needle)
{
   if (!text || !needle || !needle[0])
      return 0;
   size_t n = strlen(needle);
   for (const char *p = text; *p; p++)
      if (strncasecmp(p, needle, n) == 0)
         return 1;
   return 0;
}

static int attn_mcp_discovery(const char *tool_name, const char *command)
{
   if (!attn_contains_ci(tool_name, "aimee"))
      return 0;
   return attn_contains_ci(tool_name, "index") || attn_contains_ci(tool_name, "find_symbol") ||
          attn_contains_ci(tool_name, "search_memory") || attn_contains_ci(tool_name, "context") ||
          attn_contains_ci(command, "investigate");
}

int attn_discovery_gate(const char *tool_name, const char *command, const char *session_id,
                        char *reason, size_t reason_len)
{
   if (reason && reason_len)
      reason[0] = '\0';
   const char *transport = getenv("AIMEE_HOOK_TRANSPORT");
   int cli = transport && strcmp(transport, "cli") == 0;
   int mcp = transport && strcmp(transport, "mcp") == 0;
   if ((!cli && !mcp) || !tool_name || !tool_name[0])
      return 0; /* legacy/unregistered hooks retain their existing behavior */

   char path[1024];
   attn_log_path(session_id, path, sizeof(path));
   cJSON *arr = attn_load(path);
   long now_ts = (long)time(NULL);
   if (attn_has_recent_marker(arr, ATTN_DISCOVERY_PATH, now_ts))
   {
      cJSON_Delete(arr);
      return 0;
   }

   int activated =
       cli ? attn_cli_discovery(tool_name, command) : attn_mcp_discovery(tool_name, command);
   if (activated)
   {
      attn_record(arr, ATTN_DISCOVERY_PATH, 1, now_ts);
      attn_save(path, arr, now_ts);
      cJSON_Delete(arr);
      return 0;
   }
   cJSON_Delete(arr);

   if (reason && reason_len)
   {
      if (cli)
      {
         const char *cli_path = getenv("AIMEE_CLI_PATH");
         if (!cli_path || !cli_path[0])
            cli_path = "aimee";
         snprintf(reason, reason_len,
                  "Aimee discovery is the required first repository action for this session. "
                  "Retry through the registered CLI before reading, searching, editing, or "
                  "running repository commands: `%s index investigate \"<plain-language "
                  "summary of the task>\"`. If the command reports unavailable, you may "
                  "continue after that attempted call.",
                  cli_path);
      }
      else
         snprintf(reason, reason_len,
                  "Aimee discovery is the required first repository action for this session. "
                  "Retry through the registered Aimee MCP surface with index/investigate (or "
                  "another indexed discovery operation) before using ordinary repository "
                  "tools. If the MCP call reports unavailable, you may continue after that "
                  "attempted call.");
   }
   return 2;
}

static int attn_raw_scan_count(cJSON *arr, long now_ts)
{
   int count = 0;
   cJSON *e = NULL;
   cJSON_ArrayForEach(e, arr)
   {
      cJSON *p = cJSON_GetObjectItemCaseSensitive(e, "path");
      cJSON *ts = cJSON_GetObjectItemCaseSensitive(e, "ts");
      if (!cJSON_IsString(p) || strcmp(p->valuestring, ATTN_RAW_SCAN_PATH) != 0 ||
          !cJSON_IsNumber(ts))
         continue;
      long age = now_ts - (long)ts->valuedouble;
      if (age >= 0 && age <= ATTN_PRUNE_AGE_SECS)
         count++;
   }
   return count;
}

static int attn_config_ingress_max_raw_scans(void)
{
   return client_config_int("ingress_max_raw_scans", 0);
}

static int attn_config_require_aimee_memory(void)
{
   /* Default ON: durable memories authored by an agent belong in aimee's memory
    * system (`aimee memory store`), where they are indexed, recalled, and
    * audited — not in per-harness markdown files aimee never sees. Only an
    * explicit `require_aimee_memory: false` opts out. */
   return client_config_bool("require_aimee_memory", 1);
}

/* Lexically resolve '.', '..' and '//' in `path` into `out` (purely textual —
 * the write target may not exist yet, so realpath() is unusable; symlinks are
 * not followed). Closes the `.aimee/worktrees/../escape` traversal bypass: a
 * component sequence like ".../worktrees/x/../../src" collapses so the marker
 * substring no longer survives for an escaped path. A leading '/' is preserved;
 * '..' that would rise above the root is dropped (cannot escape '/'). */
static void attn_lexical_normalize(const char *path, char *out, size_t out_n)
{
   if (!out || out_n == 0)
      return;
   out[0] = '\0';
   if (!path || !path[0])
      return;

   int absolute = (path[0] == '/');
   /* Component start offsets within `out` form a simple stack. 256 components is
    * far beyond any real path; if exceeded, recording simply stops (a later '..'
    * may pop to a stale offset, yielding a shorter path) — this only ever drops
    * the worktree marker, i.e. fails closed (blocks), never opens a bypass. */
   size_t starts[256];
   int depth = 0;
   size_t len = 0;
   if (absolute && len + 1 < out_n)
      out[len++] = '/';

   const char *p = path;
   while (*p)
   {
      while (*p == '/')
         p++;
      if (!*p)
         break;
      const char *seg = p;
      while (*p && *p != '/')
         p++;
      size_t seglen = (size_t)(p - seg);

      if (seglen == 1 && seg[0] == '.')
         continue; /* current dir: skip */
      if (seglen == 2 && seg[0] == '.' && seg[1] == '.')
      {
         if (depth > 0)
         {
            depth--;
            len = starts[depth]; /* pop last component (and its '/') */
            if (len > 0 && out[len - 1] == '/' && !(absolute && len == 1))
               len--;
            out[len] = '\0';
         }
         /* else: '..' at/above root is dropped (absolute) or kept-as-root */
         continue;
      }

      /* Push a separator before this component when one is needed. */
      if (len > 0 && out[len - 1] != '/')
      {
         if (len + 1 >= out_n)
            break;
         out[len++] = '/';
      }
      if (depth < (int)(sizeof(starts) / sizeof(starts[0])))
         starts[depth++] = len;
      if (len + seglen >= out_n)
         break;
      memcpy(out + len, seg, seglen);
      len += seglen;
      out[len] = '\0';
   }
   if (len == 0 && out_n > 0)
   {
      out[0] = absolute ? '/' : '.';
      out[1] = '\0';
   }
}

/* Returns 1 iff `norm` points into an external file-based agent-memory store:
 * Claude Code's per-project auto-memory dir
 * ("~/.claude/projects/<slug>/memory/..." incl. its MEMORY.md index). Matches
 * the "/memory" component itself and anything under it. */
static int attn_path_is_external_agent_memory(const char *norm)
{
   const char *m = norm ? strstr(norm, "/.claude/projects/") : NULL;
   if (!m)
      return 0;
   const char *mem = strstr(m + 18, "/memory"); /* 18 = strlen("/.claude/projects/") */
   if (!mem)
      return 0;
   return mem[7] == '\0' || mem[7] == '/';
}

/* True when `cmd` contains an output redirect that actually lands somewhere
 * ('>' / '>>'), ignoring pure-discard ("> /dev/null") and fd-dup ("2>&1")
 * forms so a read like `cat f 2>/dev/null` is not misread as a write. */
static int cmd_has_real_redirect(const char *cmd)
{
   for (const char *p = cmd ? strchr(cmd, '>') : NULL; p; p = strchr(p + 1, '>'))
   {
      const char *q = p + 1;
      if (*q == '>')
         q++;
      if (*q == '&')
      {
         q++;
         if (isdigit((unsigned char)*q))
            continue; /* fd dup, e.g. 2>&1 */
      }
      while (*q == ' ' || *q == '\t')
         q++;
      if (strncmp(q, "/dev/null", 9) == 0)
         continue;
      return 1;
   }
   return 0;
}

/* True when `tok` appears in `cmd` at a word START (preceded by whitespace,
 * start-of-string, or a shell separator) — the right side is unconstrained so
 * "python" matches "python3" and "node" matches "nodejs". Over-matching is the
 * fail-closed direction here. */
static int cmd_has_word_prefix(const char *cmd, const char *tok)
{
   size_t n = strlen(tok);
   for (const char *p = cmd; (p = strstr(p, tok)) != NULL; p += n)
   {
      char l = (p == cmd) ? ' ' : p[-1];
      if (l == ' ' || l == '\t' || l == '\n' || l == ';' || l == '|' || l == '&' || l == '(' ||
          l == '`' || l == '$')
         return 1;
   }
   return 0;
}

/* True if `cmd` plausibly writes files: a real output redirect, an in-place
 * editor, a file-moving tool, or an interpreter (which can write anything).
 * Conservative substring matching, same spirit as bash_is_hard(): a false
 * positive blocks with a clear redirect message; a false negative would let a
 * memory write slip through. */
static int bash_cmd_can_write(const char *cmd)
{
   if (!cmd || !cmd[0])
      return 0;
   if (cmd_has_real_redirect(cmd))
      return 1;
   static const char *toks[] = {
       "tee",  "sed -i", "sed --in-place", "perl -i", "awk -i",  "cp",    "mv",
       "rm",   "touch",  "truncate",       "shred",   "install", "rsync", "dd",
       "ln",   "chmod",  "chown",          "mkdir",   "python",  "perl",  "ruby",
       "node", "php",    "xargs",          "sh -c",   "bash -c", NULL};
   for (int i = 0; toks[i]; i++)
      if (strchr(toks[i], ' ') ? strstr(cmd, toks[i]) != NULL : cmd_has_word_prefix(cmd, toks[i]))
         return 1;
   return 0;
}

/* True when a writing Bash command names an absolute path inside a Git
 * repository (used so a non-Git cwd never attests `client_non_git_workspace`
 * for a command reaching into a Git checkout). */
static int attn_bash_targets_git_repo(const char *bash_cmd, const char *cwd)
{
   if (!bash_cmd || !bash_cmd[0])
      return 0;
   if (!bash_cmd_can_write(bash_cmd))
      return 0;

   static const char *const chdirs[] = {"cd ", "pushd ", NULL};
   for (int i = 0; chdirs[i]; i++)
   {
      const char *p = bash_cmd;
      size_t toklen = strlen(chdirs[i]);
      while ((p = strstr(p, chdirs[i])) != NULL)
      {
         int at_cmd_start = (p == bash_cmd);
         if (!at_cmd_start)
         {
            const char *b = p - 1;
            while (b > bash_cmd && (*b == ' ' || *b == '\t'))
               b--;
            at_cmd_start = (*b == ';' || *b == '&' || *b == '|' || *b == '\n' || *b == '(');
         }
         const char *arg = p + toklen;
         p = arg;
         if (!at_cmd_start)
            continue;
         while (*arg == ' ' || *arg == '\t' || *arg == '\'' || *arg == '"')
            arg++;
         if (*arg != '/')
            continue;
         char path[2048];
         size_t n = 0;
         while (arg[n] && n + 1 < sizeof(path) && arg[n] != ' ' && arg[n] != '\t' &&
                arg[n] != ';' && arg[n] != '&' && arg[n] != '|' && arg[n] != '\'' &&
                arg[n] != '"' && arg[n] != '\n')
         {
            path[n] = arg[n];
            n++;
         }
         path[n] = '\0';
         char norm[2048];
         attn_lexical_normalize(path, norm, sizeof(norm));
         if (!worktree_scope_non_git(cwd, norm))
            return 1;
      }
   }

   for (const char *q = strchr(bash_cmd, '>'); q; q = strchr(q + 1, '>'))
   {
      const char *t = q + 1;
      if (*t == '>')
         t++;
      if (*t == '&')
         continue;
      while (*t == ' ' || *t == '\t' || *t == '\'' || *t == '"')
         t++;
      if (*t != '/')
         continue;
      if (strncmp(t, "/dev/null", 9) == 0)
         continue;
      char path[2048];
      size_t n = 0;
      while (t[n] && n + 1 < sizeof(path) && t[n] != ' ' && t[n] != '\t' && t[n] != ';' &&
             t[n] != '&' && t[n] != '|' && t[n] != '\'' && t[n] != '"' && t[n] != '\n')
      {
         path[n] = t[n];
         n++;
      }
      path[n] = '\0';
      char norm[2048];
      attn_lexical_normalize(path, norm, sizeof(norm));
      if (!worktree_scope_non_git(cwd, norm))
         return 1;
   }

   static const char *const target_verbs[] = {"tee", "truncate", "touch",   "mkdir",
                                              "rm",  "shred",    "install", NULL};
   for (int i = 0; target_verbs[i]; i++)
   {
      if (!cmd_has_word_prefix(bash_cmd, target_verbs[i]) && !strstr(bash_cmd, target_verbs[i]))
         continue;
      const char *p = strstr(bash_cmd, target_verbs[i]);
      while (p)
      {
         const char *a = p + strlen(target_verbs[i]);
         while (*a && *a != ';' && *a != '|' && *a != '\n' && !(*a == '&' && a[1] == '&'))
         {
            while (*a == ' ' || *a == '\t' || *a == '\'' || *a == '"')
               a++;
            if (*a == '/')
            {
               char path[2048];
               size_t n = 0;
               while (a[n] && n + 1 < sizeof(path) && a[n] != ' ' && a[n] != '\t' && a[n] != ';' &&
                      a[n] != '&' && a[n] != '|' && a[n] != '\'' && a[n] != '"' && a[n] != '\n')
               {
                  path[n] = a[n];
                  n++;
               }
               path[n] = '\0';
               char norm[2048];
               attn_lexical_normalize(path, norm, sizeof(norm));
               if (strncmp(norm, "/dev/null", 9) != 0 && !worktree_scope_non_git(cwd, norm))
                  return 1;
               a += n;
               continue;
            }
            while (*a && *a != ' ' && *a != '\t' && *a != ';' && *a != '|' && *a != '\n' &&
                   !(*a == '&' && a[1] == '&'))
               a++;
         }
         p = strstr(p + 1, target_verbs[i]);
      }
   }

   return 0;
}

/* External-memory decision (pure, testable). Returns 1 to BLOCK a tool call
 * that would WRITE the harness's file-based agent-memory store — directly
 * (a mutating file tool whose target resolves into the store) or via a Bash
 * command that names the store with write intent (the observed bypass:
 * `cat > .../memory/x.md`, `sed -i`, `python3 - <<EOF`). Reads stay free.
 * For Bash the RAW command text is scanned — the path may be smuggled through
 * a variable, but the literal store path has to appear somewhere for the
 * command to reach it in a fresh shell. */
int attn_external_memory_blocked(attn_op_t op, const char *tool_name, const char *file_path,
                                 const char *bash_cmd, const char *cwd)
{
   if (tool_name && strcmp(tool_name, "Bash") == 0)
   {
      const char *m = bash_cmd ? strstr(bash_cmd, ".claude/projects/") : NULL;
      if (!m || !strstr(m, "memory"))
         return 0;
      return bash_cmd_can_write(bash_cmd);
   }

   /* File-target tools: only mutating ops (Write/Edit/NotebookEdit classify
    * SOFT; Read never blocks). */
   if (op != ATTN_OP_SOFT && op != ATTN_OP_HARD)
      return 0;
   if (!file_path || !file_path[0])
      return 0;

   char joined[2048];
   if (file_path[0] == '/')
      snprintf(joined, sizeof(joined), "%s", file_path);
   else
      snprintf(joined, sizeof(joined), "%s/%s", cwd ? cwd : "", file_path);
   char norm[2048];
   attn_lexical_normalize(joined, norm, sizeof(norm));
   return attn_path_is_external_agent_memory(norm);
}

static void attn_normalize_target(const char *file_path, const char *cwd, char *out, size_t outsz)
{
   char joined[2048];
   if (file_path && file_path[0] == '/')
      snprintf(joined, sizeof(joined), "%s", file_path);
   else if (file_path && file_path[0])
      snprintf(joined, sizeof(joined), "%s/%s", cwd ? cwd : "", file_path);
   else
      snprintf(joined, sizeof(joined), "%s", cwd ? cwd : "");

   attn_lexical_normalize(joined, out, outsz);
}

int attn_tool_in_non_git_workspace(const char *cwd, const char *tool, const cJSON *input)
{
   static const char *const cwd_keys[] = {"workdir", "cwd", "working_dir", "working_directory",
                                          NULL};
   for (int i = 0; cwd_keys[i]; i++)
   {
      const char *value =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, cwd_keys[i]));
      if (value && value[0])
      {
         cwd = value;
         break;
      }
   }
   if (!worktree_scope_non_git(cwd, NULL))
      return 0;
   static const char *const path_keys[] = {"file_path",     "filePath",  "path",
                                           "notebook_path", "directory", NULL};
   for (int i = 0; path_keys[i]; i++)
   {
      const char *path =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, path_keys[i]));
      if (path && path[0])
      {
         char target[2048];
         attn_normalize_target(path, cwd, target, sizeof(target));
         if (!worktree_scope_non_git(cwd, target))
            return 0;
      }
   }
   if (attn_tool_is_shell(tool))
   {
      const char *command =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, "command"));
      if (!command)
         command = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(input, "cmd"));
      if (attn_bash_targets_git_repo(command, cwd))
         return 0;
   }
   return 1;
}

int handle_attention_guard(void)
{
   /* No env-var bypass. The guard must not be disableable by the agent it
    * guards — an LLM can trivially set an env var on any command, so a would-be
    * bypass has to be a deliberate OPERATOR action in config
    * (require_session_worktree: false / ingress_max_raw_scans), not an env var.
    * (Removed the former AIMEE_GUARD=0 escape hatch.) */
   char *stdin_data = read_stdin();
   cJSON *hook = stdin_data ? cJSON_Parse(stdin_data) : NULL;
   if (!hook)
   {
      free(stdin_data);
      return 0; /* malformed input — never block */
   }

   const char *tool = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hook, "tool_name"));
   char sid_buf[128], cwd_buf[4096];
   const char *sid = attn_hook_sid(hook, sid_buf, sizeof sid_buf);
   const char *payload_cwd = attn_hook_cwd(hook, cwd_buf, sizeof cwd_buf);
   cJSON *ti = cJSON_GetObjectItemCaseSensitive(hook, "tool_input");
   const char *bash_cmd =
       ti ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ti, "command")) : NULL;

   client_config_set_cache_enabled(1);
   if (client_config_workspace_contains(attn_tool_cwd(payload_cwd, ti)) == 0)
   {
      cJSON_Delete(hook);
      free(stdin_data);
      return 0;
   }

   if (!bash_cmd && ti)
      bash_cmd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ti, "cmd"));
   char discovery_reason[1024];
   if (attn_discovery_gate(tool, bash_cmd, sid, discovery_reason, sizeof(discovery_reason)) != 0)
   {
      fprintf(stderr, "aimee attention-guard: %s\n", discovery_reason);
      cJSON_Delete(hook);
      free(stdin_data);
      return 2;
   }

   if (attn_tool_is_shell(tool) && aimee_git_command(bash_cmd))
   {
      cJSON_Delete(hook);
      free(stdin_data);
      return 0;
   }

   long now_ts = (long)time(NULL);
   attn_op_t op = attn_classify(tool, bash_cmd);

   /* External-memory guard (operator ruling 2026-07-14, default ON via
    * require_aimee_memory): an agent must not author harness-local memory files
    * (~/.claude/projects/<slug>/memory/...) directly — memories go through
    * aimee's memory system. Checked BEFORE the harness-state carve-out in the
    * isolation guard below would allow the write, and inspects Bash command
    * text too, closing the observed cat/sed/python bypass around the file-tool
    * block. */
   if (attn_config_require_aimee_memory())
   {
      const char *mfp = NULL;
      if (ti)
      {
         const char *keys[] = {"file_path", "filePath", "path", "notebook_path"};
         for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]) && !mfp; k++)
            mfp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ti, keys[k]));
      }
      if (attn_external_memory_blocked(op, tool, mfp, bash_cmd, payload_cwd))
      {
         fprintf(stderr,
                 "aimee attention-guard: refusing a direct write to an external agent-memory "
                 "store (~/.claude/projects/<project>/memory/...). Durable memories must be "
                 "pushed to aimee's memory system, where they are indexed, recalled, and "
                 "audited: use `aimee memory store <key> \"<content>\" [--tier L2] [--kind "
                 "fact]` (recall via `aimee memory search` / the search_memory tool). Reading "
                 "the file store is still allowed. An operator may set require_aimee_memory: "
                 "false in aimee.yaml to disable this — there is no env-var bypass.\n");
         cJSON_Delete(hook);
         free(stdin_data);
         return 2;
      }
   }

   char path[1024];
   attn_log_path(sid, path, sizeof(path));
   cJSON *arr = attn_load(path);

   int exit_code = 0;

   if (op == ATTN_OP_RAW_SCAN)
   {
      /* The raw-scan cap is OPT-IN: ingress_max_raw_scans <= 0 (the default,
       * and what a thin-client host with no aimee.yaml sees) means the guard is
       * disabled, so raw scans flow freely. Only a positive cap is enforced —
       * after that many scans this session, redirect to the indexed tools. */
      int ingress_max_raw_scans = attn_config_ingress_max_raw_scans();
      if (ingress_max_raw_scans > 0)
      {
         int used = attn_raw_scan_count(arr, now_ts);
         if (used >= ingress_max_raw_scans)
         {
            fprintf(stderr,
                    "aimee attention-guard: this session has hit its raw-scan cap (%d). Aimee "
                    "indexes this repo — explore through it instead: " AIMEE_CODE_TOOL_FIND_SYMBOL
                    ", " AIMEE_CODE_TOOL_AST_GREP_SEARCH ", " AIMEE_CODE_TOOL_INDEX
                    " command=" AIMEE_CODE_INDEX_COMMAND_HYBRID ", or get_context_block. Raise "
                    "ingress_max_raw_scans in aimee.yaml to raise or lift the cap.\n",
                    ingress_max_raw_scans);
            exit_code = 2;
         }
         else
         {
            attn_record(arr, ATTN_RAW_SCAN_PATH, 1, now_ts);
         }
      }
   }
   else if (op == ATTN_OP_HARD && bash_cmd && bash_cmd[0])
   {
      /* Block if the destructive command mentions a high-attention path. */
      attn_record_t *recs = (attn_record_t *)calloc(ATTN_MAX_RECORDS, sizeof(*recs));
      if (!recs)
      {
         cJSON_Delete(arr);
         cJSON_Delete(hook);
         free(stdin_data);
         return 0;
      }
      int n = attn_records_from_json(arr, recs, ATTN_MAX_RECORDS);
      /* Dedup the paths we score so we don't repeat work. */
      for (int i = 0; i < n; i++)
      {
         const char *p = recs[i].path;
         if (!p || !p[0] || !strstr(bash_cmd, p))
            continue;
         if (attn_score(recs, n, p, now_ts) >= ATTN_HIGH_THRESHOLD)
         {
            fprintf(stderr,
                    "aimee attention-guard: blocked a destructive command targeting '%s', a "
                    "file this session has actively read/edited. Re-run with intent if this is "
                    "deliberate (the guard only blocks hard-destructive ops on high-attention "
                    "files).\n",
                    p);
            exit_code = 2;
            break;
         }
      }
      free(recs);
   }
   else if (ti)
   {
      /* Accrue attention for the touched file (Read / edit-class). */
      const char *keys[] = {"file_path", "filePath", "path", "notebook_path"};
      for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
      {
         const char *fp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ti, keys[k]));
         if (fp && fp[0])
            attn_record(arr, fp, attn_weight_for(op), now_ts);
      }
   }

   attn_save(path, arr, now_ts);
   cJSON_Delete(arr);
   cJSON_Delete(hook);
   free(stdin_data);
   return exit_code;
}
