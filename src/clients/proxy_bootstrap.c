/* proxy_bootstrap.c: thin shim delegating to ouroboros-connection proxy.h. */
#include "proxy_bootstrap.h"
#include "log.h"
#include "platform_process.h"

#include <ouroboros/connection/proxy.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

_Static_assert(sizeof(proxy_config_t) == sizeof(ouro_proxy_config_t), "proxy_config layout");
_Static_assert(sizeof(proxy_bootstrap_t) == sizeof(ouro_proxy_bootstrap_t),
               "proxy_bootstrap layout");

static const char *const AIMEE_EXTRA_NO_PROXY[] = {
    "anthropic.com", "api.anthropic.com", "github.com", "api.github.com", NULL,
};

int proxy_parse_url(const char *url, proxy_config_t *out)
{
   return ouro_proxy_parse_url(url, (ouro_proxy_config_t *)out);
}

int proxy_should_use(const proxy_bootstrap_t *pb, const char *host)
{
   return ouro_proxy_should_use((const ouro_proxy_bootstrap_t *)pb, host);
}

void proxy_bootstrap_init(proxy_bootstrap_t *pb)
{
   if (!pb)
      return;
   ouro_proxy_bootstrap_init((ouro_proxy_bootstrap_t *)pb, AIMEE_EXTRA_NO_PROXY);
   if (pb->has_proxy)
      aimee_log(LOG_INFO, "proxy", "proxy detected: %s:%d", pb->https_proxy.host,
                pb->https_proxy.port);
   if (pb->ca_bundle[0])
      aimee_log(LOG_INFO, "proxy", "CA bundle: %s", pb->ca_bundle);
}

static proxy_bootstrap_t g_proxy;
static pthread_once_t g_proxy_once = PTHREAD_ONCE_INIT;

static void proxy_init_once(void)
{
   proxy_bootstrap_init(&g_proxy);
   if (g_proxy.no_proxy[0] && !getenv("NO_PROXY"))
      platform_setenv("NO_PROXY", g_proxy.no_proxy);
   if (g_proxy.has_proxy)
   {
      char proxy_str[PROXY_HOST_LEN + PROXY_AUTH_LEN + 32];
      if (g_proxy.https_proxy.auth[0])
         snprintf(proxy_str, sizeof(proxy_str), "http://%s@%s:%d", g_proxy.https_proxy.auth,
                  g_proxy.https_proxy.host, g_proxy.https_proxy.port);
      else
         snprintf(proxy_str, sizeof(proxy_str), "http://%s:%d", g_proxy.https_proxy.host,
                  g_proxy.https_proxy.port);
      if (!getenv("HTTPS_PROXY"))
         platform_setenv("HTTPS_PROXY", proxy_str);
   }
}

void proxy_bootstrap_init_global(void)
{
   pthread_once(&g_proxy_once, proxy_init_once);
}

const proxy_bootstrap_t *proxy_get(void)
{
   return &g_proxy;
}
