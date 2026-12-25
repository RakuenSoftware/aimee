/* test_attention_guard.c: unit tests for the P3 attention-guard pure helpers
 * (scoring with recency decay, op classification, kind weights) plus
 * functional tests of raw-scan enforcement, discovery gating, non-git
 * workspace detection, and the external-memory guard. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "cli_attention_guard.h"
#include "aimee_git_command.h"
#include "client_config.h"
#include "platform_test_util.h" /* platform_tmpdir: honour TMPDIR, do not leak into /tmp */

/* Stubs/fakes for handle_attention_guard's deps. read_stdin + aimee_home are
 * driven by the functional tests below via these globals. */
static const char *g_stdin_json = NULL;
static char g_home[256] = "";
static int g_ingress_max_raw_scans;
static int g_require_aimee_memory = 1;
static const char *g_workspaces;

static cJSON *test_config_value(const char *key)
{
   if (!strcmp(key, "workspaces"))
      return g_workspaces ? cJSON_Parse(g_workspaces) : NULL;
   if (!strcmp(key, "ingress_max_raw_scans"))
      return cJSON_CreateNumber(g_ingress_max_raw_scans);
   if (!strcmp(key, "require_aimee_memory"))
      return cJSON_CreateBool(g_require_aimee_memory);
   return NULL;
}

char *read_stdin(void)
{
   return g_stdin_json ? strdup(g_stdin_json) : NULL;
}
const char *aimee_home(void)
{
   return g_home[0] ? g_home : platform_tmpdir();
}
int platform_mkdir_p(const char *path, int mode)
{
   char buf[512];
   snprintf(buf, sizeof(buf), "%s", path);
   for (char *p = buf + 1; *p; p++)
   {
      if (*p == '/')
      {
         *p = '\0';
         mkdir(buf, (mode_t)mode);
         *p = '/';
      }
   }
   mkdir(buf, (mode_t)mode);
   return 0;
}

static void test_classify(void)
{
   assert(attn_classify("Read", NULL) == ATTN_OP_READ);
   assert(attn_classify("Edit", NULL) == ATTN_OP_SOFT);
   assert(attn_classify("Write", NULL) == ATTN_OP_SOFT);
   assert(attn_classify("MultiEdit", NULL) == ATTN_OP_SOFT);
   assert(attn_classify("NotebookEdit", NULL) == ATTN_OP_SOFT);
   assert(attn_classify("Bash", "rm -rf src/x.c") == ATTN_OP_HARD);
   assert(attn_classify("Bash", "rm -fr build") == ATTN_OP_HARD);
   assert(attn_classify("Bash", "truncate -s0 log") == ATTN_OP_HARD);
   assert(attn_classify("Bash", "shred secret") == ATTN_OP_HARD);
   assert(attn_classify("Bash", ": > file") == ATTN_OP_HARD);
   assert(attn_classify("Bash", "grep -R symbol .") == ATTN_OP_RAW_SCAN);
   assert(attn_classify("Bash", "rg --files") == ATTN_OP_RAW_SCAN);
   assert(attn_classify("Bash", "find . -name '*.c'") == ATTN_OP_RAW_SCAN);
   assert(attn_classify("Bash", "rm stale.txt") == ATTN_OP_SOFT);  /* non-recursive */
   assert(attn_classify("Bash", "echo hi > out") == ATTN_OP_SOFT); /* redirect overwrite */
   assert(attn_classify("Bash", "ls -la") == ATTN_OP_READ);
   assert(attn_classify("Grep", NULL) == ATTN_OP_RAW_SCAN);
   assert(attn_classify("Glob", NULL) == ATTN_OP_RAW_SCAN);
   assert(attn_classify(NULL, NULL) == ATTN_OP_READ);
   assert(attn_is_raw_scan("Bash", "grep -r TODO src") == 1);
   assert(attn_is_raw_scan("Bash", "grep TODO src/file.c") == 0);
   const char *shell_aliases[] = {"Bash", "terminal", "shell", "exec_command", "execute_command"};
   for (size_t i = 0; i < sizeof(shell_aliases) / sizeof(shell_aliases[0]); ++i)
   {
      assert(attn_is_raw_scan(shell_aliases[i], "grep -r TODO src") == 1);
      assert(attn_is_raw_scan(shell_aliases[i], "grep -r TODO src; touch result") == 0);
      assert(attn_is_raw_scan(shell_aliases[i], "rg --files | tee result") == 0);
      assert(attn_is_raw_scan(shell_aliases[i], "find . -delete") == 0);
      assert(attn_is_raw_scan(shell_aliases[i], "find . -de\"le\"te") == 0);
      assert(attn_is_raw_scan(shell_aliases[i], "find . -exec touch result") == 0);
      assert(attn_is_raw_scan(shell_aliases[i], "find . -fprint result") == 0);
   }
   printf("classify OK\n");
}

static void test_weight(void)
{
   assert(attn_weight_for(ATTN_OP_READ) == 2);
   assert(attn_weight_for(ATTN_OP_SOFT) == 8);
   assert(attn_weight_for(ATTN_OP_HARD) == 8);
   printf("weight OK\n");
}

static void test_score(void)
{
   long now = 1000000;
   attn_record_t recs[] = {
       {"a.c", 8, now},           /* fresh edit */
       {"b.c", 2, now},           /* fresh read */
       {"a.c", 2, now - 3600},    /* a read 1h ago -> decays to 1.0 */
       {"old.c", 8, now - 36000}, /* 10h ago -> 8 * 2^-10 ~ 0.0078 */
   };
   int n = (int)(sizeof(recs) / sizeof(recs[0]));

   double a = attn_score(recs, n, "a.c", now);
   assert(fabs(a - 9.0) < 0.001);
   assert(fabs(attn_score(recs, n, "b.c", now) - 2.0) < 0.001);
   assert(attn_score(recs, n, "b.c", now) >= ATTN_HIGH_THRESHOLD);
   assert(attn_score(recs, n, "old.c", now) < ATTN_HIGH_THRESHOLD);
   assert(attn_score(recs, n, "missing.c", now) == 0.0);
   assert(attn_score(NULL, 0, "x", now) == 0.0);
   printf("score OK\n");
}

#define RAW_SCAN_HOOK                                                                              \
   "{\"session_id\":\"agtest\",\"cwd\":\"/home/u/nonrepo\",\"tool_name\":\"Bash\","                \
   "\"tool_input\":{\"command\":\"grep -r TODO src\"}}"

static void write_config(const char *body)
{
   g_ingress_max_raw_scans = body && strstr(body, "ingress_max_raw_scans: 2") ? 2 : 0;
   g_require_aimee_memory = !(body && strstr(body, "require_aimee_memory: false"));
}

static void rm_path(const char *p)
{
   remove(p);
}

static void test_guard_enforcement(void)
{
   snprintf(g_home, sizeof(g_home), "%s/aimee_ag_test_%d", platform_tmpdir(), (int)getpid());
   mkdir(g_home, 0700);
   char logpath[400];
   snprintf(logpath, sizeof(logpath), "%s/.cache/attention/agtest.json", g_home);
   g_stdin_json = RAW_SCAN_HOOK;

   write_config(NULL);
   rm_path(logpath);
   assert(handle_attention_guard() == 0);
   assert(handle_attention_guard() == 0);

   write_config("ingress_max_raw_scans: 0\n");
   rm_path(logpath);
   assert(handle_attention_guard() == 0);

   write_config("ingress_max_raw_scans: 2\n");
   rm_path(logpath);
   assert(handle_attention_guard() == 0);
   assert(handle_attention_guard() == 0);
   assert(handle_attention_guard() == 2);

   setenv("AIMEE_GUARD", "0", 1);
   assert(handle_attention_guard() == 2);
   unsetenv("AIMEE_GUARD");

   rm_path(logpath);
   write_config(NULL);
   g_stdin_json = NULL;
   printf("enforcement OK\n");
}

static void test_required_discovery_activation(void)
{
   snprintf(g_home, sizeof(g_home), "%s/aimee_discovery_test_%d", platform_tmpdir(), (int)getpid());
   mkdir(g_home, 0700);
   char reason[1024];

   unsetenv("AIMEE_HOOK_TRANSPORT");
   assert(attn_discovery_gate("Bash", "ls", "legacy", reason, sizeof(reason)) == 0);

   setenv("AIMEE_HOOK_TRANSPORT", "cli", 1);
   setenv("AIMEE_CLI_PATH", "/opt/aimee/bin/aimee", 1);
   assert(attn_discovery_gate("Bash", "ls -la", "cli-session", reason, sizeof(reason)) == 2);
   assert(strstr(reason, "/opt/aimee/bin/aimee index investigate") != NULL);
   assert(attn_discovery_gate("Bash", "/opt/aimee/bin/aimee index investigate \"fix cache\"",
                              "cli-session", reason, sizeof(reason)) == 0);
   assert(attn_discovery_gate("Read", NULL, "cli-session", reason, sizeof(reason)) == 0);

   setenv("AIMEE_HOOK_TRANSPORT", "mcp", 1);
   assert(attn_discovery_gate("Read", NULL, "mcp-session", reason, sizeof(reason)) == 2);
   assert(attn_discovery_gate("mcp__aimee__index", "investigate", "mcp-session", reason,
                              sizeof(reason)) == 0);
   assert(attn_discovery_gate("Grep", NULL, "mcp-session", reason, sizeof(reason)) == 0);

   unsetenv("AIMEE_HOOK_TRANSPORT");
   unsetenv("AIMEE_CLI_PATH");
   char cmd[512];
   snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_home);
   system(cmd);
   printf("required discovery OK\n");
}

static void test_external_memory_decision(void)
{
   const char *mem = "/home/u/.claude/projects/-home-u-repo/memory/fact.md";
   const char *mem_idx = "/home/u/.claude/projects/-home-u-repo/memory/MEMORY.md";
   const char *state = "/home/u/.claude/projects/-home-u-repo/transcript.jsonl";
   const char *cwd = "/home/u/repo";

   assert(attn_external_memory_blocked(ATTN_OP_SOFT, "Write", mem, NULL, cwd) == 1);
   assert(attn_external_memory_blocked(ATTN_OP_SOFT, "Edit", mem_idx, NULL, cwd) == 1);
   assert(attn_external_memory_blocked(ATTN_OP_HARD, "Bash", NULL,
                                       "rm -rf /home/u/.claude/projects/p/memory", cwd) == 1);

   assert(attn_external_memory_blocked(ATTN_OP_READ, "Read", mem, NULL, cwd) == 0);
   assert(attn_external_memory_blocked(ATTN_OP_READ, "Bash", NULL,
                                       "grep -n hook /home/u/.claude/projects/p/memory/MEMORY.md",
                                       cwd) == 0);
   assert(attn_external_memory_blocked(ATTN_OP_READ, "Bash", NULL,
                                       "cat /home/u/.claude/projects/p/memory/m.md 2>/dev/null",
                                       cwd) == 0);

   assert(attn_external_memory_blocked(ATTN_OP_SOFT, "Write", state, NULL, cwd) == 0);
   assert(attn_external_memory_blocked(ATTN_OP_SOFT, "Write", "/home/u/repo/src/memory/x.c", NULL,
                                       cwd) == 0);

   assert(attn_external_memory_blocked(
              ATTN_OP_READ, "Bash", NULL,
              "MEMDIR=/home/u/.claude/projects/p/memory; cat > \"$MEMDIR/x.md\" <<'EOF'\nhi\nEOF",
              cwd) == 1);
   assert(attn_external_memory_blocked(
              ATTN_OP_READ, "Bash", NULL,
              "sed -i 's/a/b/' /home/u/.claude/projects/p/memory/MEMORY.md", cwd) == 1);
   assert(attn_external_memory_blocked(
              ATTN_OP_READ, "Bash", NULL,
              "python3 - <<'EOF'\nopen('/home/u/.claude/projects/p/memory/m.md','w')\nEOF",
              cwd) == 1);
   assert(attn_external_memory_blocked(
              ATTN_OP_SOFT, "Bash", NULL,
              "echo '- hook' >> /home/u/.claude/projects/p/memory/MEMORY.md", cwd) == 1);

   assert(attn_external_memory_blocked(ATTN_OP_SOFT, "Write",
                                       "/home/u/.claude/projects/p/logs/../memory/m.md", NULL,
                                       cwd) == 1);

   assert(attn_external_memory_blocked(ATTN_OP_SOFT, "Write", NULL, NULL, NULL) == 0);
   assert(attn_external_memory_blocked(ATTN_OP_SOFT, "Bash", NULL, NULL, NULL) == 0);
   printf("external-memory decision OK\n");
}

static void test_external_memory_enforcement(void)
{
   snprintf(g_home, sizeof(g_home), "%s/aimee_mem_test_%d", platform_tmpdir(), (int)getpid());
   mkdir(g_home, 0700);

#define WRITE_MEMORY_HOOK                                                                          \
   "{\"session_id\":\"memtest\",\"tool_name\":\"Write\",\"tool_input\":{\"file_path\":"            \
   "\"/home/u/.claude/projects/p/memory/fact.md\"}}"
#define BASH_MEMORY_HOOK                                                                           \
   "{\"session_id\":\"memtest\",\"tool_name\":\"Bash\",\"tool_input\":{\"command\":"               \
   "\"sed -i 's/a/b/' /home/u/.claude/projects/p/memory/MEMORY.md\"}}"
#define READ_MEMORY_HOOK                                                                           \
   "{\"session_id\":\"memtest\",\"tool_name\":\"Read\",\"tool_input\":{\"file_path\":"             \
   "\"/home/u/.claude/projects/p/memory/fact.md\"}}"

   write_config(NULL);
   g_stdin_json = WRITE_MEMORY_HOOK;
   assert(handle_attention_guard() == 2);

   g_stdin_json = BASH_MEMORY_HOOK;
   assert(handle_attention_guard() == 2);

   g_stdin_json = READ_MEMORY_HOOK;
   assert(handle_attention_guard() == 0);

   write_config("require_aimee_memory: false\n");
   g_stdin_json = WRITE_MEMORY_HOOK;
   assert(handle_attention_guard() == 0);
   g_stdin_json = BASH_MEMORY_HOOK;
   assert(handle_attention_guard() == 0);

   write_config(NULL);
   setenv("AIMEE_GUARD", "0", 1);
   g_stdin_json = WRITE_MEMORY_HOOK;
   assert(handle_attention_guard() == 2);
   unsetenv("AIMEE_GUARD");

   write_config(NULL);
   g_stdin_json = NULL;
   printf("external-memory enforcement OK\n");
}

static void test_non_git_document_work(void)
{
   char dir[256], hook[2048], path[512];
   snprintf(dir, sizeof(dir), "%s/aimee-doc-attn-XXXXXX", platform_tmpdir());
   assert(mkdtemp(dir));
   write_config(NULL);
   snprintf(hook, sizeof(hook),
            "{\"session_id\":\"documents\",\"cwd\":\"%s\",\"tool_name\":\"Write\","
            "\"tool_input\":{\"file_path\":\"reports/new/report.md\"}}",
            dir);
   g_stdin_json = hook;
   assert(handle_attention_guard() == 0);
   cJSON *input = cJSON_Parse("{\"file_path\":\"reports/new/report.md\"}");
   assert(attn_tool_in_non_git_workspace(dir, "Write", input) == 1);
   cJSON_Delete(input);

   snprintf(hook, sizeof(hook),
            "{\"session_id\":\"documents\",\"cwd\":\"%s\",\"tool_name\":\"Bash\","
            "\"tool_input\":{\"command\":\"mkdir -p %s/extracted\"}}",
            dir, dir);
   assert(handle_attention_guard() == 0);
   snprintf(path, sizeof(path), "%s/repo", dir);
   assert(mkdir(path, 0700) == 0);
   snprintf(path, sizeof(path), "%s/repo/.git", dir);
   assert(mkdir(path, 0700) == 0);
   snprintf(path, sizeof(path), "%s/repo/new/file.md", dir);
   input = cJSON_CreateObject();
   cJSON_AddStringToObject(input, "file_path", path);
   assert(attn_tool_in_non_git_workspace(dir, "Write", input) == 0);
   cJSON_Delete(input);

   input = cJSON_CreateObject();
   snprintf(hook, sizeof(hook), "mkdir -p %s/repo/new", dir);
   cJSON_AddStringToObject(input, "command", hook);
   assert(attn_tool_in_non_git_workspace(dir, "Bash", input) == 0);
   cJSON_Delete(input);

   snprintf(path, sizeof(path), "%s/repo/.git", dir);
   assert(rmdir(path) == 0);
   snprintf(path, sizeof(path), "%s/repo", dir);
   assert(rmdir(path) == 0);
   assert(rmdir(dir) == 0);
   g_stdin_json = NULL;
}

static void test_aimee_git_keeps_explicit_target(void)
{
   assert(aimee_git_command("/home/user/.local/bin/aimee git push repo='/other checkout'"));
   assert(!aimee_git_command("echo 'aimee git push'"));
   assert(!aimee_git_command("aimee git push; git push"));
   assert(!aimee_git_command("aimee git status $(touch file)"));
   assert(!aimee_git_command("aimee git status >file"));
   assert(aimee_git_command("cd /wt && /home/user/.local/bin/aimee git push"));
   assert(aimee_git_command("cd -- '/wt dir' && aimee git push && aimee git pr create base=main"));
   assert(aimee_git_command("aimee git verify && aimee git push"));
   assert(!aimee_git_command("cd /wt"));
   assert(!aimee_git_command("cd /wt && git push"));
   assert(!aimee_git_command("cd /wt && aimee git push && git push --force"));
   assert(!aimee_git_command("cd /wt & aimee git push"));
   assert(!aimee_git_command("cd /wt || aimee git push"));
   assert(!aimee_git_command("cd /wt && aimee git push &&"));
   assert(!aimee_git_command("cd -P /wt && aimee git push"));
   assert(!aimee_git_command("cd /a /b && aimee git push"));
   assert(!aimee_git_command("cd $HOME && aimee git push"));
   assert(aimee_git_command("aimee git commit message='a && b'"));
   assert(aimee_git_command("aimee git push 2>&1"));
   assert(aimee_git_command("cd /wt && aimee git push 2>&1"));
   assert(!aimee_git_command("aimee git push 2>file"));
   assert(!aimee_git_command("aimee git push 2>&1 >file"));
   assert(!aimee_git_command("cd /wt 2>&1 && aimee git push"));
}

static void test_unregistered_hooks_are_inert(void)
{
   g_workspaces = "[{\"path\":\"/registered\"}]";
   assert(client_config_workspace_contains("/registered/src") == 1);
   assert(client_config_workspace_contains("/registered-other") == 0);
   assert(client_config_workspace_contains("/unregistered") == 0);
   setenv("AIMEE_HOOK_TRANSPORT", "cli", 1);
   g_stdin_json = "{\"session_id\":\"outside\",\"cwd\":\"/registered\","
                  "\"tool_name\":\"Bash\",\"tool_input\":{\"workdir\":\"/"
                  "unregistered\",\"command\":\"git push\"}}";
   assert(handle_attention_guard() == 0);
   g_workspaces = "[]";
   assert(handle_attention_guard() == 0);
   g_workspaces = NULL;
   g_stdin_json = NULL;
   unsetenv("AIMEE_HOOK_TRANSPORT");
}

int main(void)
{
   client_config_set_provider(test_config_value);
   test_aimee_git_keeps_explicit_target();
   test_unregistered_hooks_are_inert();
   printf("attention_guard: ");
   test_classify();
   test_weight();
   test_score();
   test_guard_enforcement();
   test_required_discovery_activation();
   test_non_git_document_work();
   test_external_memory_decision();
   test_external_memory_enforcement();
   printf("all tests passed\n");
   return 0;
}
