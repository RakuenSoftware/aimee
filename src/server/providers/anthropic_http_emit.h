/* anthropic_http_emit.h: canonical response decoding, rendering, cost
 * accounting, and Anthropic SSE replay helpers split from anthropic_http.c. */
#ifndef AIMEE_ANTHROPIC_HTTP_EMIT_H
#define AIMEE_ANTHROPIC_HTTP_EMIT_H 1

#include "agent_types.h"
#include "cJSON.h"
#include "server_http.h"
#include <aimee/delegates/delegate_driver.h>
#include <aimee/ir/aimee_ir.h>
#include <aimee/translation/aimee_backend.h>
#include <aimee/translation/aimee_ir_stream.h>

int messages_response_projection(const aimee_response_t *response);
int messages_decode_response(const char *frame, const delegate_driver_t *driver, int responses_wire,
                             const aimee_anthropic_replay_t *replay, aimee_response_t *out);
const char *messages_stop_reason(const aimee_response_t *response);
cJSON *messages_render_response(const aimee_response_t *response, const char *id, const char *model,
                                int subtract_cached);
int messages_emit_json(server_http_sse_event_emit emit, void *context, const char *event,
                       cJSON *payload);
void messages_emit_error_delta(anthropic_stream_state_t *state, const char *id, const char *model,
                               server_http_sse_event_emit emit, void *context, const char *message);
void messages_record_response_cost(const agent_t *ag, const char *model,
                                   const aimee_response_t *response);
int messages_emit_tool_use_block(const aimee_block_t *block, int block_id,
                                 anthropic_stream_state_t *state, const char *id, const char *model,
                                 server_http_sse_event_emit emit, void *context);
int messages_emit_terminal_events_ex(const aimee_response_t *response,
                                     server_http_sse_event_emit emit, void *context,
                                     int include_input_usage);
int messages_emit_terminal_events(const aimee_response_t *response, server_http_sse_event_emit emit,
                                  void *context);
int messages_emit_response_ex(const aimee_response_t *response, const char *id, const char *model,
                              server_http_sse_event_emit emit, void *context, int subtract_cached);
int messages_emit_response(const aimee_response_t *response, const char *id, const char *model,
                           server_http_sse_event_emit emit, void *context);

#endif /* AIMEE_ANTHROPIC_HTTP_EMIT_H */
