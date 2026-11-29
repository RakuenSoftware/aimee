/* Thin compatibility adapter forwarding sse_parser.h to ouroboros-codec. */
#include "sse_parser.h"

#include <ouroboros/codec/sse.h>
#include <stddef.h>

_Static_assert(sizeof(sse_parser_t) == sizeof(ouro_sse_parser_t), "sse_parser_t size mismatch");
_Static_assert(offsetof(sse_parser_t, buf) == offsetof(ouro_sse_parser_t, buf), "buf offset");
_Static_assert(offsetof(sse_parser_t, buf_len) == offsetof(ouro_sse_parser_t, buf_len),
               "buf_len offset");
_Static_assert(offsetof(sse_parser_t, buf_cap) == offsetof(ouro_sse_parser_t, buf_cap),
               "buf_cap offset");

void sse_parser_init(sse_parser_t *p)
{
   ouro_sse_parser_init((ouro_sse_parser_t *)p);
}

void sse_parser_free(sse_parser_t *p)
{
   ouro_sse_parser_free((ouro_sse_parser_t *)p);
}

void sse_parser_reset(sse_parser_t *p)
{
   ouro_sse_parser_reset((ouro_sse_parser_t *)p);
}

int sse_parser_feed(sse_parser_t *p, const char *chunk, size_t chunk_len, sse_line_cb cb,
                    void *userdata)
{
   return ouro_sse_parser_feed((ouro_sse_parser_t *)p, chunk, chunk_len, (ouro_sse_line_cb)cb,
                               userdata);
}
