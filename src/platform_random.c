/* platform_random.c: thin compatibility shim forwarding to ouroboros-platform. */
#include "platform_random.h"

#include <ouroboros/platform/random.h>

int platform_random_hex(char *out, size_t hex_len)
{
   return ouro_random_hex(out, hex_len);
}
