/* utf8_valid.h: header-only strict RFC 3629 UTF-8 validators. */
#ifndef AIMEE_LIB_UTF8_VALID_H
#define AIMEE_LIB_UTF8_VALID_H

#include <stddef.h>

static inline int aimee_utf8_valid_impl(const unsigned char *p, size_t n, int allow_nul)
{
   size_t i = 0;
   while (i < n)
   {
      unsigned char lead = p[i++];
      if (!allow_nul && lead == 0)
         return 0;
      if (lead < 0x80)
         continue;
      size_t need;
      unsigned char second_min = 0x80;
      unsigned char second_max = 0xbf;
      if (lead >= 0xc2 && lead <= 0xdf)
         need = 1;
      else if (lead >= 0xe0 && lead <= 0xef)
      {
         need = 2;
         if (lead == 0xe0)
            second_min = 0xa0;
         else if (lead == 0xed)
            second_max = 0x9f;
      }
      else if (lead >= 0xf0 && lead <= 0xf4)
      {
         need = 3;
         if (lead == 0xf0)
            second_min = 0x90;
         else if (lead == 0xf4)
            second_max = 0x8f;
      }
      else
         return 0;
      if (need > n - i || p[i] < second_min || p[i] > second_max)
         return 0;
      for (size_t j = 1; j < need; j++)
         if (p[i + j] < 0x80 || p[i + j] > 0xbf)
            return 0;
      i += need;
   }
   return 1;
}

static inline int aimee_utf8_valid(const unsigned char *p, size_t n)
{
   return aimee_utf8_valid_impl(p, n, 1);
}

static inline int aimee_utf8_valid_nonul(const unsigned char *p, size_t n)
{
   return aimee_utf8_valid_impl(p, n, 0);
}

#endif /* AIMEE_LIB_UTF8_VALID_H */
