#ifndef AIMEE_WIRE_ENDIAN_H
#define AIMEE_WIRE_ENDIAN_H

#include "lib/endian_codec.h"

static inline void aimee_put_u32be(uint8_t out[4], uint32_t value)
{
   aimee_put_be32(out, value);
}

static inline void aimee_put_u64be(uint8_t out[8], uint64_t value)
{
   aimee_put_be64(out, value);
}

static inline void aimee_put_u32le(uint8_t out[4], uint32_t value)
{
   aimee_put_le32(out, value);
}

static inline void aimee_put_u64le(uint8_t out[8], uint64_t value)
{
   aimee_put_le64(out, value);
}

static inline uint32_t aimee_get_u32be(const uint8_t in[4])
{
   return aimee_get_be32(in);
}

static inline uint64_t aimee_get_u64be(const uint8_t in[8])
{
   return aimee_get_be64(in);
}

static inline uint32_t aimee_get_u32le(const uint8_t in[4])
{
   return aimee_get_le32(in);
}

static inline uint64_t aimee_get_u64le(const uint8_t in[8])
{
   return aimee_get_le64(in);
}

#endif /* AIMEE_WIRE_ENDIAN_H */
