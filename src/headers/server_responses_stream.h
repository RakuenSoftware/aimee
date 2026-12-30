#ifndef AIMEE_SERVER_RESPONSES_STREAM_H
#define AIMEE_SERVER_RESPONSES_STREAM_H
#include <aimee/translation/aimee_ir_stream.h>
#include "gemini_headless.h"

typedef struct server_responses_direct server_responses_direct_t;

typedef struct
{
   aimee_responses_frontend_t *frontend;
   aimee_sse_emit_fn emit;
   void *context;
   const char *message_id;
   const char *model;
   long created;
   int used, terminal, direct_streamed;
   server_responses_direct_t *direct;
} server_responses_stream_t;

/* One admitted fenced transport attempt. No retry after partial output. */
int server_responses_stream_post(server_responses_stream_t *stream, const char *url,
                                 const char *auth, const void *body, size_t length,
                                 const char *headers, const char *provider, const char *model,
                                 int timeout_ms, aimee_response_t *response);
int server_responses_stream_publish(server_responses_stream_t *stream, const aimee_delta_t *delta);

/* Direct incremental Responses streaming for headless providers that execute
 * server-side tools (e.g. gemini_headless / agy) and project reasoning,
 * mcp_call, and output_text items live as standard Responses SSE events. */
server_responses_direct_t *server_responses_direct_new(server_responses_stream_t *stream,
                                                       const char *id, const char *model,
                                                       long created);
void server_responses_direct_free(server_responses_direct_t *direct);
void server_responses_direct_on_text(const char *delta, void *ctx);
void server_responses_direct_on_thinking(const char *delta, void *ctx);
void server_responses_direct_on_tool(const gemini_headless_tool_event_t *ev, void *ctx);
void server_responses_direct_on_keepalive(void *ctx);
void server_responses_direct_flush(server_responses_direct_t *direct);
int server_responses_direct_complete(server_responses_stream_t *stream,
                                     const aimee_response_t *response);

typedef struct
{
   void (*emit)(void *ctx, const char *json);
   void *context;
   const char *id;
   const char *model;
   long created;
   int role_sent;
   int streamed;
   int used;
   int tool_block_to_idx[AIMEE_STREAM_MAX_TOOLS];
   int next_tool_idx;
   int (*suppress_tool)(const char *tool_name);
   char *fallback_body;
} server_chat_stream_t;

void server_chat_stream_init(server_chat_stream_t *stream,
                             void (*emit)(void *ctx, const char *json), void *context,
                             const char *id, const char *model, long created);
void server_chat_stream_on_text(const char *delta, void *ctx);
void server_chat_stream_on_thinking(const char *delta, void *ctx);
void server_chat_stream_on_keepalive(void *ctx);
int server_chat_stream_emit_terminal(server_chat_stream_t *stream,
                                     const aimee_response_t *response);
int server_chat_stream_post(server_chat_stream_t *stream, aimee_wire_t wire, const char *url,
                            const char *auth, const void *body, size_t length, const char *headers,
                            const char *provider, const char *model, int timeout_ms,
                            aimee_response_t *response);
#endif
