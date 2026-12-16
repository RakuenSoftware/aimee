/* kb_http_client.h -- strict, one-shot, binary-safe HTTPS/1.1 client forwarded to
 * ouroboros-connection. */
#ifndef DEC_KB_HTTP_CLIENT_H
#define DEC_KB_HTTP_CLIENT_H 1

#include <ouroboros/connection/http_client.h>
#include <stddef.h>

#define KB_HTTP_HEADER_BLOCK_MAX    (32U * 1024U)
#define KB_HTTP_HEADER_LINE_MAX     8192U
#define KB_HTTP_HEADER_COUNT_MAX    64U
#define KB_HTTP_CHUNK_LINE_MAX      128U
#define KB_HTTP_BODY_MAX            (16U * 1024U * 1024U)
#define KB_HTTP_REQUEST_HEADERS_MAX 32U

typedef enum
{
   KB_HTTP_OK = 0,
   KB_HTTP_MORE = 1,
   KB_HTTP_INVALID_ARGUMENT = -1,
   KB_HTTP_RESOLVE_ERROR = -2,
   KB_HTTP_CONNECT_ERROR = -3,
   KB_HTTP_TLS_ERROR = -4,
   KB_HTTP_IO_ERROR = -5,
   KB_HTTP_TIMEOUT = -6,
   KB_HTTP_MALFORMED_RESPONSE = -7,
   KB_HTTP_TOO_LARGE = -8,
   KB_HTTP_CALLBACK_ABORT = -9,
   KB_HTTP_INTERNAL_ERROR = -10
} kb_http_result_t;

typedef enum
{
   KB_HTTP_GATE_DELIVER = 0,
   KB_HTTP_GATE_DISCARD = 1,
   KB_HTTP_GATE_ABORT = 2
} kb_http_gate_t;

typedef enum
{
   KB_HTTP_FRAMING_NONE = 0,
   KB_HTTP_FRAMING_CONTENT_LENGTH,
   KB_HTTP_FRAMING_CHUNKED
} kb_http_framing_t;

typedef struct
{
   const char *name;
   const char *value;
} kb_http_header_t;

typedef struct
{
   int status;
   kb_http_framing_t framing;
   size_t content_length;
   char content_type[128];
} kb_http_response_t;

typedef kb_http_gate_t (*kb_http_headers_fn)(const kb_http_response_t *response, void *context);

typedef enum
{
   KB_HTTP_BODY_CONTINUE = 0,
   KB_HTTP_BODY_CALLER_ABORT = 1
} kb_http_body_action_t;

typedef kb_http_body_action_t (*kb_http_body_fn)(const unsigned char *bytes, size_t length,
                                                 void *context);

typedef struct
{
   const char *authority;
   const char *method;
   const char *target;
   const kb_http_header_t *headers;
   size_t header_count;
   const unsigned char *body;
   size_t body_len;
   size_t response_body_max;
   int connect_timeout_ms;
   int total_timeout_ms;
   int deliver_error_body;
} kb_http_request_t;

_Static_assert(sizeof(kb_http_header_t) == sizeof(ouro_http_header_t), "http_header layout");
_Static_assert(sizeof(kb_http_response_t) == sizeof(ouro_http_response_t), "http_response layout");
_Static_assert(sizeof(kb_http_request_t) == sizeof(ouro_http_request_t), "http_request layout");

typedef struct kb_http_response_parser kb_http_response_parser_t;

static inline kb_http_result_t kb_http_request_validate(const kb_http_request_t *request)
{
   return (kb_http_result_t)ouro_http_request_validate((const ouro_http_request_t *)request);
}

static inline void kb_http_response_parser_deliver_error_body(kb_http_response_parser_t *parser,
                                                              int deliver)
{
   ouro_http_response_parser_deliver_error_body((ouro_http_response_parser_t *)parser, deliver);
}

static inline kb_http_result_t kb_http_response_parser_init(kb_http_response_parser_t **parser,
                                                            size_t body_max,
                                                            kb_http_headers_fn headers_cb,
                                                            kb_http_body_fn body_cb, void *context)
{
   return (kb_http_result_t)ouro_http_response_parser_init(
       (ouro_http_response_parser_t **)parser, body_max, (ouro_http_headers_fn)headers_cb,
       (ouro_http_body_fn)body_cb, context);
}

static inline kb_http_result_t kb_http_response_parser_feed(kb_http_response_parser_t *parser,
                                                            const unsigned char *bytes,
                                                            size_t length)
{
   return (kb_http_result_t)ouro_http_response_parser_feed((ouro_http_response_parser_t *)parser,
                                                           bytes, length);
}

static inline kb_http_result_t kb_http_response_parser_finish_eof(kb_http_response_parser_t *parser)
{
   return (kb_http_result_t)ouro_http_response_parser_finish_eof(
       (ouro_http_response_parser_t *)parser);
}

static inline void kb_http_response_parser_free(kb_http_response_parser_t **parser)
{
   ouro_http_response_parser_free((ouro_http_response_parser_t **)parser);
}

static inline kb_http_result_t kb_http_tls_exchange(const kb_http_request_t *request,
                                                    kb_http_response_t *response,
                                                    kb_http_headers_fn headers_cb,
                                                    kb_http_body_fn body_cb, void *context)
{
   ouro_http_client_set_resolver_helper("aimee-kb-resolver");
   return (kb_http_result_t)ouro_http_tls_exchange(
       (const ouro_http_request_t *)request, (ouro_http_response_t *)response,
       (ouro_http_headers_fn)headers_cb, (ouro_http_body_fn)body_cb, context);
}

#ifdef KB_HTTP_CLIENT_TESTING
static inline int kb_http_client_test__nosigpipe_bio_write(int fd)
{
   return ouro_http_client_nosigpipe_bio_write(fd);
}

static inline int kb_http_client_test__nosigpipe_ssl_fd(int fd)
{
   return ouro_http_client_nosigpipe_ssl_fd(fd);
}
#endif

#endif
