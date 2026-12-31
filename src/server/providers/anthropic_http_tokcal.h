/* anthropic_http_tokcal.h: token estimation, calibration, context-window
 * headroom, and prompt-too-long helpers split from anthropic_http.c. */
#ifndef AIMEE_ANTHROPIC_HTTP_TOKCAL_H
#define AIMEE_ANTHROPIC_HTTP_TOKCAL_H 1

#include "agent_types.h"
#include "server_http.h"
#include <aimee/ir/aimee_ir.h>
#include <stddef.h>

int messages_estimate_tokens(const aimee_request_t *request);
double messages_tokcal_ratio(const agent_t *agent, int *has_samples);
void messages_tokcal_observe(const agent_t *agent, int raw_est, int actual_tokens, int is_overflow);
int messages_parse_overflow_prompt_tokens(const char *body);
int messages_calibrated_estimate_from_raw(int raw, const agent_t *agent);
int messages_calibrated_estimate(const aimee_request_t *request, const agent_t *agent,
                                 int *out_raw);
int messages_raw_context_window(const agent_t *agent);
int messages_effective_context_window(const aimee_request_t *request, const agent_t *agent);
int messages_is_context_length_error(int status, const char *body);
int messages_effective_input_max(const agent_t *agent, int max_ctx);
void messages_format_prompt_too_long(char *out, size_t cap, const aimee_request_t *request,
                                     const agent_t *agent, const char *upstream_body);
void messages_emit_prompt_too_long_sse(server_http_sse_event_emit emit, void *ctx,
                                       const aimee_request_t *request, const agent_t *agent,
                                       const char *upstream_body);

#endif /* AIMEE_ANTHROPIC_HTTP_TOKCAL_H */
