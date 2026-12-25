/* test_client_session_worktree.c: unit tests for thin-client session-id
 * rendezvous (`client_session_id_publish`). */
#include "client_session_worktree.h"
#include "platform_test_util.h"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif

static char g_tmp_root[512];

static int shell(const char *fmt, ...)
{
   char cmd[4096];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(cmd, sizeof cmd, fmt, ap);
   va_end(ap);
   return system(cmd);
}

static void read_published(const char *home, pid_t pid, char *out, size_t cap)
{
   out[0] = '\0';
   char path[4200];
   snprintf(path, sizeof path, "%s/session-ppid-%d", home, (int)pid);
   FILE *f = fopen(path, "r");
   if (!f)
      return;
   if (fgets(out, (int)cap, f))
      out[strcspn(out, "\r\n")] = '\0';
   fclose(f);
}

static void test_publish_reaches_the_parent(void)
{
   char home[4200];
   snprintf(home, sizeof home, "%s/publish-home", g_tmp_root);
   shell("mkdir -p '%s'", home);

   pid_t child = fork();
   assert(child >= 0);
   if (child == 0)
      _exit(client_session_id_publish("host-sid-first", home) == 0 ? 0 : 1);
   int status = 1;
   waitpid(child, &status, 0);
   assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

   char got[128];
   read_published(home, getpid(), got, sizeof got);
   assert(strcmp(got, "host-sid-first") == 0);

   /* Authoritative overwrite on resume / new host session. */
   child = fork();
   assert(child >= 0);
   if (child == 0)
      _exit(client_session_id_publish("host-sid-second", home) == 0 ? 0 : 1);
   status = 1;
   waitpid(child, &status, 0);
   assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

   read_published(home, getpid(), got, sizeof got);
   assert(strcmp(got, "host-sid-second") == 0);
   printf("  PASS: publish reaches the parent and overwrites\n");
}

static void test_publish_rejects_unusable_ids(void)
{
   char home[4200];
   snprintf(home, sizeof home, "%s/publish-home-bad", g_tmp_root);
   shell("mkdir -p '%s'", home);

   assert(client_session_id_publish(NULL, home) == -1);
   assert(client_session_id_publish("", home) == -1);
   assert(client_session_id_publish("../escape", home) == -1);
   assert(client_session_id_publish("line1\nline2", home) == -1);
   assert(client_session_id_publish("valid-id", "") == -1);
   printf("  PASS: publish refuses ids it cannot name a file for\n");
}

#if defined(__linux__)
static void test_publish_walks_past_the_shell_to_the_host(void)
{
   char home[4200];
   snprintf(home, sizeof home, "%s/publish-home-walk", g_tmp_root);
   shell("mkdir -p '%s'", home);

   pid_t host = fork();
   assert(host >= 0);
   if (host == 0)
   {
      prctl(PR_SET_NAME, "claude", 0, 0, 0);
      pid_t sh = fork();
      if (sh == 0)
      {
         prctl(PR_SET_NAME, "sh", 0, 0, 0);
         pid_t hook = fork();
         if (hook == 0)
            _exit(client_session_id_publish("host-assigned-sid", home) == 0 ? 0 : 1);
         int st = 1;
         waitpid(hook, &st, 0);
         _exit(WIFEXITED(st) ? WEXITSTATUS(st) : 1);
      }
      int st = 1;
      waitpid(sh, &st, 0);
      _exit(WIFEXITED(st) ? WEXITSTATUS(st) : 1);
   }
   int status = 1;
   waitpid(host, &status, 0);
   assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

   char got[128];
   read_published(home, host, got, sizeof got);
   assert(strcmp(got, "host-assigned-sid") == 0);
   printf("  PASS: publish walks past the shell and names the host\n");
}

static void test_publish_stops_at_the_host(void)
{
   char home[4200];
   snprintf(home, sizeof home, "%s/publish-home-stop", g_tmp_root);
   shell("mkdir -p '%s'", home);

   pid_t host = fork();
   assert(host >= 0);
   if (host == 0)
   {
      prctl(PR_SET_NAME, "claude", 0, 0, 0);
      pid_t hook = fork();
      if (hook == 0)
         _exit(client_session_id_publish("host-assigned-sid", home) == 0 ? 0 : 1);
      int st = 1;
      waitpid(hook, &st, 0);
      _exit(WIFEXITED(st) ? WEXITSTATUS(st) : 1);
   }
   int status = 1;
   waitpid(host, &status, 0);
   assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);

   char got[128];
   read_published(home, getpid(), got, sizeof got);
   assert(got[0] == '\0');
   printf("  PASS: publish stops at the host, not above it\n");
}
#endif /* __linux__ */

int main(void)
{
   printf("client session-id rendezvous\n");
   snprintf(g_tmp_root, sizeof g_tmp_root, "%s/aimee-csw-test-%d", platform_tmpdir(),
            (int)getpid());
   shell("rm -rf '%s' && mkdir -p '%s'", g_tmp_root, g_tmp_root);

   test_publish_reaches_the_parent();
   test_publish_rejects_unusable_ids();
#if defined(__linux__)
   test_publish_walks_past_the_shell_to_the_host();
   test_publish_stops_at_the_host();
#endif

   shell("rm -rf '%s'", g_tmp_root);
   printf("all client session-id tests passed\n");
   return 0;
}
