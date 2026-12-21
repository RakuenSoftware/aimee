/*
 * posix/sandbox.c: Linux namespace sandbox for tool execution.
 *
 * Delegates namespace isolation and mount/chroot lifecycle to
 * ouroboros/platform/sandbox.h, installing aimee-specific runtime bind mounts
 * and child environment hooks.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "sandbox.h"
#include "aimee_home.h"
#include "child_environment.h"
#include <ouroboros/platform/sandbox.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int sandbox_path_has_dir(const char *path_env, const char *dir)
{
   if (!path_env || !dir || !dir[0])
      return 0;
   size_t dir_len = strlen(dir);
   const char *p = path_env;
   while (*p)
   {
      const char *colon = strchr(p, ':');
      size_t len = colon ? (size_t)(colon - p) : strlen(p);
      if (len == dir_len && strncmp(p, dir, dir_len) == 0)
         return 1;
      if (!colon)
         break;
      p = colon + 1;
   }
   return 0;
}

static void sandbox_prepend_path_dir(char *path_buf, size_t path_cap, const char *dir)
{
   if (!path_buf || path_cap == 0 || !dir || dir[0] != '/' || sandbox_path_has_dir(path_buf, dir))
      return;
   char updated[8192];
   int n = path_buf[0] ? snprintf(updated, sizeof(updated), "%s:%s", dir, path_buf)
                       : snprintf(updated, sizeof(updated), "%s", dir);
   if (n > 0 && (size_t)n < sizeof(updated) && (size_t)n < path_cap)
      memcpy(path_buf, updated, (size_t)n + 1);
}

static int sandbox_dir_has_aimee(const char *dir)
{
   if (!dir || dir[0] != '/')
      return 0;
   char candidate[SANDBOX_MAX_PATH_LEN];
   int n = snprintf(candidate, sizeof(candidate), "%s/aimee", dir);
   return n > 0 && (size_t)n < sizeof(candidate) && access(candidate, X_OK) == 0;
}

static void aimee_prepare_child_path(void)
{
   char path_buf[8192];
   const char *old_path = getenv("PATH");
   snprintf(path_buf, sizeof(path_buf), "%s", old_path ? old_path : "");

   char exe[SANDBOX_MAX_PATH_LEN];
   ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
   if (n > 0)
   {
      exe[n] = '\0';
      char *slash = strrchr(exe, '/');
      if (slash && slash != exe)
      {
         *slash = '\0';
         sandbox_prepend_path_dir(path_buf, sizeof(path_buf), exe);
      }
   }

   const char *home = getenv("HOME");
   if (home && home[0])
   {
      char local_bin[SANDBOX_MAX_PATH_LEN];
      int hn = snprintf(local_bin, sizeof(local_bin), "%s/.local/bin", home);
      if (hn > 0 && (size_t)hn < sizeof(local_bin))
         sandbox_prepend_path_dir(path_buf, sizeof(path_buf), local_bin);
   }

   sandbox_prepend_path_dir(path_buf, sizeof(path_buf), "/usr/local/bin");
   if (path_buf[0])
      setenv("PATH", path_buf, 1);
}

static void aimee_extra_binds(const char *sandbox_root, ouro_sandbox_bind_fn bind_abs,
                              ouro_sandbox_bind_fn bind_parent, void *ctx)
{
   (void)ctx;
   bind_abs(sandbox_root, aimee_home());

   char exe[SANDBOX_MAX_PATH_LEN];
   ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
   if (n > 0)
   {
      exe[n] = '\0';
      bind_parent(sandbox_root, exe);
   }

   const char *path_env = getenv("PATH");
   if (path_env && path_env[0])
   {
      const char *p = path_env;
      while (*p)
      {
         const char *colon = strchr(p, ':');
         size_t len = colon ? (size_t)(colon - p) : strlen(p);
         if (len > 0 && p[0] == '/' && len < SANDBOX_MAX_PATH_LEN)
         {
            char dir[SANDBOX_MAX_PATH_LEN];
            memcpy(dir, p, len);
            dir[len] = '\0';
            if (sandbox_dir_has_aimee(dir))
               bind_abs(sandbox_root, dir);
         }
         if (!colon)
            break;
         p = colon + 1;
      }
   }

   const char *home = getenv("HOME");
   if (home && home[0])
   {
      char local_bin[SANDBOX_MAX_PATH_LEN];
      int hn = snprintf(local_bin, sizeof(local_bin), "%s/.local/bin", home);
      if (hn > 0 && (size_t)hn < sizeof(local_bin) && sandbox_dir_has_aimee(local_bin))
         bind_abs(sandbox_root, local_bin);
   }
   if (sandbox_dir_has_aimee("/usr/local/bin"))
      bind_abs(sandbox_root, "/usr/local/bin");

   const char *sock = getenv("AIMEE_SOCK");
   if (sock && sock[0])
      bind_parent(sandbox_root, sock);
}

static pthread_once_t g_hooks_once = PTHREAD_ONCE_INIT;

static void install_hooks_once(void)
{
   ouro_sandbox_hooks_t hooks = {
       .extra_binds = aimee_extra_binds,
       .extra_binds_ctx = NULL,
       .install_env = child_environment_install,
       .prepare_child_path = aimee_prepare_child_path,
       .tmp_prefix = "aimee-sandbox-",
   };
   ouro_sandbox_set_hooks(&hooks);
}

static void to_ouro_config(const sandbox_config_t *in, ouro_sandbox_config_t *out)
{
   memset(out, 0, sizeof(*out));
   if (!in)
      return;
   out->mode = (ouro_sandbox_mode_t)in->mode;
   out->child_environment = in->child_environment;
   out->child_environment_replace = in->child_environment_replace;
   out->network_isolated = in->network_isolated;
   out->allow_path_count = in->allow_path_count > OURO_SANDBOX_MAX_ALLOW_PATHS
                               ? OURO_SANDBOX_MAX_ALLOW_PATHS
                               : in->allow_path_count;
   for (int i = 0; i < out->allow_path_count; i++)
      snprintf(out->allow_paths[i], sizeof(out->allow_paths[i]), "%s", in->allow_paths[i]);
}

static sandbox_audit_hook_fn g_aimee_audit_hook = NULL;

static void audit_hook_bridge(const char *program, ouro_sandbox_mode_t mode, int network_isolated,
                              const char *verdict, const char *reason)
{
   if (g_aimee_audit_hook)
      g_aimee_audit_hook(program, (sandbox_mode_t)mode, network_isolated, verdict, reason);
}

void sandbox_set_audit_hook(sandbox_audit_hook_fn fn)
{
   g_aimee_audit_hook = fn;
   ouro_sandbox_set_audit_hook(fn ? audit_hook_bridge : NULL);
}

void sandbox_set_available_override_for_test(int (*fn)(const char **reason))
{
   ouro_sandbox_set_available_override_for_test(fn);
}

int sandbox_effective_mode(const sandbox_config_t *cfg)
{
   if (!cfg)
      return ouro_sandbox_effective_mode(NULL);
   ouro_sandbox_config_t ocfg;
   to_ouro_config(cfg, &ocfg);
   return ouro_sandbox_effective_mode(&ocfg);
}

void sandbox_set_mode_override_for_test(int mode)
{
   ouro_sandbox_set_mode_override_for_test(mode);
}

int sandbox_detect_container(void)
{
   return ouro_sandbox_detect_container();
}

int sandbox_available(const char **reason)
{
   return ouro_sandbox_available(reason);
}

void sandbox_command_program(const char *cmd, char *out, size_t out_len)
{
   ouro_sandbox_command_program(cmd, out, out_len);
}

pid_t sandbox_exec(const sandbox_config_t *cfg, const char *cmd, int out_fd, int err_fd,
                   const char *workspace)
{
   pthread_once(&g_hooks_once, install_hooks_once);
   if (!cfg)
      return ouro_sandbox_exec(NULL, cmd, out_fd, err_fd, workspace);
   ouro_sandbox_config_t ocfg;
   to_ouro_config(cfg, &ocfg);
   return ouro_sandbox_exec(&ocfg, cmd, out_fd, err_fd, workspace);
}

pid_t sandbox_exec_with_readonly(const sandbox_config_t *cfg, const char *cmd, int out_fd,
                                 int err_fd, const char *workspace, const char *read_only_path,
                                 const char *write_path)
{
   pthread_once(&g_hooks_once, install_hooks_once);
   if (!cfg)
      return ouro_sandbox_exec_with_readonly(NULL, cmd, out_fd, err_fd, workspace, read_only_path,
                                             write_path);
   ouro_sandbox_config_t ocfg;
   to_ouro_config(cfg, &ocfg);
   return ouro_sandbox_exec_with_readonly(&ocfg, cmd, out_fd, err_fd, workspace, read_only_path,
                                          write_path);
}
