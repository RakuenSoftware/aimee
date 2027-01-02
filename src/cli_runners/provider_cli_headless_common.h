/* provider_cli_headless_common.h: shared internal helpers for headless provider
 * CLI runners (`gemini_headless.c`, `vibe_headless.c`, and their parsers).
 *
 * Kept private under src/cli_runners/ so public header baselines stay untouched. */
#ifndef AIMEE_PROVIDER_CLI_HEADLESS_COMMON_H
#define AIMEE_PROVIDER_CLI_HEADLESS_COMMON_H

#include "agent_config.h"
#include "agent_exec.h"
#include "cJSON.h"
#include "gemini_headless.h"
#include "gemini_host_bridge.h"
#include "provider_cli_adapter.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define PROVIDER_CLI_MAX_ACTIVE_TURNS 32
#define PROVIDER_CLI_MAX_RESUME_CACHE 32

typedef struct
{
   int in_use;
   char principal[128];
   char session_id[128];
   uint64_t prompt_hash;
   uint64_t started_ms;
   atomic_int yield_requested;
} provider_cli_active_turn_t;

typedef struct
{
   int in_use;
   int last_yielded;
   char principal[128];
   char session_id[128];
   char remote_id[128];
   char home_dir[256];
   uint64_t last_used_ms;
} provider_cli_resume_entry_t;

typedef struct
{
   pthread_mutex_t mu;
   uint64_t resume_ttl_ms;
   uint64_t yield_self_grace_ms;
   int resume_cap;
   int registered;
   provider_cli_active_turn_t active_turns[PROVIDER_CLI_MAX_ACTIVE_TURNS];
   provider_cli_resume_entry_t resume_cache[PROVIDER_CLI_MAX_RESUME_CACHE];
} provider_cli_session_table_t;

#define PROVIDER_CLI_SESSION_TABLE_INIT(ttl_ms, grace_ms, cap)                                     \
   {.mu = PTHREAD_MUTEX_INITIALIZER,                                                               \
    .resume_ttl_ms = (ttl_ms),                                                                     \
    .yield_self_grace_ms = (grace_ms),                                                             \
    .resume_cap = (cap),                                                                           \
    .registered = 0}

uint64_t provider_cli_prompt_hash(const char *s);
int provider_cli_safe_session_id(const char *sid);
void provider_cli_rm_rf(const char *path);
void provider_cli_scrub_file(const char *path);
int provider_cli_write_secret_file(const char *path, const char *secret, size_t n);
void provider_cli_resolve_exe(const agent_t *ag, const char *default_cmd, const char *legacy_alias,
                              int check_npm_global, char *out, size_t cap);
int provider_cli_make_ephemeral_home(const char *cfg_home, const char *reuse_home,
                                     const char *session_id, const char *sess_prefix,
                                     const char *turn_prefix, char *home_out, size_t home_cap,
                                     int *own_home_out, int *persistent_home_out);

int provider_cli_buf_append(char **buf, size_t *len, size_t *cap, const char *text);
int provider_cli_buf_append_slice(char **buf, size_t *len, size_t *cap, const char *text,
                                  size_t tlen, const char *sep);
char *provider_cli_strip_session_tags(const char *src, char *sid_out, size_t sid_cap);
char *provider_cli_latest_user_prompt(const aimee_request_t *req);

/* Session & active-turn table management + global fan-out across runners. */
void provider_cli_session_table_register(provider_cli_session_table_t *tbl);
provider_cli_active_turn_t *provider_cli_turn_register(provider_cli_session_table_t *tbl,
                                                       const char *principal,
                                                       const char *session_id,
                                                       uint64_t prompt_hash);
void provider_cli_turn_unregister(provider_cli_session_table_t *tbl,
                                  provider_cli_active_turn_t *slot);
int provider_cli_resume_lookup(provider_cli_session_table_t *tbl, const char *principal,
                               const char *session_id, char *remote_out, size_t remote_cap,
                               char *home_out, size_t home_cap, int *was_yielded_out);
void provider_cli_resume_store(provider_cli_session_table_t *tbl, const char *principal,
                               const char *session_id, const char *remote_id, const char *home_dir,
                               int was_yielded);
void provider_cli_table_clear_session(provider_cli_session_table_t *tbl, const char *principal,
                                      const char *session_id);
int provider_cli_table_request_yield(provider_cli_session_table_t *tbl, const char *principal,
                                     const char *session_id, const char *new_prompt);
void provider_cli_all_tables_clear_session(const char *principal, const char *session_id);
int provider_cli_all_tables_request_yield(const char *principal, const char *session_id,
                                          const char *new_prompt);

/* Streaming subprocess pipe drain & poll loop. */
typedef int (*provider_cli_parse_line_fn)(const char *line, void *state);

typedef struct
{
   int fd;
   pid_t pid;
   provider_cli_parse_line_fn parse_line;
   void *state;
   const char *state_session_id;
   const provider_cli_cfg_t *cfg;
   const gemini_headless_stream_cb_t *stream;
   provider_cli_active_turn_t *active_slot;
   const gemini_host_bridge_t *host_bridge;
   int idle_timeout_ms;
   uint64_t deadline;
   uint64_t max_deadline;
   uint64_t yield_bridge_wait_ms;
   uint64_t yield_term_wait_ms;
   int (*client_disconnected)(void);
   char *err_hint;
   size_t err_hint_cap;
   int timed_out;
   int disconnected;
   int yielded;
} provider_cli_poll_ctx_t;

void provider_cli_poll_subprocess(provider_cli_poll_ctx_t *p);

/* Canonical response & parser helpers. */
void provider_cli_clear_canonical_response(aimee_response_t *r);
void provider_cli_finalize_canonical_response(agent_result_t *out, const char *model,
                                              int prompt_tokens, int completion_tokens,
                                              int cached_tokens, char **response_ptr);
int provider_cli_append_response_text(char **buf, size_t *len, size_t *cap, size_t max_bytes,
                                      int newline_sep, const char *text,
                                      void (*on_text)(const char *, void *), void *stream_ctx,
                                      int *progress_text_emitted);
int provider_cli_json_int(const cJSON *obj, const char *key);

#endif /* AIMEE_PROVIDER_CLI_HEADLESS_COMMON_H */
