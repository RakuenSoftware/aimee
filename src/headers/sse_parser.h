/* sse_parser.h: incremental SSE line parser forwarded to ouroboros-codec */
#ifndef SSE_PARSER_H
#define SSE_PARSER_H 1

#include <ouroboros/codec/sse.h>
#include <stddef.h>

typedef int (*sse_line_cb)(const char *line, size_t len, void *userdata);

typedef struct
{
   char *buf;
   size_t buf_len;
   size_t buf_cap;
} sse_parser_t;

_Static_assert(sizeof(sse_parser_t) == sizeof(ouro_sse_parser_t), "sse_parser_t size mismatch");
_Static_assert(offsetof(sse_parser_t, buf) == offsetof(ouro_sse_parser_t, buf), "buf offset");
_Static_assert(offsetof(sse_parser_t, buf_len) == offsetof(ouro_sse_parser_t, buf_len),
               "buf_len offset");
_Static_assert(offsetof(sse_parser_t, buf_cap) == offsetof(ouro_sse_parser_t, buf_cap),
               "buf_cap offset");

static inline void sse_parser_init(sse_parser_t *p)
{
   ouro_sse_parser_init((ouro_sse_parser_t *)p);
}

static inline void sse_parser_free(sse_parser_t *p)
{
   ouro_sse_parser_free((ouro_sse_parser_t *)p);
}

static inline int sse_parser_feed(sse_parser_t *p, const char *chunk, size_t chunk_len,
                                  sse_line_cb cb, void *userdata)
{
   return ouro_sse_parser_feed((ouro_sse_parser_t *)p, chunk, chunk_len, (ouro_sse_line_cb)cb,
                               userdata);
}

static inline void sse_parser_reset(sse_parser_t *p)
{
   ouro_sse_parser_reset((ouro_sse_parser_t *)p);
}

#endif /* SSE_PARSER_H */
