/* client_session_worktree.c: thin-client session-id rendezvous.
 *
 * Client-side worktree provisioning and routing have been removed; this TU now
 * provides only the host session-id rendezvous (`session-ppid-<pid>`) so hooks
 * and `aimee mcp-serve` agree on the same session id. */
#include "client_session_worktree.h"
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

#ifndef _WIN32

#if defined(__linux__)
/* The parent of `pid`, or 0 when it cannot be read. Parsed from the END of
 * /proc/<pid>/stat: comm sits in field 2 wrapped in parentheses and may itself
 * contain spaces or ')', so everything before the LAST ") " is skipped rather
 * than tokenising from the front. */
static pid_t csw_parent_of(pid_t pid)
{
   char path[64];
   snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
   FILE *f = fopen(path, "r");
   if (!f)
      return 0;
   char buf[512];
   size_t n = fread(buf, 1, sizeof(buf) - 1, f);
   fclose(f);
   buf[n] = '\0';
   char *tail = strrchr(buf, ')');
   if (!tail || !tail[1])
      return 0;
   int ppid = 0;
   char state = 0;
   if (sscanf(tail + 1, " %c %d", &state, &ppid) != 2 || ppid <= 0)
      return 0;
   return (pid_t)ppid;
}

static int csw_comm_is(pid_t pid, const char *name)
{
   char path[64];
   snprintf(path, sizeof(path), "/proc/%d/comm", (int)pid);
   FILE *f = fopen(path, "r");
   if (!f)
      return 0;
   char buf[64] = "";
   if (!fgets(buf, sizeof(buf), f))
   {
      fclose(f);
      return 0;
   }
   fclose(f);
   buf[strcspn(buf, "\r\n")] = '\0';
   return strcmp(buf, name) == 0;
}
#endif /* __linux__ */

/* Write `sid` to <aimee_home>/session-ppid-<pid>. Authoritative: the caller
 * holds the id the HOST assigned, which outranks anything a peer minted for
 * itself, so this truncates rather than failing on an existing file. */
static void csw_publish_at(const char *home, pid_t pid, const char *sid)
{
   char path[4200];
   if (snprintf(path, sizeof(path), "%s/session-ppid-%d", home, (int)pid) >= (int)sizeof(path))
      return;
   int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
   if (fd < 0)
      return;
   size_t len = strlen(sid);
   ssize_t wrote = write(fd, sid, len);
   (void)wrote;
   close(fd);
}

int client_session_id_publish(const char *sid, const char *home)
{
   if (!sid || !sid[0] || !home || !home[0])
      return -1;
   /* Reject anything that could escape the filename or the file's one-line
    * contract; a session id is an opaque token from the host, not a path. */
   for (const char *p = sid; *p; p++)
      if (*p == '/' || *p == '\n' || *p == '\r' || (unsigned char)*p < 0x20)
         return -1;

   int published = 0;
   pid_t parent = getppid();
   if (parent > 1)
   {
      csw_publish_at(home, parent, sid);
      published++;
   }
#if defined(__linux__)
   /* Up to the host process, and no further. */
   pid_t pid = parent;
   for (int depth = 0; depth < 8 && pid > 1; depth++)
   {
      if (csw_comm_is(pid, "claude"))
      {
         if (pid != parent)
         {
            csw_publish_at(home, pid, sid);
            published++;
         }
         break;
      }
      pid = csw_parent_of(pid);
   }
#endif
   return published > 0 ? 0 : -1;
}

#else /* _WIN32 */

int client_session_id_publish(const char *sid, const char *home)
{
   (void)sid;
   (void)home;
   return -1;
}

#endif
