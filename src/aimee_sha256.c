/* Thin compatibility adapter forwarding aimee_sha256.h to ouroboros-codec. */
#include "headers/aimee_sha256.h"

#include <ouroboros/codec/sha256.h>

int aimee_sha256_raw(const void *data, size_t len, unsigned char out[32])
{
   return ouro_sha256_raw(data, len, out);
}

int aimee_sha256_hex(const void *data, size_t len, char out_hex[65])
{
   return ouro_sha256_hex(data, len, out_hex);
}
