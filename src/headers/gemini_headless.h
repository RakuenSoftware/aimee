#ifndef AIMEE_GEMINI_HEADLESS_H
#define AIMEE_GEMINI_HEADLESS_H

#include "provider_cli_adapter.h"

#include <stddef.h>

typedef struct
{
   int step_index;
   int is_done;
   int is_error;
   double duration_seconds;
   const char *call_id;
   const char *server_label;
   const char *tool_name;
   const char *arguments_json;
   const char *output;
   const char *error;
} gemini_headless_tool_event_t;

typedef struct
{
   void (*on_text)(const char *delta, void *ctx);
   void (*on_thinking)(const char *delta, void *ctx);
   void (*on_tool)(const gemini_headless_tool_event_t *ev, void *ctx);
   void (*on_keepalive)(void *ctx);
   void *ctx;
} gemini_headless_stream_cb_t;

typedef struct
{
   char session_id[128];
   char model[128];
   char *response;
   size_t response_len;
   size_t response_cap;
   char error[512];
   int saw_init;
   int saw_result;
   int result_ok;
   int saw_step_usage;
   int tool_calls;
   int last_tool_step_plus1;
   int last_tool_done_step_plus1;
   int last_usage_step_plus1;
   int last_step_out_tokens;
   int emit_progress_text;
   int progress_text_emitted;
   int prompt_tokens;
   int completion_tokens;
   int cached_tokens;
   void (*on_text)(const char *delta, void *ctx);
   void (*on_thinking)(const char *delta, void *ctx);
   void (*on_tool)(const gemini_headless_tool_event_t *ev, void *ctx);
   void *stream_ctx;
} gemini_headless_state_t;

void gemini_headless_state_free(gemini_headless_state_t *st);

/* Append response text into state and emit via on_text callback (internal
 * helper shared between gemini_headless.c and gemini_headless_parse.c). */
int gemini_headless_append_text(gemini_headless_state_t *st, const char *text);

/* Parse one JSONL line emitted by `agy -p ... --output-format stream-json`
 * (also accepts legacy gemini-cli `type`-discriminated frames).
 * Returns 0 on recognized/ignored JSON event, -1 on malformed JSON. */
int gemini_headless_parse_line(const char *line, gemini_headless_state_t *st);

/* Execute one turn via `agy -p <prompt> --output-format stream-json`.
 * Materializes Vault-sealed OAuth credentials into an ephemeral 0700 HOME
 * (scrubbed on exit) when auth_type is "gemini-oauth". Returns 0 on success. */
int gemini_headless_run(const provider_cli_cfg_t *cfg, agent_result_t *out);

/* Streaming variant: invokes `stream->on_text`, `stream->on_thinking`, and
 * periodic `stream->on_keepalive` callbacks in real time as `agy` emits
 * stream-json events. `stream` may be NULL. */
int gemini_headless_run_stream(const provider_cli_cfg_t *cfg,
                               const gemini_headless_stream_cb_t *stream, agent_result_t *out);

/* Request that an active gemini_headless turn for (principal, session_id)
 * yield cleanly at the next safe point so the caller (e.g. OpenCode) can
 * ingest a newly queued user message and resume the saved agy conversation.
 * Returns 1 if an active matching turn was signalled, 0 otherwise. */
int gemini_headless_request_yield(const char *principal, const char *session_id,
                                  const char *new_prompt);

/* Inspect a POST /v1/memory/recall body for a UserPromptSubmit signal
 * (`user_prompt_submit: true`) and trigger mid-turn yield when an active
 * gemini_headless turn matches. When `yield_only: true`, writes a minimal 200
 * JSON response and sets *handled_out = 1 so the caller skips full recall. */
int gemini_headless_on_recall_request(const char *principal, const char *header_sid,
                                      const char *body, char *resp, int cap, int *handled_out);

/* Format a canonical request into a bounded stdin prompt for `agy`, keeping
 * the system prompt, most recent history, and final user instruction intact
 * within `agy`'s stdin truncation ceiling. When `no_tools` is non-zero (e.g.
 * compaction/summarization turns), delineates the final instruction clearly.
 * Caller frees. */
char *gemini_headless_format_prompt(const aimee_request_t *req, int no_tools);

/* Evict and clean up any cached agy resume home/conversation for a session. */
void gemini_headless_clear_session(const char *principal, const char *session_id);

#endif /* AIMEE_GEMINI_HEADLESS_H */
