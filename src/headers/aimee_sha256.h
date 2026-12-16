/* aimee_sha256.h: shared SHA-256 primitive forwarded to ouroboros-codec. */
#ifndef AIMEE_SHA256_H
#define AIMEE_SHA256_H

#include <ouroboros/codec/sha256.h>
#include <stddef.h>

static inline int aimee_sha256_raw(const void *data, size_t len, unsigned char out[32])
{
   return ouro_sha256_raw(data, len, out);
}

static inline int aimee_sha256_hex(const void *data, size_t len, char out_hex[65])
{
   return ouro_sha256_hex(data, len, out_hex);
}

#endif /* AIMEE_SHA256_H */
