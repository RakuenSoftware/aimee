/* web_search_breaker.c: shim over ouroboros/connection/breaker.h. */
#include "web_search_breaker.h"
#include <ouroboros/connection/breaker.h>
#include <pthread.h>

#define BREAKER_MAX_ENGINES 8

static pthread_once_t g_breaker_once = PTHREAD_ONCE_INIT;
static ouro_breaker_t *g_breaker = NULL;

static void init_breaker_once(void)
{
   g_breaker = ouro_breaker_create(BREAKER_MAX_ENGINES, WEB_BREAKER_THRESHOLD,
                                   WEB_BREAKER_COOLDOWN_SECONDS);
}

static ouro_breaker_t *get_breaker(void)
{
   pthread_once(&g_breaker_once, init_breaker_once);
   return g_breaker;
}

int web_search_breaker_allow(const char *engine)
{
   return ouro_breaker_allow(get_breaker(), engine);
}

void web_search_breaker_report(const char *engine, int ok)
{
   ouro_breaker_report(get_breaker(), engine, ok);
}

int web_search_breaker_is_open(const char *engine)
{
   return ouro_breaker_is_open(get_breaker(), engine);
}

void web_search_breaker_reset_all(void)
{
   ouro_breaker_reset_all(get_breaker());
}

void web_search_breaker_set_clock(long (*now)(void))
{
   ouro_breaker_set_clock(get_breaker(), now);
}
