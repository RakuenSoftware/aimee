/* kb_oidc_login_store.c — process-local pending-login store backed by ouroboros-connection. */

#include "kb_oidc_login_store.h"

#include <ouroboros/connection/oidc_login.h>
#include <pthread.h>

static ouro_oidc_login_store_t *g_store = NULL;
static pthread_once_t g_store_once = PTHREAD_ONCE_INIT;

static void init_store(void)
{
   g_store = ouro_oidc_login_store_create();
}

static ouro_oidc_login_store_t *store_get(void)
{
   pthread_once(&g_store_once, init_store);
   return g_store;
}

kb_oidc_login_store_result_t kb_oidc_login_store_put(const kb_oidc_login_pending_t *pending,
                                                     int64_t now, int ttl_seconds)
{
   return (kb_oidc_login_store_result_t)ouro_oidc_login_store_put(
       store_get(), (const ouro_oidc_login_pending_t *)pending, now, ttl_seconds);
}

kb_oidc_login_store_result_t kb_oidc_login_store_take(const char *state, int64_t now,
                                                      kb_oidc_login_pending_t *out)
{
   return (kb_oidc_login_store_result_t)ouro_oidc_login_store_take(
       store_get(), state, now, (ouro_oidc_login_pending_t *)out);
}

int kb_oidc_login_store_sweep(int64_t now)
{
   return ouro_oidc_login_store_sweep(store_get(), now);
}

int kb_oidc_login_store_count(int64_t now)
{
   return ouro_oidc_login_store_count(store_get(), now);
}

void kb_oidc_login_store_reset(void)
{
   ouro_oidc_login_store_reset(store_get());
}
