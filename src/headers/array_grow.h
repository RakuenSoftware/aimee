/* array_grow.h: power-of-two element growth helper for dynamically sized C arrays. */
#ifndef AIMEE_ARRAY_GROW_H
#define AIMEE_ARRAY_GROW_H 1

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Grow `*arr` (of element size `esz`) by one using power-of-two capacity
 * doubling (callers start from NULL/0 and grow exclusively via this helper).
 * Returns the new zeroed slot or NULL on overflow/OOM. */
static inline void *aimee_array_grow1(void **arr, int *n, size_t esz)
{
   int cur = *n;
   if (cur < 0 || esz == 0)
      return NULL;
   if (cur == 0 || (cur & (cur - 1)) == 0)
   {
      size_t next_cap = cur == 0 ? 1 : (size_t)cur * 2;
      if (next_cap > SIZE_MAX / esz)
         return NULL;
      void *p = realloc(*arr, next_cap * esz);
      if (!p)
         return NULL;
      *arr = p;
   }
   void *slot = (char *)(*arr) + (size_t)cur * esz;
   memset(slot, 0, esz);
   (*n)++;
   return slot;
}

#endif /* AIMEE_ARRAY_GROW_H */
