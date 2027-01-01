/* fact_mutation_internal.h: internal helpers shared between fact_mutation.c
 * (assert/review) and fact_mutation_rollback.c (preview/rollback/erasure). */
#ifndef AIMEE_KB_FACT_MUTATION_INTERNAL_H
#define AIMEE_KB_FACT_MUTATION_INTERNAL_H 1

#include "fact_mutation.h"
#include "db_postgres.h"
#include "kb_store_internal.h"

#include <stddef.h>
#include <stdint.h>

#define FM_ERRBUF    256
#define FM_STATE_MAX 64

typedef struct
{
   int found;
   int64_t id;
   char lifecycle[24];
   char superseded_at[32];
   char invalidated_at[32];
   int suppressed;
   double confidence;
   int authority_rank;
   int version;
} fm_state_t;

typedef struct
{
   int64_t id;
   int existed;
   fm_state_t before;
   char kind[32];
   char key[128];
   char action[32];
} fm_rollback_item_t;

void fm_now(char out[32]);
int fm_actor_ok(const fact_actor_t *actor);
void fm_copy(char *out, size_t cap, const char *s);
int fm_commit_open(void *conn, const fact_actor_t *actor, const char *operation, int reversible,
                   char id[FACT_COMMIT_ID_MAX]);
int fm_commit_finish(void *conn, const fact_actor_t *actor, const char *commit_id,
                     const char *operation, const char *subject, const char *status);
int fm_change(void *conn, const char *commit_id, int64_t assertion_id, const char *action,
              const fm_state_t *before, const fm_state_t *after, const char *detail);
int fm_external_change(void *conn, const char *commit_id, const char *object_kind,
                       const char *object_key, const char *action, const char *before_state,
                       const char *after_state, const char *detail);
int fm_begin(void *conn);
int fm_end(void *conn, int ok);
int fm_selector_sql(char *sql, size_t cap, const char *prefix, const char *suffix,
                    const char *relation, const char *target);
void fm_bind_selector(aimee_pg_stmt_t *st, const char *source, const char *relation,
                      const char *target);
int fm_load_id(void *conn, int64_t id, fm_state_t *out);

#endif /* AIMEE_KB_FACT_MUTATION_INTERNAL_H */
