#ifndef AIMEE_SERVER_NATIVE_RUNTIME_HELPERS_H
#define AIMEE_SERVER_NATIVE_RUNTIME_HELPERS_H

#include "cJSON.h"

/* Default combined ceiling for ALL aimee-native usage (persona, native CLI
 * tools, native memory, speculative prefetch, etc.) — separate from the LLM's
 * own conversation context window. Configurable per deployment; defaults to
 * 16,384 tokens and combined native usage can never exceed the configured cap. */
#define AIMEE_NATIVE_DEFAULT_BUDGET_TOKENS 16384

/* Default cap for a single shaped runtime_read CLI tool response (tokens). */
#define AIMEE_NATIVE_RESULT_DEFAULT_MAX_TOKENS 1024

/* Verify the configured combined aimee-native ceiling across all native slots
 * (uses AIMEE_NATIVE_DEFAULT_BUDGET_TOKENS when configured_budget_tokens <= 0).
 * Returns 1 when every slot count is >= 0 and their sum is <= limit (writing
 * remaining headroom to *remaining_out when non-NULL); returns 0 otherwise. */
int server_native_budget_check(int configured_budget_tokens, int slot0_persona_tokens,
                               int slot1_tools_tokens, int slot2_memory_tokens,
                               int extra_native_tokens, int *remaining_out);

/* 1. Model-native output shaping (`--for-model`):
 *    Recursively strips null values, empty strings/arrays/objects, and noisy
 *    envelope/audit keys (request_id, trace_id, provenance, audit_id,
 *    created_at, updated_at, embedding, vector, raw_bytes) while preserving
 *    anchored spans, paths, symbols, and content. Caps the resulting JSON to
 *    `max_tokens` (4 bytes/token ceiling), setting *truncated_out when trimmed.
 *    Returns an owned cJSON object/value or NULL on allocation failure. */
cJSON *server_native_shape_tool_output(const cJSON *raw_result, int max_tokens, int *truncated_out);

/* 2. Self-correcting CLI error receipt:
 *    Formats a compact JSON error object `{error, usage?, did_you_mean?}` using
 *    the active `/v1/native/tools` `commands` array so local models recover in
 *    one hop instead of repeating malformed flags or verbs. Caller owns result. */
cJSON *server_native_format_cli_error(const char *group, const char *verb, const char *err_msg,
                                      const cJSON *tools_commands);

/* 3. Zero-cost speculative prefetch hint extractor:
 *    Deterministically scans a user prompt (no LLM, <1ms) for file paths,
 *    backticked identifiers, and snake_case / CamelCase code symbols, returning
 *    an owned cJSON array of up to `max_hints` deduplicated `{kind, value}`
 *    objects (`kind`: "path" | "symbol") ready for bounded local-index prefetch
 *    into Slot 2 alongside native memory. */
cJSON *server_native_extract_prefetch_hints(const char *prompt, int max_hints);

/* 4. Hybrid runtime_read loop guardrail (hop limit + exact-call deduplication):
 *    Checks whether `(cmd, args_json)` may execute given `prior_calls` (an array
 *    of `{cmd, args}` objects from earlier hops in the same turn) and `max_hops`.
 *    Returns an owned JSON verdict `{allow: bool, reason?, redirect?}`. */
cJSON *server_native_loop_check(const cJSON *prior_calls, const char *cmd, const char *args_json,
                                int max_hops);

/* 5. Native primitive preflight + response enrichment:
 *    Validates optional `native_budget_tokens` (default 16384), `slot0_tokens`,
 *    `slot1_tokens`, `limit_tokens`, and `prefetch` fields on a `/v1/native/primitive`
 *    request object. Returns 0 on success (populating *ctx_out), or -1 on invalid
 *    request (writing a concise error message to err_buf). */
typedef struct
{
   int native_budget_tokens;
   int slot0_tokens;
   int slot1_tokens;
   int limit_tokens;
   int remaining_tokens;
   cJSON *prefetch_hints; /* owned; freed by server_native_primitive_enrich_response */
} server_native_primitive_ctx_t;

int server_native_primitive_preflight(const cJSON *req_body, server_native_primitive_ctx_t *ctx_out,
                                      char *err_buf, size_t err_cap);
void server_native_primitive_enrich_response(server_native_primitive_ctx_t *ctx, int http_status,
                                             char *resp, int cap);

#endif
