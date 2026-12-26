/* ct_equal.h: constant-time byte and string equality helpers. */
#ifndef AIMEE_LIB_CT_EQUAL_H
#define AIMEE_LIB_CT_EQUAL_H

#include <stddef.h>
#include <string.h>

static inline int aimee_ct_equal_bytes(const void *a, const void *b, size_t len)
{
   if (!a || !b)
      return 0;
   const volatile unsigned char *pa = (const volatile unsigned char *)a;
   const volatile unsigned char *pb = (const volatile unsigned char *)b;
   unsigned char diff = 0;
   for (size_t i = 0; i < len; i++)
      diff |= (unsigned char)(pa[i] ^ pb[i]);
   return diff == 0;
}

static inline int aimee_ct_equal(const char *a, const char *b)
{
   if (!a || !b)
      return 0;
   size_t la = strlen(a);
   size_t lb = strlen(b);
   if (la != lb)
      return 0;
   return aimee_ct_equal_bytes(a, b, la);
}

#endif /* AIMEE_LIB_CT_EQUAL_H */
