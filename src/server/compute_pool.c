/* compute_pool.c: server compute thread pool backed by ouroboros-platform thread_pool.h */
#include "compute_pool.h"
#include "log.h"
#include <stdarg.h>

#define COMPUTE_POOL_THREAD_STACK ((size_t)32 * 1024 * 1024)

static void on_compute_high_water(int queue_count, int queue_cap, int high_pct, void *ctx)
{
   (void)ctx;
   aimee_log(LOG_WARN, "compute_pool", "queue depth reached %d/%d (>= %d%%)", queue_count,
             queue_cap, high_pct);
}

const char *pool_job_kind_name(pool_job_kind_t kind)
{
   switch (kind)
   {
   case POOL_JOB_NONE:
      return "none";
   case POOL_JOB_DELEGATE:
      return "delegate";
   case POOL_JOB_VERIFY:
      return "verify";
   case POOL_JOB_INGEST:
      return "ingest";
   case POOL_JOB_TOOL:
      return "tool";
   case POOL_JOB_CHAT:
      return "chat";
   case POOL_JOB_KB_CURATOR:
      return "kb_curator";
   case POOL_JOB_OTHER:
   default:
      return "other";
   }
}

static const char *pool_kind_name_cb(uint32_t kind)
{
   return pool_job_kind_name((pool_job_kind_t)kind);
}

int compute_pool_init(compute_pool_t *pool, int num_threads)
{
   return ouro_thread_pool_init(pool, num_threads, COMPUTE_POOL_THREAD_STACK, on_compute_high_water,
                                NULL);
}

int compute_pool_submit(compute_pool_t *pool, void (*fn)(void *), void *arg)
{
   return ouro_thread_pool_submit(pool, fn, arg);
}

void compute_pool_close(compute_pool_t *pool)
{
   ouro_thread_pool_close(pool);
}

void compute_pool_shutdown(compute_pool_t *pool)
{
   ouro_thread_pool_shutdown(pool);
}

void compute_pool_set_job(pool_job_kind_t kind, const char *descriptor_fmt, ...)
{
   va_list ap;
   va_start(ap, descriptor_fmt);
   ouro_thread_pool_set_job_v((uint32_t)kind, descriptor_fmt, ap);
   va_end(ap);
}

void compute_pool_clear_job(void)
{
   ouro_thread_pool_clear_job();
}

int compute_pool_thread_count(const compute_pool_t *pool)
{
   return ouro_thread_pool_thread_count(pool);
}

char *compute_pool_slots_json(compute_pool_t *pool)
{
   return ouro_thread_pool_slots_json(pool, pool_kind_name_cb);
}

void compute_pool_register_secondary(compute_pool_t *pool, const char *name)
{
   ouro_thread_pool_register_secondary(pool, name);
}

void compute_pool_unregister_secondary(compute_pool_t *pool)
{
   ouro_thread_pool_unregister_secondary(pool);
}

char *compute_pool_secondary_pools_json(void)
{
   return ouro_thread_pool_secondary_pools_json(pool_kind_name_cb);
}
