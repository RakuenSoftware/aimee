/* worktree_apply.c: replay delegate/child worktree changes back to parent worktree.
 *
 * Split out of workspace.c to keep workspace discovery/provisioning and
 * worktree change replay in separate translation units.
 */
#include "aimee.h"
#include "log.h"
#include <aimee/workspace/workspace.h>
#include "headers/platform_path.h"
#include "headers/util.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

static char *worktree_status_porcelain(const char *wt_path)
{
   if (!wt_path || !wt_path[0])
      return NULL;

   char *esc = shell_quote(wt_path);
   if (!esc)
      return NULL;
   char cmd[MAX_PATH_LEN * 2 + 128];
   /* Callers copy the listed paths one file at a time. Without
    * --untracked-files=all a new directory is a single "dir/" entry, which is
    * not a file, so everything inside it was dropped. */
   snprintf(cmd, sizeof(cmd), "git -C %s status --porcelain --untracked-files=all 2>/dev/null",
            esc);
   free(esc);

   int rc;
   char *status = run_cmd(cmd, &rc);
   if (rc != 0)
   {
      free(status);
      return NULL;
   }
   return status;
}

static int worktree_path_has_changes(const char *wt_path, const char *rel_path)
{
   if (!wt_path || !wt_path[0] || !rel_path || !rel_path[0])
      return 0;

   char *esc_wt = shell_quote(wt_path);
   char *esc_path = shell_quote(rel_path);
   if (!esc_wt || !esc_path)
   {
      free(esc_wt);
      free(esc_path);
      return 0;
   }

   char cmd[MAX_PATH_LEN * 3 + 128];
   snprintf(cmd, sizeof(cmd), "git -C %s status --porcelain -- %s 2>/dev/null", esc_wt, esc_path);
   free(esc_wt);
   free(esc_path);

   int rc;
   char *status = run_cmd(cmd, &rc);
   int dirty = (rc == 0 && status && status[0]);
   free(status);
   return dirty;
}

static int worktree_parse_status_line(const char *line, char *old_path, size_t old_len,
                                      char *new_path, size_t new_len, int *is_delete)
{
   if (!line || strlen(line) < 4 || !new_path || new_len == 0 || !is_delete)
      return -1;

   char x = line[0];
   char y = line[1];
   const char *path = line + 3;
   const char *arrow = strstr(path, " -> ");
   if (old_path && old_len > 0)
      old_path[0] = '\0';

   if (arrow)
   {
      if (old_path && old_len > 0)
      {
         size_t n = (size_t)(arrow - path);
         if (n >= old_len)
            n = old_len - 1;
         memcpy(old_path, path, n);
         old_path[n] = '\0';
      }
      snprintf(new_path, new_len, "%s", arrow + 4);
      *is_delete = 0;
   }
   else
   {
      snprintf(new_path, new_len, "%s", path);
      *is_delete = (x == 'D' || y == 'D');
   }

   return new_path[0] ? 0 : -1;
}

static int workspace_mkdir_parent(const char *path)
{
   if (!path || !path[0])
      return -1;
   char parent[MAX_PATH_LEN * 2];
   snprintf(parent, sizeof(parent), "%s", path);
   char *slash = strrchr(parent, '/');
   if (!slash)
      return 0;
   *slash = '\0';
   return platform_mkdir_p(parent, 0755);
}

static int workspace_copy_file(const char *src_path, const char *dst_path)
{
   FILE *in = fopen(src_path, "rb");
   if (!in)
      return -1;
   if (workspace_mkdir_parent(dst_path) != 0)
   {
      fclose(in);
      return -1;
   }
   FILE *out = fopen(dst_path, "wb");
   if (!out)
   {
      fclose(in);
      return -1;
   }

   char buf[16384];
   int rc = 0;
   for (;;)
   {
      size_t n = fread(buf, 1, sizeof(buf), in);
      if (n > 0 && fwrite(buf, 1, n, out) != n)
      {
         rc = -1;
         break;
      }
      if (n < sizeof(buf))
      {
         if (ferror(in))
            rc = -1;
         break;
      }
   }

   struct stat st;
   if (rc == 0 && stat(src_path, &st) == 0)
      (void)chmod(dst_path, st.st_mode & 0777);

   if (fclose(out) != 0)
      rc = -1;
   fclose(in);
   return rc;
}

/* Copy uncommitted changes from src_wt into dst_wt.
 * Reads git status --porcelain from src_wt and applies each modified, added,
 * untracked, renamed, or deleted path to the corresponding path under dst_wt.
 * Returns count of files applied, 0 if no changes, -1 on error, including when
 * any changed file could not be copied: a partial copy is not a success. */
int worktree_apply_changes_to_parent(const char *src_wt, const char *dst_wt)
{
   if (!src_wt || !dst_wt || !src_wt[0] || !dst_wt[0])
      return -1;

   char *status = worktree_status_porcelain(src_wt);
   if (!status)
      return -1;
   if (!status[0])
   {
      free(status);
      return 0;
   }

   int count = 0;
   int failed = 0;
   char *line = status;
   while (*line)
   {
      char *eol = strchr(line, '\n');
      if (eol)
         *eol = '\0';

      if (strlen(line) >= 4)
      {
         char old_path[MAX_PATH_LEN * 2];
         char rel_path[MAX_PATH_LEN * 2];
         int is_delete = 0;
         if (worktree_parse_status_line(line, old_path, sizeof(old_path), rel_path,
                                        sizeof(rel_path), &is_delete) == 0)
         {
            if (old_path[0])
            {
               char dst_old_path[MAX_PATH_LEN * 2];
               snprintf(dst_old_path, sizeof(dst_old_path), "%s/%s", dst_wt, old_path);
               if (unlink(dst_old_path) == 0)
                  count++;
            }

            char src_path[MAX_PATH_LEN * 2];
            char dst_path[MAX_PATH_LEN * 2];
            snprintf(src_path, sizeof(src_path), "%s/%s", src_wt, rel_path);
            snprintf(dst_path, sizeof(dst_path), "%s/%s", dst_wt, rel_path);

            if (is_delete)
            {
               if (unlink(dst_path) == 0 || errno == ENOENT)
                  count++;
            }
            else if (workspace_copy_file(src_path, dst_path) == 0)
            {
               count++;
            }
            else
            {
               LOG_WARN("workspace", "could not copy delegate change %s to %s", src_path, dst_path);
               failed = 1;
            }
         }
      }

      line = eol ? eol + 1 : line + strlen(line);
   }

   free(status);
   return failed ? -1 : count;
}

/* Byte-for-byte file comparison. Returns 1 only if both files open and have
 * identical contents; 0 on any difference or open failure. */
static int files_byte_identical(const char *a, const char *b)
{
   FILE *fa = fopen(a, "rb");
   FILE *fb = fopen(b, "rb");
   if (!fa || !fb)
   {
      if (fa)
         fclose(fa);
      if (fb)
         fclose(fb);
      return 0;
   }
   int same = 1;
   for (;;)
   {
      int ca = fgetc(fa);
      int cb = fgetc(fb);
      if (ca != cb)
      {
         same = 0;
         break;
      }
      if (ca == EOF)
         break;
   }
   fclose(fa);
   fclose(fb);
   return same;
}

int worktree_apply_delegate_changes_to_parent(const char *delegate_wt, const char *parent_wt,
                                              char *err, size_t err_len)
{
   if (err && err_len > 0)
      err[0] = '\0';
   if (!delegate_wt || !parent_wt || !delegate_wt[0] || !parent_wt[0])
   {
      if (err && err_len > 0)
         snprintf(err, err_len, "missing delegate or parent worktree path");
      return -1;
   }

   char *status = worktree_status_porcelain(delegate_wt);
   if (!status)
   {
      if (err && err_len > 0)
         snprintf(err, err_len, "failed to read delegate worktree status");
      return -1;
   }
   if (!status[0])
   {
      free(status);
      return 0;
   }

   char *line = status;
   while (*line)
   {
      char *eol = strchr(line, '\n');
      if (eol)
         *eol = '\0';

      char old_path[MAX_PATH_LEN * 2];
      char rel_path[MAX_PATH_LEN * 2];
      int is_delete = 0;
      if (worktree_parse_status_line(line, old_path, sizeof(old_path), rel_path, sizeof(rel_path),
                                     &is_delete) == 0)
      {
         /* The WIP-carry copies the parent's uncommitted files into the delegate
          * worktree, so they reappear in `git status` here even though the
          * delegate never touched them. Re-applying such a file collides with
          * the parent's own copy and aborts the whole apply-back, losing the
          * delegate's real work. A file whose delegate content is byte-identical
          * to the parent's current content is carried WIP, not a delegate change
          * -- skip the conflict check for it (copying it back is a harmless
          * no-op). A genuine conflict (delegate and parent changed the same file
          * differently) still differs in content and is still refused. */
         int carried = 0;
         if (!is_delete && rel_path[0])
         {
            char dpath[MAX_PATH_LEN * 2 + 2], ppath[MAX_PATH_LEN * 2 + 2];
            snprintf(dpath, sizeof(dpath), "%s/%s", delegate_wt, rel_path);
            snprintf(ppath, sizeof(ppath), "%s/%s", parent_wt, rel_path);
            carried = files_byte_identical(dpath, ppath);
         }
         if (!carried && ((old_path[0] && worktree_path_has_changes(parent_wt, old_path)) ||
                          worktree_path_has_changes(parent_wt, rel_path)))
         {
            if (err && err_len > 0)
               snprintf(err, err_len,
                        "refusing to apply delegate changes over existing parent change: %s",
                        old_path[0] ? old_path : rel_path);
            free(status);
            return -1;
         }
      }

      line = eol ? eol + 1 : line + strlen(line);
   }
   free(status);

   int applied = worktree_apply_changes_to_parent(delegate_wt, parent_wt);
   if (applied < 0 && err && err_len > 0)
      snprintf(err, err_len, "failed to copy delegate changes into parent worktree");
   return applied;
}

int worktree_apply_delegate_changes_checked(const char *delegate_wt, const char *parent_hint,
                                            const char *launch_head, int *applied,
                                            char *parent_root, size_t parent_root_len, char *err,
                                            size_t err_len)
{
   char root[MAX_PATH_LEN] = "";
   if (applied)
      *applied = -1;
   if (err && err_len > 0)
      err[0] = '\0';
   if (parent_root && parent_root_len > 0)
      parent_root[0] = '\0';
   /* Resolve the parent root to the worktree that actually launched the
    * delegate, not the main repository. git_repo_root() collapses a linked
    * worktree to the main checkout (parent of the common .git dir); using it
    * here would (a) compare launch_head against the wrong worktree's HEAD,
    * producing a false "parent HEAD changed" refusal, and (b) apply delegate
    * changes into the main checkout instead of the session worktree. The
    * delegate's launch_head is captured against the session worktree, so the
    * apply target must be the same worktree. --show-toplevel resolves to the
    * current worktree (identical to git_repo_root in a non-worktree checkout). */
   if (parent_hint && parent_hint[0])
   {
      char top_cmd[MAX_PATH_LEN + 96];
      int top_rc = 0;
      snprintf(top_cmd, sizeof(top_cmd), "git -C '%s' rev-parse --show-toplevel 2>/dev/null",
               parent_hint);
      char *top = run_cmd(top_cmd, &top_rc);
      if (top_rc == 0 && top && top[0])
      {
         top[strcspn(top, "\r\n")] = '\0';
         snprintf(root, sizeof(root), "%s", top);
      }
      else
      {
         snprintf(root, sizeof(root), "%s", parent_hint);
      }
      free(top);
   }
   if (!root[0])
   {
      snprintf(err, err_len, "cannot apply changes; parent worktree root is unavailable");
      return -1;
   }
   if (parent_root && parent_root_len > 0)
      snprintf(parent_root, parent_root_len, "%s", root);
   if (launch_head && launch_head[0])
   {
      char cmd[MAX_PATH_LEN + 96];
      int rc = 0;
      snprintf(cmd, sizeof(cmd), "git -C '%s' rev-parse --verify HEAD 2>/dev/null", root);
      char *head = run_cmd(cmd, &rc);
      if (rc != 0 || !head)
      {
         free(head);
         snprintf(err, err_len, "cannot verify parent HEAD before applying delegate changes");
         return -1;
      }
      head[strcspn(head, "\r\n")] = '\0';
      int changed = strcmp(head, launch_head) != 0;
      free(head);
      if (changed)
      {
         snprintf(err, err_len,
                  "refusing to apply changes because parent HEAD changed during delegation");
         return -1;
      }
   }
   int n = worktree_apply_delegate_changes_to_parent(delegate_wt, root, err, err_len);
   if (n < 0)
   {
      if (err && err_len > 0 && !err[0])
         snprintf(err, err_len, "failed to apply changes to parent worktree");
      return -1;
   }
   if (applied)
      *applied = n;
   return 0;
}
