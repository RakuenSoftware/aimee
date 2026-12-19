/* kb_client_ws.c: aimee-server's /v1/events WebSocket subscriber backed by ouroboros-connection. */
#include "kb_client_cache.h"
#include "kb_client_internal.h"
#include "kb_client_ws.h"
#include "log.h"
#include "runtime_secret.h"
#include <ouroboros/connection/ws.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void *ws_thread(void *arg)
{
   (void)arg;
   int backoff = 1;
   for (;;)
   {
      const char *base = kb_client_v1_base_url();
      if (!base)
      {
         sleep(5);
         continue;
      }

      char tok[512] = "";
      (void)runtime_secret_get("AIMEE_KB_API_BEARER_TOKEN", tok, sizeof(tok));
      const char *ca = getenv("AIMEE_KB_API_CA_BUNDLE");
      ouro_ws_client_t *c = ouro_ws_client_open(base, "/v1/events", tok[0] ? tok : NULL,
                                                (ca && ca[0]) ? ca : NULL, 10000);
      runtime_secret_wipe(tok, sizeof(tok));
      if (!c)
      {
         sleep(backoff);
         if (backoff < 30)
            backoff *= 2;
         continue;
      }
      aimee_log(LOG_INFO, "kbws.client", "subscribed to %s/v1/events", base);
      backoff = 1;
      char frame[2048];
      for (;;)
      {
         int n = ouro_ws_client_read(c, frame, sizeof(frame));
         if (n <= 0)
            break; /* disconnected -> reconnect */
         if (strstr(frame, "\"type\":\"invalidation\""))
            kb_cache_invalidate_all();
      }
      ouro_ws_client_close(c);
      aimee_log(LOG_WARN, "kbws.client", "events stream dropped; reconnecting");
      sleep(backoff);
      if (backoff < 30)
         backoff *= 2;
   }
   return NULL;
}

static pthread_once_t g_started = PTHREAD_ONCE_INIT;

static void start_once(void)
{
   pthread_t t;
   if (pthread_create(&t, NULL, ws_thread, NULL) == 0)
      pthread_detach(t);
}

void kb_client_ws_start(void)
{
   if (!kb_cache_enabled())
      return;
   if (!kb_client_v1_base_url())
      return; /* only meaningful over the HTTP(S) transport */
   pthread_once(&g_started, start_once);
}
