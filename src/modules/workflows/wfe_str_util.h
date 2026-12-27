/* wfe_str_util.h: shared ASCII case-insensitive string helpers for workflow policy. */
#ifndef AIMEE_WORKFLOWS_WFE_STR_UTIL_H
#define AIMEE_WORKFLOWS_WFE_STR_UTIL_H

#include <ctype.h>
#include <stddef.h>
#include <string.h>

static inline int eq_ci(const char *a, const char *b)
{
   if (!a || !b)
      return 0;
   while (*a && *b)
   {
      if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
         return 0;
      a++;
      b++;
   }
   return *a == *b;
}

/* Case-insensitive substring match (needle assumed lowercase). */
static inline int has_ci(const char *hay, const char *needle)
{
   if (!hay || !needle)
      return 0;
   size_t nl = strlen(needle);
   if (nl == 0)
      return 0;
   for (const char *p = hay; *p; p++)
   {
      size_t i = 0;
      while (i < nl && p[i] && (char)tolower((unsigned char)p[i]) == needle[i])
         i++;
      if (i == nl)
         return 1;
   }
   return 0;
}

#endif /* AIMEE_WORKFLOWS_WFE_STR_UTIL_H */
