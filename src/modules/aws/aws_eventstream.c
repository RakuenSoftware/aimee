/* modules/aws/aws_eventstream.c: shim over ouroboros/codec/aws_eventstream.h. */
#include "aws_eventstream.h"
#include <ouroboros/codec/aws_eventstream.h>

_Static_assert(sizeof(aws_es_message_t) == sizeof(ouro_aws_es_message_t),
               "aws_es_message_t mismatch");

uint32_t aws_es_crc32(const uint8_t *buf, size_t len)
{
   return ouro_aws_es_crc32(buf, len);
}

aws_es_status_t aws_es_decode(const uint8_t *buf, size_t len, aws_es_message_t *out,
                              size_t *consumed)
{
   return (aws_es_status_t)ouro_aws_es_decode(buf, len, (ouro_aws_es_message_t *)out, consumed);
}

const char *aws_es_status_str(aws_es_status_t st)
{
   return ouro_aws_es_status_str((ouro_aws_es_status_t)st);
}
