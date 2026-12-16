#ifndef DEC_COMPUTE_POOL_H
#define DEC_COMPUTE_POOL_H 1

#include <ouroboros/platform/thread_pool.h>
#include <pthread.h>
#include <stdint.h>

#define COMPUTE_QUEUE_SIZE        OURO_POOL_QUEUE_SIZE
#define COMPUTE_QUEUE_HIGH_PCT    OURO_POOL_QUEUE_HIGH_PCT
#define COMPUTE_QUEUE_LOW_PCT     OURO_POOL_QUEUE_LOW_PCT
#define POOL_SLOT_DESCRIPTOR_MAX  OURO_POOL_SLOT_DESCRIPTOR_MAX
#define COMPUTE_POOL_REGISTRY_MAX OURO_POOL_REGISTRY_MAX
#define COMPUTE_POOL_NAME_MAX     OURO_POOL_NAME_MAX

typedef ouro_pool_work_item_t work_item_t;
typedef ouro_pool_slot_t pool_slot_t;
typedef ouro_thread_pool_t compute_pool_t;

typedef enum
{
   POOL_JOB_NONE = 0,
   POOL_JOB_DELEGATE,
   POOL_JOB_VERIFY,
   POOL_JOB_INGEST,
   POOL_JOB_TOOL,
   POOL_JOB_CHAT,
   POOL_JOB_KB_CURATOR,
   POOL_JOB_OTHER,
} pool_job_kind_t;

typedef enum
{
   COMPUTE_POOL_SUBMIT_OK = OURO_POOL_SUBMIT_OK,
   COMPUTE_POOL_SUBMIT_FULL = OURO_POOL_SUBMIT_FULL,
   COMPUTE_POOL_SUBMIT_CLOSED = OURO_POOL_SUBMIT_CLOSED,
} compute_pool_submit_result_t;

int compute_pool_init(compute_pool_t *pool, int num_threads);
int compute_pool_submit(compute_pool_t *pool, void (*fn)(void *), void *arg);
void compute_pool_close(compute_pool_t *pool);
void compute_pool_shutdown(compute_pool_t *pool);
void compute_pool_set_job(pool_job_kind_t kind, const char *descriptor_fmt, ...);
void compute_pool_clear_job(void);
char *compute_pool_slots_json(compute_pool_t *pool);
int compute_pool_thread_count(const compute_pool_t *pool);
const char *pool_job_kind_name(pool_job_kind_t kind);
void compute_pool_register_secondary(compute_pool_t *pool, const char *name);
void compute_pool_unregister_secondary(compute_pool_t *pool);
char *compute_pool_secondary_pools_json(void);

#endif /* DEC_COMPUTE_POOL_H */
