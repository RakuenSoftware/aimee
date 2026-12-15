/* http_content_encoding.c: thin compatibility shim forwarding gzip helpers to ouroboros-codec. */
#include "http_content_encoding.h"

#include <ouroboros/codec/gzip.h>

int http_content_encoding_available(void)
{
   return ouro_gzip_available();
}

int http_gzip_compress(const void *input, size_t input_len, unsigned char **output,
                       size_t *output_len)
{
   return ouro_gzip_compress(input, input_len, output, output_len);
}

int http_gzip_decompress(const void *input, size_t input_len, size_t max_output, size_t max_ratio,
                         unsigned char **output, size_t *output_len)
{
   return ouro_gzip_decompress(input, input_len, max_output, max_ratio, output, output_len);
}
