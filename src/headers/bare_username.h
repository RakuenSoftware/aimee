#ifndef AIMEE_BARE_USERNAME_H
#define AIMEE_BARE_USERNAME_H 1

#include <stddef.h>

/* Validate a bare host account username (1..32 chars, [A-Za-z0-9_][A-Za-z0-9._-]*).
 * Matches Linux username limits and the subject CHECK in kb_store/schema.sql. */
static inline int aimee_bare_username(const char *s)
{
   if (!s)
      return 0;
   size_t n = 0;
   while (n < 33 && s[n] != '\0')
      ++n;
   if (n == 0 || n > 32)
      return 0;
   unsigned char f = (unsigned char)s[0];
   if (!((f >= 'A' && f <= 'Z') || (f >= 'a' && f <= 'z') || (f >= '0' && f <= '9') || f == '_'))
      return 0;
   for (size_t i = 1; i < n; ++i)
   {
      unsigned char c = (unsigned char)s[i];
      if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == '-'))
         return 0;
   }
   return 1;
}

#endif /* AIMEE_BARE_USERNAME_H */
