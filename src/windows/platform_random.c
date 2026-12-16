/* platform_random.c: Windows random bytes forwarded to ouroboros-platform. */
#include "platform_random.h"

#include <ouroboros/platform/random.h>

int platform_random_bytes(void *buf, size_t len)
{
   return ouro_random_bytes(buf, len);
}
