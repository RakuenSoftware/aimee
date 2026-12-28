/* secure_zero.h: portable, non-elidable zeroization for secret/token buffers. */
#ifndef AIMEE_SECURE_ZERO_H
#define AIMEE_SECURE_ZERO_H

#include <stddef.h>

static inline void aimee_secure_zero(void *p, size_t n)
{
   if (!p || !n)
      return;
   volatile unsigned char *v = (volatile unsigned char *)p;
   while (n--)
      *v++ = 0;
}

#endif /* AIMEE_SECURE_ZERO_H */
