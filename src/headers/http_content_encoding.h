#ifndef AIMEE_HTTP_CONTENT_ENCODING_H
#define AIMEE_HTTP_CONTENT_ENCODING_H

#include <ouroboros/codec/gzip.h>
#include <stddef.h>

/* RFC 1952 gzip helpers forwarded to ouroboros-codec. */
static inline int http_content_encoding_available(void)
{
   return ouro_gzip_available();
}

static inline int http_gzip_compress(const void *input, size_t input_len, unsigned char **output,
                                     size_t *output_len)
{
   return ouro_gzip_compress(input, input_len, output, output_len);
}

static inline int http_gzip_decompress(const void *input, size_t input_len, size_t max_output,
                                       size_t max_ratio, unsigned char **output, size_t *output_len)
{
   return ouro_gzip_decompress(input, input_len, max_output, max_ratio, output, output_len);
}

#endif
