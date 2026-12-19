/* shutdown_forensics.c: shim over ouroboros/platform/forensics.h. */
#include "shutdown_forensics.h"
#include <ouroboros/platform/forensics.h>
#include <pthread.h>

_Static_assert(sizeof(shutdown_ctx_t) == sizeof(ouro_shutdown_ctx_t),
               "shutdown_ctx_t layout mismatch");

static pthread_once_t g_forensics_once = PTHREAD_ONCE_INIT;

static void configure_forensics_once(void)
{
   ouro_forensics_configure("AIMEE_FORENSICS_DIR", ".cache/aimee/forensics");
}

static void ensure_configured(void)
{
   pthread_once(&g_forensics_once, configure_forensics_once);
}

const char *shutdown_forensics_dir(void)
{
   ensure_configured();
   return ouro_forensics_dir();
}

const char *shutdown_forensics_signal_name(int sig)
{
   return ouro_forensics_signal_name(sig);
}

void shutdown_forensics_snapshot(shutdown_ctx_t *out, const char *daemon, int sig,
                                 const void *siginfo, time_t started_at, int inflight_turns,
                                 int inflight_jobs, int inflight_workers)
{
   ouro_forensics_snapshot((ouro_shutdown_ctx_t *)out, daemon, sig, siginfo, started_at,
                           inflight_turns, inflight_jobs, inflight_workers);
}

int shutdown_forensics_write_record(const shutdown_ctx_t *ctx)
{
   ensure_configured();
   return ouro_forensics_write_record((const ouro_shutdown_ctx_t *)ctx);
}

int shutdown_forensics_spawn_async_diagnostic(const shutdown_ctx_t *ctx)
{
   ensure_configured();
   return ouro_forensics_spawn_async_diagnostic((const ouro_shutdown_ctx_t *)ctx);
}

int shutdown_forensics_record_signal(const char *daemon, int sig, const void *siginfo,
                                     time_t started_at, int inflight_turns, int inflight_jobs,
                                     int inflight_workers)
{
   ensure_configured();
   return ouro_forensics_record_signal(daemon, sig, siginfo, started_at, inflight_turns,
                                       inflight_jobs, inflight_workers);
}

int shutdown_forensics_mark_started(const char *daemon, time_t started_at)
{
   ensure_configured();
   return ouro_forensics_mark_started(daemon, started_at);
}

int shutdown_forensics_mark_stopped(const char *daemon, pid_t pid)
{
   ensure_configured();
   return ouro_forensics_mark_stopped(daemon, pid);
}

int shutdown_forensics_record_unclean_exits(void)
{
   ensure_configured();
   return ouro_forensics_record_unclean_exits();
}

int shutdown_forensics_list_recent(shutdown_ctx_t *rows, size_t cap)
{
   ensure_configured();
   return ouro_forensics_list_recent((ouro_shutdown_ctx_t *)rows, cap);
}

int shutdown_forensics_rotate(int keep)
{
   ensure_configured();
   return ouro_forensics_rotate(keep);
}

void shutdown_forensics_format_summary(const shutdown_ctx_t *ctx, char *buf, size_t buflen)
{
   ouro_forensics_format_summary((const ouro_shutdown_ctx_t *)ctx, buf, buflen);
}
