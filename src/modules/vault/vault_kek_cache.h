#ifndef DEC_VAULT_KEK_CACHE_H
#define DEC_VAULT_KEK_CACHE_H 1

#include "vault_crypto.h"
#include <ouroboros/connection/kek_cache.h>
#include <stddef.h>
#include <stdint.h>

#define VAULT_KEK_CACHE_SLOTS       64
#define VAULT_KEK_CACHE_TTL_SECONDS 900

static inline int vault_kek_cache_put(const char *principal, const uint8_t kek[VAULT_KEK_LEN],
                                      long now_epoch)
{
   return ouro_kek_cache_put(principal, kek, now_epoch);
}

static inline int vault_kek_cache_get(const char *principal, long now_epoch,
                                      uint8_t kek_out[VAULT_KEK_LEN])
{
   return ouro_kek_cache_get(principal, now_epoch, kek_out);
}

static inline int vault_kek_cache_has(const char *principal, long now_epoch)
{
   return ouro_kek_cache_has(principal, now_epoch);
}

static inline void vault_kek_cache_evict(const char *principal)
{
   ouro_kek_cache_evict(principal);
}

static inline void vault_kek_cache_clear(void)
{
   ouro_kek_cache_clear();
}

static inline void vault_kek_cache_after_fork_child(void)
{
   ouro_kek_cache_after_fork_child();
}

static inline int vault_kek_cache_count(long now_epoch)
{
   return ouro_kek_cache_count(now_epoch);
}

#endif /* DEC_VAULT_KEK_CACHE_H */
