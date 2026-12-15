/* kb_http_listener.c: bounded concurrent plain-HTTP listener backed by ouroboros-connection. */

#include "kb_http.h"
#include "kb/kb_login_throttle.h"
#include "kb_paths.h"
#include "log.h"
#include "modules/kb/c/kb_store.h"

#include <fcntl.h>
#include <ouroboros/connection/tcp_listener.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define KB_HTTP_BACKLOG      64
#define KB_HTTP_WORKERS      16
#define KB_HTTP_IO_TIMEOUT_S 60

void handle_connection(int fd);

static ouro_tcp_listener_t *g_listener = NULL;
char g_bearer_token[256];

static void serve_connection(int fd, const char *peer, void *user_ctx)
{
   (void)user_ctx;
   kb_login_throttle_set_peer(peer);
   handle_connection(fd);
   kb_login_throttle_set_peer("");
   kb_store_lease_release_idle();
}

static void bearer_marker_path(char *out, size_t n)
{
   snprintf(out, n, "%s/kb-bearer-sealed", kb_default_config_dir());
}

static int enforce_bearer_ratchet(int port)
{
   char marker[MAX_PATH_LEN];
   bearer_marker_path(marker, sizeof(marker));

   if (g_bearer_token[0])
   {
      struct stat st;
      if (stat(marker, &st) != 0)
      {
         int fd = open(marker, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
         if (fd >= 0)
         {
            close(fd);
            LOG_INFO("kb_http",
                     "kb bearer present; recorded %s — a later boot without a bearer "
                     "will now refuse to bind a non-loopback plain listener",
                     marker);
         }
      }
      return 0;
   }

   struct stat st;
   if (stat(marker, &st) == 0)
   {
      LOG_ERROR("kb_http",
                "refusing to bind 0.0.0.0:%d: this deployment was sealed with a kb bearer (%s "
                "exists) but none is configured now, so every privileged route would answer "
                "unauthenticated. Re-seal AIMEE_KB_API_BEARER_TOKEN through the first-boot Vault "
                "bootstrap, or remove that marker to deliberately return to an unauthenticated "
                "listener.",
                port, marker);
      return KB_HTTP_START_UNSAFE_BIND;
   }

   LOG_ERROR("kb_http",
             "refusing to bind 0.0.0.0:%d with no bearer configured; seal "
             "AIMEE_KB_API_BEARER_TOKEN through first-boot Vault bootstrap, or unset "
             "AIMEE_KB_HTTP_BIND to keep the unauthenticated listener process-local",
             port);
   return KB_HTTP_START_UNSAFE_BIND;
}

int kb_http_start(int port, const char *bearer_token)
{
   if (port <= 0)
      return 0;

   g_bearer_token[0] = '\0';
   if (bearer_token && bearer_token[0])
      snprintf(g_bearer_token, sizeof(g_bearer_token), "%s", bearer_token);

   const char *b = getenv("AIMEE_KB_HTTP_BIND");
   int bind_any = (b && b[0]) ? 1 : 0;

   int ratchet_rc = KB_HTTP_START_OK;
   if (bind_any && (ratchet_rc = enforce_bearer_ratchet(port)) != KB_HTTP_START_OK)
      return ratchet_rc;

   ouro_tcp_listener_config_t cfg = {
       .port = port,
       .bind_any = bind_any,
       .backlog = KB_HTTP_BACKLOG,
       .max_workers = KB_HTTP_WORKERS,
       .worker_stack_size = (size_t)16 * 1024 * 1024,
       .io_timeout_s = KB_HTTP_IO_TIMEOUT_S,
       .tcp_nodelay = 0,
       .mode = OURO_TCP_MODE_SLOT_PER_ACCEPT,
       .handler = serve_connection,
       .user_ctx = NULL,
   };

   ouro_tcp_listen_rc_t rc = ouro_tcp_listener_start(&cfg, &g_listener);
   if (rc == OURO_TCP_LISTEN_EADDRINUSE)
      return KB_HTTP_START_ADDRESS_IN_USE;
   if (rc != OURO_TCP_LISTEN_OK)
      return KB_HTTP_START_ERROR;

   LOG_INFO("kb_http", "listening on %s:%d", bind_any ? "0.0.0.0" : "127.0.0.1", port);
   return 0;
}

void kb_http_stop(void)
{
   if (!g_listener)
      return;
   ouro_tcp_listener_stop(g_listener);
   g_listener = NULL;
}
