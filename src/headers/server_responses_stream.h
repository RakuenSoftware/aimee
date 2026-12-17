#ifndef AIMEE_SERVER_RESPONSES_STREAM_H
#define AIMEE_SERVER_RESPONSES_STREAM_H
#include <aimee/translation/aimee_ir_stream.h>

typedef struct
{
   aimee_responses_frontend_t *frontend;
   aimee_sse_emit_fn emit;
   void *context;
   const char *message_id;
   int used, terminal;
} server_responses_stream_t;

/* One admitted fenced transport attempt. No retry after partial output. */
int server_responses_stream_post(server_responses_stream_t *stream, const char *url,
                                 const char *auth, const void *body, size_t length,
                                 const char *headers, const char *provider, const char *model,
                                 int timeout_ms, aimee_response_t *response);
int server_responses_stream_publish(server_responses_stream_t *stream, const aimee_delta_t *delta);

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
