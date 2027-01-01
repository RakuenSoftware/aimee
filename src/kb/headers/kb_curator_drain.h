#ifndef DEC_KB_CURATOR_DRAIN_H
#define DEC_KB_CURATOR_DRAIN_H 1

#include <pthread.h>

#define KB_CURATOR_MAX_CODE_WORKERS 8
#define KB_CURATOR_MAX_DOC_WORKERS  8

typedef struct
{
   pthread_t thread;       /* LLM lane (GPU): extract/resolve/synthesize + sweeps */
   pthread_t index_thread; /* INDEX lane (CPU): embed/index + contradiction SQL */
   /* Dedicated extract_code workers (kb_curator_extract_code_workers - 1 extra
    * threads; the main LLM lane still contributes one unit per pass). Each
    * drains ONLY extract_code jobs so a multi-slot synth backend runs that
    * many sidecar extractions in parallel. */
   pthread_t code_threads[KB_CURATOR_MAX_CODE_WORKERS];
   int code_active; /* number of spawned extract_code workers */
   /* Dedicated extract_doc workers — same shape, same rationale. */
   pthread_t doc_threads[KB_CURATOR_MAX_DOC_WORKERS];
   int doc_active; /* number of spawned extract_doc workers */
   int active;
   int index_active;
   volatile int stop;
} kb_curator_drain_ctx_t;

/* Initialise and start the curator drain thread.
 * No-op if both kb_curator_extract_docs_enabled and
 * kb_curator_extract_code_enabled are 0 (default). */
void kb_curator_drain_init(kb_curator_drain_ctx_t *ctx);

/* Stop the drain thread and wait for it to exit. */
void kb_curator_drain_shutdown(kb_curator_drain_ctx_t *ctx);

/* Option B (single source of truth): the curator stage registry as JSON, for
 * the Pipeline GUI to render dynamically. Returns a fresh cJSON array
 * [{name,label,lane,budget,order,config_key}]; the caller owns it
 * (cJSON_Delete). Defined in kb_curator_drain.c beside CURATOR_STAGES. */
struct cJSON;
struct cJSON *kb_curator_stages_json(void);

/* Built-in curator presets (named enabled-sets of stage config keys) for the
 * Pipeline GUI. Returns a fresh cJSON array the caller owns (cJSON_Delete). */
struct cJSON *kb_curator_presets_json(void);

/* Opt-in corpus processing pipeline auto-drain policy (default OFF=0 so
 * existing deployments do not auto-saturate LLM synthesis at upgrade).
 * Enabled explicitly via AIMEE_CORPUS_PIPELINE_AUTO_DRAIN=1|true|yes, with
 * bounded per-poll batch AIMEE_CORPUS_PIPELINE_AUTO_DRAIN_LIMIT (1..32, def 4). */
int kb_curator_corpus_pipeline_auto_drain_enabled(void);
int kb_curator_corpus_pipeline_auto_drain_limit(void);

#endif /* DEC_KB_CURATOR_DRAIN_H */
