#include "config.h"
#include "platform_path.h"
#include "platform_process.h"
#include "platform_random.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#if !defined(_WIN32) && !defined(_WIN64)
#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>
#endif

static _Thread_local char g_session_override[128];
static _Thread_local int g_session_drop;

#if !defined(_WIN32) && !defined(_WIN64)
/* Best-effort bounded cleanup of dead-PID session-ppid-* files so long-lived
 * hosts do not accumulate hundreds of orphaned session markers over weeks. */
static void prune_stale_session_ppid_files(const char *dir, int live_ppid)
{
   DIR *d = opendir(dir);
   if (!d)
      return;
   time_t now = time(NULL);
   int removed = 0;
   struct dirent *e;
   while ((e = readdir(d)) != NULL && removed < 64)
   {
      if (strncmp(e->d_name, "session-ppid-", 13) != 0)
         continue;
      char *end = NULL;
      long pid = strtol(e->d_name + 13, &end, 10);
      if (!end || *end != '\0' || pid <= 1 || pid == (long)live_ppid)
         continue;
      char full[MAX_PATH_LEN];
      if ((size_t)snprintf(full, sizeof(full), "%s/%s", dir, e->d_name) >= sizeof(full))
         continue;
      struct stat st;
      if (stat(full, &st) != 0 || !S_ISREG(st.st_mode))
         continue;
      if (now >= st.st_mtime && (now - st.st_mtime) < 3600)
         continue;
      if (kill((pid_t)pid, 0) == -1 && errno == ESRCH)
      {
         if (unlink(full) == 0)
            removed++;
      }
   }
   closedir(d);
}
#endif

void session_id_refresh(void)
{
   if (!g_session_override[0])
      g_session_drop = 1;
}

const char *session_id(void)
{
   static _Thread_local char id[128];
   if (g_session_override[0])
      return g_session_override;
   if (g_session_drop)
      id[0] = 0, g_session_drop = 0;
   if (id[0])
      return id;
   int ppid = (int)platform_getppid();
   char path[MAX_PATH_LEN];
   if (ppid > 1)
   {
      snprintf(path, sizeof(path), "%s/session-ppid-%d", config_default_dir(), ppid);
      FILE *file = fopen(path, "r");
      if (file)
      {
         if (fgets(id, sizeof(id), file))
            id[strcspn(id, "\r\n ")] = 0;
         fclose(file);
         if (id[0])
            return id;
      }
   }
   unsigned char random[16];
   if (platform_random_bytes(random, sizeof(random)) != 0)
   {
      id[0] = '\0';
      return NULL;
   }
   snprintf(id, sizeof(id), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
            random[0], random[1], random[2], random[3], random[4], random[5], random[6], random[7],
            random[8], random[9], random[10], random[11], random[12], random[13], random[14],
            random[15]);
   if (ppid > 1)
   {
      const char *dir = config_default_dir();
      (void)platform_mkdir_p(dir, 0700);
      snprintf(path, sizeof(path), "%s/session-ppid-%d", dir, ppid);
      int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
      if (fd >= 0)
      {
         (void)write(fd, id, strlen(id));
         close(fd);
#if !defined(_WIN32) && !defined(_WIN64)
         prune_stale_session_ppid_files(dir, ppid);
#endif
      }
   }
   return id;
}

void session_id_set_override(const char *sid)
{
   snprintf(g_session_override, sizeof(g_session_override), "%s", sid ? sid : "");
}

void session_id_clear_override(void)
{
   g_session_override[0] = 0;
}

int session_id_override_active(void)
{
   return g_session_override[0] != 0;
}
