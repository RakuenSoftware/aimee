/* vault_kek_cache.c: thin shim delegating to ouroboros-connection kek_cache.h. */
#include "vault_kek_cache.h"
#include <ouroboros/connection/kek_cache.h>

void vault_kek_cache_after_fork_child(void)
{
   ouro_kek_cache_after_fork_child();
}

int vault_kek_cache_put(const char *principal, const uint8_t kek[VAULT_KEK_LEN], long now_epoch)
{
   return ouro_kek_cache_put(principal, kek, now_epoch);
}

int vault_kek_cache_get(const char *principal, long now_epoch, uint8_t kek_out[VAULT_KEK_LEN])
{
   return ouro_kek_cache_get(principal, now_epoch, kek_out);
}

int vault_kek_cache_has(const char *principal, long now_epoch)
{
   return ouro_kek_cache_has(principal, now_epoch);
}

void vault_kek_cache_evict(const char *principal)
{
   ouro_kek_cache_evict(principal);
}

void vault_kek_cache_clear(void)
{
   ouro_kek_cache_clear();
}

int vault_kek_cache_count(long now_epoch)
{
   return ouro_kek_cache_count(now_epoch);
}
