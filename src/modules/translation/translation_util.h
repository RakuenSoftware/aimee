/* translation_util.h: shared helpers for IR frontend/backend translation units. */
#ifndef AIMEE_TRANSLATION_UTIL_H
#define AIMEE_TRANSLATION_UTIL_H

#include "cJSON.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline char *dupstr(const char *s)
{
   return s ? strdup(s) : NULL;
}

static inline const char *ostr(const cJSON *o, const char *k)
{
   const cJSON *it = cJSON_GetObjectItemCaseSensitive((cJSON *)o, k);
   return (it && cJSON_IsString(it)) ? it->valuestring : NULL;
}

/* Grow `*arr` (of element size `esz`) by one using power-of-two capacity
 * doubling (all callers start from NULL/0 and grow exclusively via grow1).
 * Returns the new zeroed slot or NULL on overflow/OOM. */
static inline void *grow1(void **arr, int *n, size_t esz)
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

/* Concatenate the text of a block array into a malloc'd string ("" if none). */
static inline char *blocks_text(const aimee_block_t *blocks, int n)
{
   size_t len = 0;
   for (int i = 0; i < n; i++)
      if (blocks[i].type == AIMEE_BLK_TEXT && blocks[i].text)
         len += strlen(blocks[i].text);
   char *s = malloc(len + 1);
   if (!s)
      return NULL;
   size_t pos = 0;
   for (int i = 0; i < n; i++)
   {
      if (blocks[i].type == AIMEE_BLK_TEXT && blocks[i].text)
      {
         size_t blen = strlen(blocks[i].text);
         memcpy(s + pos, blocks[i].text, blen);
         pos += blen;
      }
   }
   s[pos] = '\0';
   return s;
}

#endif /* AIMEE_TRANSLATION_UTIL_H */
