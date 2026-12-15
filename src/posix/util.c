/* util.c: POSIX-specific utilities (exec capture forwarded to ouroboros-platform, regex). */
#include "aimee.h"

#include <ouroboros/platform/process.h>

#include <regex.h>

int safe_exec_capture_cwd_env_fd_timeout(const char *const argv[], const char *cwd,
                                         char *const envp[], char **out_buf, size_t max_out,
                                         int timeout_ms, int inherit_fd, int target_fd)
{
   int rc = ouro_exec_capture_argv(argv, cwd, envp, out_buf, max_out, timeout_ms, inherit_fd,
                                   target_fd);
   return rc == OURO_EXEC_TIMEOUT ? SAFE_EXEC_TIMEOUT : rc;
}

int safe_exec_capture_cwd_env_timeout(const char *const argv[], const char *cwd, char *const envp[],
                                      char **out_buf, size_t max_out, int timeout_ms)
{
   return safe_exec_capture_cwd_env_fd_timeout(argv, cwd, envp, out_buf, max_out, timeout_ms, -1,
                                               -1);
}

int safe_exec_capture_env(const char *const argv[], char *const envp[], char **out_buf,
                          size_t max_out)
{
   return safe_exec_capture_cwd_env_timeout(argv, NULL, envp, out_buf, max_out, 0);
}

int safe_exec_capture(const char *const argv[], char **out_buf, size_t max_out)
{
   return safe_exec_capture_cwd_env_timeout(argv, NULL, NULL, out_buf, max_out, 0);
}

int regex_match(const char *pattern, const char *text, int flags)
{
   if (!pattern || !text)
      return 0;
   regex_t re;
   if (regcomp(&re, pattern, flags | REG_NOSUB) != 0)
      return 0;
   int matched = (regexec(&re, text, 0, NULL, 0) == 0);
   regfree(&re);
   return matched;
}
