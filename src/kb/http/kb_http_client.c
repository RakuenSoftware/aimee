/* kb_http_client.c: thin shim delegating to ouroboros-connection http_client.h. */
#include "kb_http_client.h"
#include <ouroboros/connection/http_client.h>

_Static_assert(sizeof(kb_http_header_t) == sizeof(ouro_http_header_t), "http_header layout");
_Static_assert(sizeof(kb_http_response_t) == sizeof(ouro_http_response_t), "http_response layout");
_Static_assert(sizeof(kb_http_request_t) == sizeof(ouro_http_request_t), "http_request layout");

kb_http_result_t kb_http_request_validate(const kb_http_request_t *request)
{
   return (kb_http_result_t)ouro_http_request_validate((const ouro_http_request_t *)request);
}

void kb_http_response_parser_deliver_error_body(kb_http_response_parser_t *parser, int deliver)
{
   ouro_http_response_parser_deliver_error_body((ouro_http_response_parser_t *)parser, deliver);
}

kb_http_result_t kb_http_response_parser_init(kb_http_response_parser_t **parser, size_t body_max,
                                              kb_http_headers_fn headers_cb,
                                              kb_http_body_fn body_cb, void *context)
{
   return (kb_http_result_t)ouro_http_response_parser_init(
       (ouro_http_response_parser_t **)parser, body_max, (ouro_http_headers_fn)headers_cb,
       (ouro_http_body_fn)body_cb, context);
}

kb_http_result_t kb_http_response_parser_feed(kb_http_response_parser_t *parser,
                                              const unsigned char *bytes, size_t length)
{
   return (kb_http_result_t)ouro_http_response_parser_feed((ouro_http_response_parser_t *)parser,
                                                           bytes, length);
}

kb_http_result_t kb_http_response_parser_finish_eof(kb_http_response_parser_t *parser)
{
   return (kb_http_result_t)ouro_http_response_parser_finish_eof(
       (ouro_http_response_parser_t *)parser);
}

void kb_http_response_parser_free(kb_http_response_parser_t **parser)
{
   ouro_http_response_parser_free((ouro_http_response_parser_t **)parser);
}

kb_http_result_t kb_http_tls_exchange(const kb_http_request_t *request,
                                      kb_http_response_t *response, kb_http_headers_fn headers_cb,
                                      kb_http_body_fn body_cb, void *context)
{
   ouro_http_client_set_resolver_helper("aimee-kb-resolver");
   return (kb_http_result_t)ouro_http_tls_exchange(
       (const ouro_http_request_t *)request, (ouro_http_response_t *)response,
       (ouro_http_headers_fn)headers_cb, (ouro_http_body_fn)body_cb, context);
}

__attribute__((visibility("hidden"))) int kb_http_client_test__nosigpipe_bio_write(int fd)
{
   return ouro_http_client_nosigpipe_bio_write(fd);
}

__attribute__((visibility("hidden"))) int kb_http_client_test__nosigpipe_ssl_fd(int fd)
{
   return ouro_http_client_nosigpipe_ssl_fd(fd);
}
