#ifndef AIMEE_WIRE_ENDIAN_H
#define AIMEE_WIRE_ENDIAN_H

#include <stdint.h>

static inline void aimee_put_u32be(uint8_t out[4], uint32_t value)
{
   out[0] = (uint8_t)((value >> 24) & 0xffu);
   out[1] = (uint8_t)((value >> 16) & 0xffu);
   out[2] = (uint8_t)((value >> 8) & 0xffu);
   out[3] = (uint8_t)(value & 0xffu);
}

static inline void aimee_put_u64be(uint8_t out[8], uint64_t value)
{
   for (int i = 0; i < 8; i++)
      out[i] = (uint8_t)((value >> (56 - i * 8)) & 0xffu);
}

static inline void aimee_put_u32le(uint8_t out[4], uint32_t value)
{
   out[0] = (uint8_t)(value & 0xffu);
   out[1] = (uint8_t)((value >> 8) & 0xffu);
   out[2] = (uint8_t)((value >> 16) & 0xffu);
   out[3] = (uint8_t)((value >> 24) & 0xffu);
}

static inline void aimee_put_u64le(uint8_t out[8], uint64_t value)
{
   for (int i = 0; i < 8; i++)
      out[i] = (uint8_t)((value >> (i * 8)) & 0xffu);
}

static inline uint32_t aimee_get_u32be(const uint8_t in[4])
{
   return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) | ((uint32_t)in[2] << 8) |
          (uint32_t)in[3];
}

static inline uint64_t aimee_get_u64be(const uint8_t in[8])
{
   uint64_t value = 0;
   for (int i = 0; i < 8; i++)
      value = (value << 8) | (uint64_t)in[i];
   return value;
}

static inline uint32_t aimee_get_u32le(const uint8_t in[4])
{
   return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) |
          ((uint32_t)in[3] << 24);
}

static inline uint64_t aimee_get_u64le(const uint8_t in[8])
{
   uint64_t value = 0;
   for (int i = 0; i < 8; i++)
      value |= ((uint64_t)in[i] << (i * 8));
   return value;
}

#endif /* AIMEE_WIRE_ENDIAN_H */
