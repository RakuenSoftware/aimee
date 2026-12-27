/* hex_codec.h: header-only lowercase/uppercase hex encode, decode, and validation. */
#ifndef AIMEE_LIB_HEX_CODEC_H
#define AIMEE_LIB_HEX_CODEC_H

#include <stddef.h>

static inline void aimee_hex_encode_lower_raw(const unsigned char *in, size_t n, char *out)
{
   static const char digits[] = "0123456789abcdef";
   for (size_t i = 0; i < n; i++)
   {
      out[i * 2] = digits[in[i] >> 4];
      out[i * 2 + 1] = digits[in[i] & 0x0fu];
   }
}

static inline void aimee_hex_encode_lower(const unsigned char *in, size_t n, char *out)
{
   aimee_hex_encode_lower_raw(in, n, out);
   out[n * 2] = '\0';
}

static inline void aimee_hex_encode_upper(const unsigned char *in, size_t n, char *out)
{
   static const char digits[] = "0123456789ABCDEF";
   for (size_t i = 0; i < n; i++)
   {
      out[i * 2] = digits[in[i] >> 4];
      out[i * 2 + 1] = digits[in[i] & 0x0fu];
   }
   out[n * 2] = '\0';
}

static inline int aimee_hex_nibble(char c)
{
   if (c >= '0' && c <= '9')
      return c - '0';
   if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
   if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
   return -1;
}

static inline int aimee_hex_decode(const char *hex, size_t hex_len, unsigned char *out,
                                   size_t out_len)
{
   if (!hex || !out || hex_len != out_len * 2)
      return -1;
   for (size_t i = 0; i < out_len; i++)
   {
      int hi = aimee_hex_nibble(hex[i * 2]);
      int lo = aimee_hex_nibble(hex[i * 2 + 1]);
      if (hi < 0 || lo < 0)
         return -1;
      out[i] = (unsigned char)((hi << 4) | lo);
   }
   return 0;
}

static inline int aimee_hex_nibble_lower(char c)
{
   if (c >= '0' && c <= '9')
      return c - '0';
   if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
   return -1;
}

static inline int aimee_hex_decode_lower_n(const char *hex, unsigned char *out, size_t out_len)
{
   if (!hex || !out)
      return -1;
   for (size_t i = 0; i < out_len; i++)
   {
      int hi = aimee_hex_nibble_lower(hex[i * 2]);
      if (hi < 0)
         return -1;
      int lo = aimee_hex_nibble_lower(hex[i * 2 + 1]);
      if (lo < 0)
         return -1;
      out[i] = (unsigned char)((hi << 4) | lo);
   }
   return 0;
}

static inline int aimee_hex_decode_lower(const char *hex, unsigned char *out, size_t out_len)
{
   if (aimee_hex_decode_lower_n(hex, out, out_len) != 0)
      return -1;
   return hex[out_len * 2] == '\0' ? 0 : -1;
}

static inline int aimee_hex_is_lower_exact(const char *s, size_t expected_len)
{
   if (!s)
      return 0;
   for (size_t i = 0; i < expected_len; i++)
   {
      char c = s[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
         return 0;
   }
   return s[expected_len] == '\0';
}

static inline int aimee_hex_is_lower_range(const char *s, size_t min_len, size_t max_len)
{
   if (!s)
      return 0;
   size_t n = 0;
   for (; s[n]; n++)
   {
      if (n >= max_len)
         return 0;
      char c = s[n];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
         return 0;
   }
   return n >= min_len;
}

#endif /* AIMEE_LIB_HEX_CODEC_H */
