/* hash_fnv1a.h: shared inline 32-bit and 64-bit FNV-1a hash helpers. */
#ifndef AIMEE_HASH_FNV1A_H
#define AIMEE_HASH_FNV1A_H 1

#include <stddef.h>
#include <stdint.h>

#define AIMEE_FNV1A_32_OFFSET        2166136261u
#define AIMEE_FNV1A_32_PRIME         16777619u
#define AIMEE_FNV1A_64_OFFSET        14695981039346656037ULL
#define AIMEE_FNV1A_64_LEGACY_OFFSET 1469598103934665603ULL
#define AIMEE_FNV1A_64_PRIME         1099511628211ULL

static inline uint32_t aimee_fnv1a_32_update(uint32_t h, const void *data, size_t len)
{
   const uint8_t *p = (const uint8_t *)data;
   for (size_t i = 0; i < len; i++)
   {
      h ^= (uint32_t)p[i];
      h *= AIMEE_FNV1A_32_PRIME;
   }
   return h;
}

static inline uint32_t aimee_fnv1a_32_str_update(uint32_t h, const char *s)
{
   if (!s)
      return h;
   for (const unsigned char *p = (const unsigned char *)s; *p; p++)
   {
      h ^= (uint32_t)*p;
      h *= AIMEE_FNV1A_32_PRIME;
   }
   return h;
}

static inline uint32_t aimee_fnv1a_32(const void *data, size_t len)
{
   return aimee_fnv1a_32_update(AIMEE_FNV1A_32_OFFSET, data, len);
}

static inline uint32_t aimee_fnv1a_32_str(const char *s)
{
   return aimee_fnv1a_32_str_update(AIMEE_FNV1A_32_OFFSET, s);
}

static inline uint64_t aimee_fnv1a_64_update(uint64_t h, const void *data, size_t len)
{
   const uint8_t *p = (const uint8_t *)data;
   for (size_t i = 0; i < len; i++)
   {
      h ^= (uint64_t)p[i];
      h *= AIMEE_FNV1A_64_PRIME;
   }
   return h;
}

static inline uint64_t aimee_fnv1a_64_str_update(uint64_t h, const char *s)
{
   if (!s)
      return h;
   for (const unsigned char *p = (const unsigned char *)s; *p; p++)
   {
      h ^= (uint64_t)*p;
      h *= AIMEE_FNV1A_64_PRIME;
   }
   return h;
}

static inline uint64_t aimee_fnv1a_64(const void *data, size_t len)
{
   return aimee_fnv1a_64_update(AIMEE_FNV1A_64_OFFSET, data, len);
}

static inline uint64_t aimee_fnv1a_64_str(const char *s)
{
   return aimee_fnv1a_64_str_update(AIMEE_FNV1A_64_OFFSET, s);
}

/* Legacy 19-digit FNV-1a 64-bit seed preserved for existing persisted IDs/keys. */
static inline uint64_t aimee_fnv1a_64_legacy(const void *data, size_t len)
{
   return aimee_fnv1a_64_update(AIMEE_FNV1A_64_LEGACY_OFFSET, data, len);
}

static inline uint64_t aimee_fnv1a_64_legacy_str(const char *s)
{
   return aimee_fnv1a_64_str_update(AIMEE_FNV1A_64_LEGACY_OFFSET, s);
}

#endif /* AIMEE_HASH_FNV1A_H */
