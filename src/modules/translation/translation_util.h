/* translation_util.h: shared helpers for IR frontend/backend translation units. */
#ifndef AIMEE_TRANSLATION_UTIL_H
#define AIMEE_TRANSLATION_UTIL_H

#include "cJSON.h"

#include <stddef.h>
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

/* Grow `*arr` (of element size `esz`) by one, return the new (zeroed) slot or NULL. */
static inline void *grow1(void **arr, int *n, size_t esz)
{
   void *p = realloc(*arr, (size_t)(*n + 1) * esz);
   if (!p)
      return NULL;
   *arr = p;
   void *slot = (char *)p + (size_t)(*n) * esz;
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
