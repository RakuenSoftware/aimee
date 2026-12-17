/* Canonical native-wire ingress/build seams. Admission is mandatory;
 * disabling host context edits never selects a legacy provider builder. */
#ifndef DEC_AIMEE_IR_SERVE_H
#define DEC_AIMEE_IR_SERVE_H 1

#include <stddef.h>

#include <aimee/ir/aimee_ir.h> /* aimee_response_t */

struct cJSON;

/* Apply the configured host stages to an already admitted canonical request. */
void aimee_ir_apply_gateway_request_stages(aimee_request_t *request);

/* Same as aimee_ir_apply_gateway_request_stages, with explicit control over
 * whether the target agent uses native memory. When native_memory is non-zero,
 * persona instructions are omitted from the prompt (they are prioritized in
 * the native memory bank instead). */
void aimee_ir_apply_gateway_request_stages_for_agent(aimee_request_t *request, int native_memory);

/* Native Anthropic retains its configured context-injection opt-in while using
 * the same canonical stage catalog as translated requests. */
void aimee_ir_apply_native_request_stages(aimee_request_t *request);

/* Resolve the active persona name for the current HTTP session (falling back
 * to configured default persona or "engineer"). */
void aimee_ir_resolve_active_persona_name(char *out, size_t cap);

/* Append X-Aimee-Persona / X-Aimee-Role headers to a newline-delimited
 * extra_headers buffer for native-memory backends. */
void aimee_ir_append_native_headers(char *extra, size_t cap, const char *persona, const char *role);

/* Per-agent native-memory flag (loaded from/saved to agents.json "native_memory"). */
int agent_uses_native_memory(const void *agent);
void agent_set_native_memory(const char *agent_name, int enabled);
const char *agent_reasoning_effort(const void *agent);
void agent_set_reasoning_effort(const char *agent_name, const char *effort);

#endif /* DEC_AIMEE_IR_SERVE_H */
