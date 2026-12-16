/* compute_pool.c: server compute thread pool backed by ouroboros-platform thread_pool.h */
#include "compute_pool.h"
#include "log.h"
#include <ouroboros/platform/thread_pool.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define COMPUTE_POOL_THREAD_STACK ((size_t)32 * 1024 * 1024)

static ouro_thread_pool_t *pool_inner(const compute_pool_t *pool)
{
   return pool ? (ouro_thread_pool_t *)pool->worker_args : NULL;
}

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
   if (!pool)
      return -1;
   memset(pool, 0, sizeof(*pool));
   ouro_thread_pool_t *inner = calloc(1, sizeof(*inner));
   if (!inner)
      return -1;
   if (ouro_thread_pool_init(inner, num_threads, COMPUTE_POOL_THREAD_STACK, on_compute_high_water,
                             NULL) != 0)
   {
      free(inner);
      return -1;
   }
   pool->worker_args = inner;
   pool->thread_count = ouro_thread_pool_thread_count(inner);
   return 0;
}

int compute_pool_submit(compute_pool_t *pool, void (*fn)(void *), void *arg)
{
   ouro_thread_pool_t *inner = pool_inner(pool);
   if (!inner)
      return COMPUTE_POOL_SUBMIT_CLOSED;
   return ouro_thread_pool_submit(inner, fn, arg);
}

void compute_pool_close(compute_pool_t *pool)
{
   ouro_thread_pool_t *inner = pool_inner(pool);
   if (!inner)
      return;
   ouro_thread_pool_close(inner);
   pool->shutdown = 1;
}

void compute_pool_shutdown(compute_pool_t *pool)
{
   ouro_thread_pool_t *inner = pool_inner(pool);
   if (!inner)
      return;
   ouro_thread_pool_shutdown(inner);
   free(inner);
   pool->worker_args = NULL;
   pool->shutdown = 1;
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
   ouro_thread_pool_t *inner = pool_inner(pool);
   return inner ? ouro_thread_pool_thread_count(inner) : (pool ? pool->thread_count : 0);
}

char *compute_pool_slots_json(compute_pool_t *pool)
{
   return ouro_thread_pool_slots_json(pool_inner(pool), pool_kind_name_cb);
}

void compute_pool_register_secondary(compute_pool_t *pool, const char *name)
{
   ouro_thread_pool_register_secondary(pool_inner(pool), name);
}

void compute_pool_unregister_secondary(compute_pool_t *pool)
{
   ouro_thread_pool_unregister_secondary(pool_inner(pool));
}

char *compute_pool_secondary_pools_json(void)
{
   return ouro_thread_pool_secondary_pools_json(pool_kind_name_cb);
}
