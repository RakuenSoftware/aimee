/*
 * platform_random.h: portable cryptographic random number generation.
 */
#ifndef DEC_PLATFORM_RANDOM_H
#define DEC_PLATFORM_RANDOM_H 1

#include "platform.h"
#include <ouroboros/platform/random.h>
#include <stddef.h>

#ifdef AIMEE_WINDOWS
static inline int platform_random_bytes(void *buf, size_t len)
{
   return ouro_random_bytes(buf, len);
}
#else
int platform_random_bytes(void *buf, size_t len);
#endif

static inline int platform_random_hex(char *out, size_t hex_len)
{
   return ouro_random_hex(out, hex_len);
}

#endif /* DEC_PLATFORM_RANDOM_H */
