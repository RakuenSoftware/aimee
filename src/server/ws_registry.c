/* ws_registry.c — deployment-global project-key registry + lifecycle lock.
 * See ws_registry.h and docs/proposals/pending/webchat-project-lifecycle.md. */
#include "ws_registry.h"
#include "modules/git/git_project.h" /* git_project_canonical_remote — git config is authoritative */
#include "log.h"
#include "util.h" /* safe_exec_capture_cwd_env_fd_timeout */
#include "modules/workspace/workspace_scope.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#define WSREG_REMOTE_MAX 1024
#define WSREG_VERSION    2

/* mkdir -p each component of `path` with mode 0700 (idempotent). */
static int mkdirs_0700(const char *path)
{
   char tmp[PATH_MAX];
   size_t n = strlen(path);
   if (n == 0 || n >= sizeof(tmp))
      return -1;
   memcpy(tmp, path, n + 1);
   for (char *p = tmp + 1; *p; p++)
   {
      if (*p == '/')
      {
         *p = '\0';
         if (mkdir(tmp, 0700) != 0 && errno != EEXIST)
            return -1;
         *p = '/';
      }
   }
   if (mkdir(tmp, 0700) != 0 && errno != EEXIST)
      return -1;
   return 0;
}

/* Resolve <environment_root>/<leaf> and mkdir the chain 0700. */
static int state_dir(const char *leaf, char *out, size_t cap)
{
   char base[PATH_MAX];
   if (ws_scope_environment_root(base, sizeof(base)) != 0)
      return -1;
   int n = snprintf(out, cap, "%s/%s", base, leaf);
   if (n < 0 || (size_t)n >= cap)
      return -1;
   return mkdirs_0700(out);
}

/* Entry filename for `ref`: '/' -> '%'. Both components are
 * ws_scope_name_valid ('%' is not in the alphabet), so this is injective. */
static int entry_name(const char *ref, char *out, size_t cap)
{
   size_t len = ref ? strlen(ref) : 0;
   if (!ws_scope_project_ref_valid(ref, len) || len >= cap)
      return -1;
   for (size_t i = 0; i <= len; i++)
      out[i] = (ref[i] == '/') ? '%' : ref[i];
   return 0;
}

int ws_reg_lock(const char *ref)
{
   char org[WS_REF_COMP_MAX + 1], repo[WS_REF_COMP_MAX + 1];
   if (ws_scope_ref_split(ref, org, sizeof(org), repo, sizeof(repo)) < 0)
      return -1;
   const char *first = org[0] ? org : repo;
   char dir[PATH_MAX], path[PATH_MAX];
   if (state_dir(".locks", dir, sizeof(dir)) != 0)
      return -1;
   int n = snprintf(path, sizeof(path), "%s/%s", dir, first);
   if (n < 0 || (size_t)n >= sizeof(path))
      return -1;
   int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
   if (fd < 0)
      return -1;
   if (flock(fd, LOCK_EX) != 0)
   {
      close(fd);
      return -1;
   }
   return fd;
}

/* Read an entry file: "2 <remote>\n". A v1 file is "1 <holders> <remote>\n";
 * it is still readable so an upgrade does not fail every lookup before the
 * startup rebuild rewrites the entry — the count is parsed and discarded, a
 * single environment being the only holder there can be. Returns 1 found,
 * 0 absent, -1 error. */
static int entry_read(const char *path, char *remote, size_t remote_cap)
{
   FILE *fp = fopen(path, "r");
   if (!fp)
      return errno == ENOENT ? 0 : -1;
   int ver = 0;
   char a[WSREG_REMOTE_MAX] = "", b[WSREG_REMOTE_MAX] = "";
   int rc = fscanf(fp, "%d %1023s %1023s", &ver, a, b);
   fclose(fp);
   const char *rem;
   if (rc == 2 && ver == WSREG_VERSION)
      rem = a;
   else if (rc == 3 && ver == 1)
      rem = b; /* legacy: a is the discarded holder count */
   else
      return -1;
   if (remote && remote_cap)
      snprintf(remote, remote_cap, "%s", rem);
   return 1;
}

/* Atomically write an entry file (tmp + fsync + rename). */
static int entry_write(const char *dir, const char *name, const char *remote)
{
   char tmp[PATH_MAX], final[PATH_MAX];
   if (snprintf(final, sizeof(final), "%s/%s", dir, name) >= (int)sizeof(final) ||
       snprintf(tmp, sizeof(tmp), "%s/.tmp-%s", dir, name) >= (int)sizeof(tmp))
      return -1;
   int fd = open(tmp, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
   if (fd < 0)
      return -1;
   char buf[WSREG_REMOTE_MAX + 32];
   int n = snprintf(buf, sizeof(buf), "%d %s\n", WSREG_VERSION, remote);
   if (n < 0 || n >= (int)sizeof(buf) || write(fd, buf, (size_t)n) != n || fsync(fd) != 0)
   {
      close(fd);
      unlink(tmp);
      return -1;
   }
   close(fd);
   if (rename(tmp, final) != 0)
   {
      unlink(tmp);
      return -1;
   }
   return 0;
}

static int entry_path(const char *ref, char *dir, size_t dir_cap, char *name, size_t name_cap,
                      char *path, size_t path_cap)
{
   if (state_dir(".registry", dir, dir_cap) != 0 || entry_name(ref, name, name_cap) != 0)
      return -1;
   int n = snprintf(path, path_cap, "%s/%s", dir, name);
   return (n < 0 || (size_t)n >= path_cap) ? -1 : 0;
}

int ws_reg_lookup(const char *ref, char *remote, size_t remote_cap)
{
   char dir[PATH_MAX], name[WS_REF_MAX + 1], path[PATH_MAX];
   if (entry_path(ref, dir, sizeof(dir), name, sizeof(name), path, sizeof(path)) != 0)
      return -1;
   return entry_read(path, remote, remote_cap);
}

int ws_reg_each(int (*fn)(const char *ref, void *ctx), void *ctx)
{
   char dir[PATH_MAX];
   if (!fn || state_dir(".registry", dir, sizeof(dir)) != 0)
      return -1;
   DIR *d = opendir(dir);
   if (!d)
      return errno == ENOENT ? 0 : -1;
   int visited = 0;
   struct dirent *e;
   while ((e = readdir(d)) != NULL)
   {
      /* Entry names are refs with '/' stored as '%'; skip dot files and the
       * temporaries entry_write leaves only across a crash. */
      if (e->d_name[0] == '.' || strlen(e->d_name) > WS_REF_MAX)
         continue;
      char ref[WS_REF_MAX + 1];
      size_t i = 0;
      for (; e->d_name[i]; i++)
         ref[i] = e->d_name[i] == '%' ? '/' : e->d_name[i];
      ref[i] = 0;
      if (!ws_scope_project_ref_valid(ref, i))
         continue;
      visited++;
      if (fn(ref, ctx))
         break;
   }
   closedir(d);
   return visited;
}

int ws_reg_register(const char *ref, const char *remote)
{
   if (!remote || !remote[0] || strlen(remote) >= WSREG_REMOTE_MAX || strchr(remote, ' ') ||
       strchr(remote, '\n'))
      return -1;
   char dir[PATH_MAX], name[WS_REF_MAX + 1], path[PATH_MAX];
   if (entry_path(ref, dir, sizeof(dir), name, sizeof(name), path, sizeof(path)) != 0)
      return -1;
   char cur_remote[WSREG_REMOTE_MAX];
   int found = entry_read(path, cur_remote, sizeof(cur_remote));
   if (found < 0)
      return -1;
   if (found == 1 && strcmp(cur_remote, remote) != 0)
      return 1;                           /* same key, different remote — caller 409s */
   return entry_write(dir, name, remote); /* idempotent for the same remote */
}

int ws_reg_unregister(const char *ref)
{
   char dir[PATH_MAX], name[WS_REF_MAX + 1], path[PATH_MAX];
   if (entry_path(ref, dir, sizeof(dir), name, sizeof(name), path, sizeof(path)) != 0)
      return -1;
   /* Idempotent: a resumed delete already removed the entry. */
   if (unlink(path) != 0 && errno != ENOENT)
      return -1;
   return 0;
}

/* The clone's own `git config remote.origin.url`, canonicalized. This is the
 * AUTHORITATIVE identity: a user-run `git remote set-url` is honored here.
 * Length-capped, argv-exec'd (no shell). 0 + out, or -1. */
static int git_config_remote(const char *proj_path, char *out, size_t cap)
{
   const char *argv[] = {"git", "-C", proj_path, "config", "--get", "remote.origin.url", NULL};
   extern char **environ;
   char *raw = NULL;
   int rc = safe_exec_capture_cwd_env_fd_timeout(argv, NULL, environ, &raw, 4096, 10000, -1, -1);
   if (rc != 0 || !raw || !raw[0])
   {
      free(raw);
      return -1;
   }
   raw[strcspn(raw, "\n")] = '\0';
   int crc = git_project_canonical_remote(raw, out, cap);
   free(raw);
   return crc;
}

/* Refresh a clone's .aimee/remote sidecar (fd-pinned, no symlink following;
 * creates .aimee when absent). Best-effort — a failed refresh keeps the old
 * sidecar and is logged by the caller via its return. */
static int sidecar_refresh(const char *proj_path, const char *remote)
{
   int pfd = open(proj_path, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
   if (pfd < 0)
      return -1;
   if (mkdirat(pfd, ".aimee", 0700) != 0 && errno != EEXIST)
   {
      close(pfd);
      return -1;
   }
   int afd = ws_scope_openat2_dir(pfd, ".aimee");
   close(pfd);
   if (afd < 0)
      return -1;
   int sfd = openat(afd, "remote", O_CREAT | O_TRUNC | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600);
   close(afd);
   if (sfd < 0)
      return -1;
   size_t rl = strlen(remote);
   int ok = write(sfd, remote, rl) == (ssize_t)rl && write(sfd, "\n", 1) == 1 && fsync(sfd) == 0;
   close(sfd);
   return ok ? 0 : -1;
}

/* Accumulate one published clone into the (already wiped) registry. The
 * identity comes from the clone's git config (authoritative), with the
 * sidecar refreshed to match; a clone whose remote is unreadable registers
 * under a per-ref unknown marker (delete treats UNKNOWN conservatively).
 * Returns 0, or -1 on a registry write failure (the caller fails the whole
 * rebuild — a partially-populated authoritative registry is worse than a
 * disabled surface). */
static int rebuild_add(const char *ref, const char *proj_path)
{
   char remote[WSREG_REMOTE_MAX];
   if (git_config_remote(proj_path, remote, sizeof(remote)) == 0)
      (void)sidecar_refresh(proj_path, remote); /* cache refresh; git config stays authoritative */
   else
   {
      aimee_log(LOG_WARN, "ws.registry",
                "rebuild: ref '%s' has no readable remote — registering as unknown", ref);
      snprintf(remote, sizeof(remote), "unknown://%s", ref);
   }
   int rc = ws_reg_register(ref, remote);
   if (rc == 1)
   {
      /* Same ref seen twice with different remotes. In one environment a ref
       * resolves to one directory, so this means a stale or hand-edited tree:
       * keep the first-seen remote and say so rather than silently rewriting
       * it. */
      aimee_log(LOG_WARN, "ws.registry",
                "rebuild: ref '%s' seen with divergent remotes — keeping first-seen", ref);
      return 0;
   }
   return rc == 0 ? 0 : -1;
}

/* Is `path` a published project dir (has a .git entry)? */
static int is_project_dir(const char *path)
{
   char g[PATH_MAX];
   if (snprintf(g, sizeof(g), "%s/.git", path) >= (int)sizeof(g))
      return 0;
   struct stat st;
   return lstat(g, &st) == 0;
}

int ws_reg_rebuild(void)
{
   char base[PATH_MAX], regdir[PATH_MAX];
   if (ws_scope_environment_root(base, sizeof(base)) != 0)
      return -1;
   if (state_dir(".registry", regdir, sizeof(regdir)) != 0)
      return -1;
   /* Wipe the registry; counts derive from published clones only. */
   DIR *rd = opendir(regdir);
   if (rd)
   {
      struct dirent *e;
      while ((e = readdir(rd)) != NULL)
      {
         if (e->d_name[0] == '.')
            continue;
         char p[PATH_MAX];
         if (snprintf(p, sizeof(p), "%s/%s", regdir, e->d_name) < (int)sizeof(p))
            unlink(p);
      }
      closedir(rd);
   }

   DIR *bd = opendir(base);
   if (!bd)
      return 0; /* fresh install: nothing to count */
   int failed = 0;
   struct dirent *lvl1;
   while ((lvl1 = readdir(bd)) != NULL)
   {
      if (lvl1->d_name[0] == '.' || !ws_scope_name_valid(lvl1->d_name))
         continue;
      char p1[PATH_MAX];
      if (snprintf(p1, sizeof(p1), "%s/%s", base, lvl1->d_name) >= (int)sizeof(p1))
         continue;
      struct stat st;
      if (lstat(p1, &st) != 0 || !S_ISDIR(st.st_mode))
         continue;
      if (is_project_dir(p1))
      {
         if (rebuild_add(lvl1->d_name, p1) != 0)
            failed = 1;
         continue;
      }
      /* Otherwise this may be an org directory; its children are projects. */
      DIR *od = opendir(p1);
      if (!od)
      {
         failed = 1;
         continue;
      }
      struct dirent *lvl2;
      while ((lvl2 = readdir(od)) != NULL)
      {
         if (lvl2->d_name[0] == '.' || !ws_scope_name_valid(lvl2->d_name))
            continue;
         char p2[PATH_MAX], ref[WS_REF_MAX + 1];
         if (snprintf(p2, sizeof(p2), "%s/%s", p1, lvl2->d_name) >= (int)sizeof(p2))
            continue;
         if (lstat(p2, &st) != 0 || !S_ISDIR(st.st_mode) || !is_project_dir(p2))
            continue;
         if (snprintf(ref, sizeof(ref), "%s/%s", lvl1->d_name, lvl2->d_name) >= (int)sizeof(ref))
            continue;
         if (rebuild_add(ref, p2) != 0)
            failed = 1;
      }
      closedir(od);
   }
   closedir(bd);
   return failed ? -1 : 0;
}

int ws_reg_resync(const char *ref)
{
   char org[WS_REF_COMP_MAX + 1], repo[WS_REF_COMP_MAX + 1];
   int comps = ws_scope_ref_split(ref, org, sizeof(org), repo, sizeof(repo));
   if (comps < 0)
      return -1;
   char base[PATH_MAX], dir[PATH_MAX], name[WS_REF_MAX + 1], path[PATH_MAX];
   if (ws_scope_environment_root(base, sizeof(base)) != 0 ||
       entry_path(ref, dir, sizeof(dir), name, sizeof(name), path, sizeof(path)) != 0)
      return -1;

   /* A single environment has at most one published clone at a ref. */
   char proj[PATH_MAX];
   int n = comps == 2 ? snprintf(proj, sizeof(proj), "%s/%s/%s", base, org, repo)
                      : snprintf(proj, sizeof(proj), "%s/%s", base, repo);
   if (n < 0 || (size_t)n >= sizeof(proj) || !is_project_dir(proj))
      return unlink(path) == 0 || errno == ENOENT ? 0 : -1;
   char remote[WSREG_REMOTE_MAX];
   if (git_config_remote(proj, remote, sizeof(remote)) == 0)
      (void)sidecar_refresh(proj, remote);
   else
      snprintf(remote, sizeof(remote), "unknown://%s", ref);
   return entry_write(dir, name, remote);
}

static pthread_mutex_t g_ready_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_ready = 0;

int ws_reg_ready(void)
{
   pthread_mutex_lock(&g_ready_mu);
   if (!g_ready)
   {
      if (ws_reg_rebuild() == 0)
         g_ready = 1;
      else
         aimee_log(LOG_ERROR, "ws.registry",
                   "registry rebuild failed — the webuser project surface stays disabled "
                   "(fail closed); it retries on the next request");
   }
   int r = g_ready;
   pthread_mutex_unlock(&g_ready_mu);
   return r;
}
