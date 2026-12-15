/* platform_process.c: process spawning, exec, and signal handling (Windows)
 * Delegates to ouroboros/platform/process.h. */
#include "platform_process.h"
#include <ouroboros/platform/process.h>

pid_t platform_spawn_daemon(const char *const argv[])
{
   return (pid_t)ouro_spawn_daemon(argv);
}

int platform_exec_capture_cancellable(const char *cmd, char **out, size_t *out_len, int timeout_ms,
                                      platform_process_cancel_fn_t cancel_fn, void *cancel_ctx)
{
   return ouro_exec_capture_cancellable(cmd, out, out_len, timeout_ms, cancel_fn, cancel_ctx);
}

int platform_exec_capture(const char *cmd, char **out, size_t *out_len, int timeout_ms)
{
   return ouro_exec_capture(cmd, out, out_len, timeout_ms);
}

int platform_exec_pipe(const char *cmd, const char *input, size_t input_len, char **out,
                       size_t *out_len)
{
   return ouro_exec_pipe(cmd, input, input_len, out, out_len, 0);
}

int platform_get_exe_path(char *buf, size_t size)
{
   return ouro_get_exe_path(buf, size);
}

int platform_setenv(const char *name, const char *value)
{
   return ouro_setenv(name, value);
}

unsigned int platform_getuid(void)
{
   return ouro_getuid();
}

void platform_signal_term(platform_signal_handler_t handler)
{
   ouro_signal_term(handler);
}

void platform_signal_int(platform_signal_handler_t handler)
{
   ouro_signal_int(handler);
}

int platform_signal_send_term(int pid)
{
   return ouro_signal_send_term(pid);
}
