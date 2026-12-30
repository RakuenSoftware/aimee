/* b64_util.h: shared base64url helpers with explicit buffer cleansing. */
#ifndef AIMEE_B64_UTIL_H
#define AIMEE_B64_UTIL_H

#include <aimee/core/codec/base64.h>
#include <limits.h>
#include <openssl/crypto.h>
#include <stddef.h>
#include <stdint.h>

static inline int aimee_b64url_encode_bounded(const uint8_t *value, size_t len, char *out,
                                              size_t cap, size_t max_encoded, size_t *out_len)
{
   if (out && cap)
      OPENSSL_cleanse(out, cap);
   if (out_len)
      *out_len = 0;
   if (!value || !out || !out_len || len > (INT_MAX - 2) / 4 * 3)
      return -1;
   size_t padded = aimee_codec_base64_capacity(len, AIMEE_BASE64_STANDARD);
   if (!padded || (max_encoded > 0 && padded - 1 >= max_encoded))
      return -1;
   return aimee_codec_base64_encode(value, len, out, cap, AIMEE_BASE64_URL, out_len) ? 0 : -1;
}

static inline int aimee_b64url_decode_bounded(const char *value, size_t len, uint8_t *out,
                                              size_t cap, size_t max_input, size_t *out_len)
{
   if (out && cap)
      OPENSSL_cleanse(out, cap);
   if (out_len)
      *out_len = 0;
   if (!value || !len || !out || !out_len || (max_input > 0 && len > max_input))
      return -1;
   if (!aimee_codec_base64_decode(value, len, out, cap, AIMEE_BASE64_URL_CANONICAL, out_len))
   {
      OPENSSL_cleanse(out, cap);
      return -1;
   }
   return 0;
}

#endif /* AIMEE_B64_UTIL_H */
