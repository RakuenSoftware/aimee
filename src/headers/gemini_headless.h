#ifndef AIMEE_GEMINI_HEADLESS_H
#define AIMEE_GEMINI_HEADLESS_H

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
   int saw_init;
   int saw_result;
   int result_ok;
   int tool_calls;
   int prompt_tokens;
   int completion_tokens;
   int cached_tokens;
} gemini_headless_state_t;

void gemini_headless_state_free(gemini_headless_state_t *st);

/* Parse one JSONL line emitted by `agy -p ... --output-format stream-json`
 * (also accepts legacy gemini-cli `type`-discriminated frames).
 * Returns 0 on recognized/ignored JSON event, -1 on malformed JSON. */
int gemini_headless_parse_line(const char *line, gemini_headless_state_t *st);

/* Execute one turn via `agy -p <prompt> --output-format stream-json`.
 * Materializes Vault-sealed OAuth credentials into an ephemeral 0700 HOME
 * (scrubbed on exit) when auth_type is "gemini-oauth". Returns 0 on success. */
int gemini_headless_run(const provider_cli_cfg_t *cfg, agent_result_t *out);

#endif /* AIMEE_GEMINI_HEADLESS_H */
