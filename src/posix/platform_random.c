/* platform_random.c: thin compatibility shim forwarding to ouroboros-platform. */
#include "platform_random.h"

#if defined(AIMEE_TEST_KB_STORE_RANDOM_IO_SEAM_H)
#include <stdio.h>

int platform_random_bytes(void *buf, size_t len)
{
   if (!buf && len != 0)
      return -1;
   FILE *f = fopen("/dev/urandom", "r");
   if (!f)
      return -1;
   size_t n = fread(buf, 1, len, f);
   fclose(f);
   return (n == len) ? 0 : -1;
}
#else
#include <ouroboros/platform/random.h>

int platform_random_bytes(void *buf, size_t len)
{
   return ouro_random_bytes(buf, len);
}
#endif
