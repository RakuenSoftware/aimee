#ifndef AIMEE_VIBE_HEADLESS_H
#define AIMEE_VIBE_HEADLESS_H

#include "gemini_headless.h"
#include "provider_cli_adapter.h"

#include <stddef.h>

typedef struct
{
   char session_id[128];
   char model[128];
   char *response;
   size_t response_len;
   size_t response_cap;
   char error[512];
   int saw_result;
   int result_ok;
   int tool_calls;
   int step_counter;
   int emit_progress_text;
   int progress_text_emitted;
   int prompt_tokens;
   int completion_tokens;
   int cached_tokens;
   void (*on_text)(const char *delta, void *ctx);
   void (*on_thinking)(const char *delta, void *ctx);
   void (*on_tool)(const gemini_headless_tool_event_t *ev, void *ctx);
   void *stream_ctx;
} vibe_headless_state_t;

void vibe_headless_state_free(vibe_headless_state_t *st);

/* Append response text into state and emit via on_text callback. */
int vibe_headless_append_text(vibe_headless_state_t *st, const char *text);

/* Parse one JSONL line emitted by `vibe -p --output streaming`.
 * Returns 0 on recognized/ignored JSON event, -1 on malformed JSON. */
int vibe_headless_parse_line(const char *line, vibe_headless_state_t *st);

/* Parse `<output_dir>/export.json` written by `vibe -p --output-dir <dir>`
 * for session ID, outcome/error, model, and token usage. Returns 0 on success. */
int vibe_headless_parse_export(const char *export_path, vibe_headless_state_t *st);

/* Execute one turn via `vibe -p --prompt-file <path> --output streaming`.
 * Materializes Vault-sealed OIDC credentials into an ephemeral 0700 $VIBE_HOME
 * (re-sealing refreshed tokens and scrubbing on exit) when auth_type is
 * "vibe-oauth". Returns 0 on success. */
int vibe_headless_run(const provider_cli_cfg_t *cfg, agent_result_t *out);

/* Streaming variant invoking callbacks as Vibe emits history entries. */
int vibe_headless_run_stream(const provider_cli_cfg_t *cfg,
                             const gemini_headless_stream_cb_t *stream, agent_result_t *out);

/* Signal an active vibe_headless turn to yield cleanly on a new user message. */
int vibe_headless_request_yield(const char *principal, const char *session_id,
                                const char *new_prompt);

/* Evict and clean up any cached Vibe resume home/session for a session. */
void vibe_headless_clear_session(const char *principal, const char *session_id);

#endif /* AIMEE_VIBE_HEADLESS_H */
