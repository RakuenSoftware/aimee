/* modules/aws/aws_sigv4.c: shim over ouroboros/codec/aws_sigv4.h. */
#include "aws_sigv4.h"
#include <ouroboros/codec/aws_sigv4.h>

_Static_assert(sizeof(aws_sigv4_kv_t) == sizeof(ouro_aws_sigv4_kv_t), "aws_sigv4_kv_t mismatch");
_Static_assert(sizeof(aws_sigv4_request_t) == sizeof(ouro_aws_sigv4_request_t),
               "aws_sigv4_request_t mismatch");
_Static_assert(sizeof(aws_sigv4_result_t) == sizeof(ouro_aws_sigv4_result_t),
               "aws_sigv4_result_t mismatch");

void aws_sha256_hex(const unsigned char *data, size_t len, char out[65])
{
   ouro_aws_sha256_hex(data, len, out);
}

int aws_uri_encode(const char *in, int encode_slash, char *out, size_t cap)
{
   return ouro_aws_uri_encode(in, encode_slash, out, cap);
}

int aws_sigv4_sign(const aws_sigv4_request_t *req, aws_sigv4_result_t *out)
{
   return ouro_aws_sigv4_sign((const ouro_aws_sigv4_request_t *)req,
                              (ouro_aws_sigv4_result_t *)out);
}
