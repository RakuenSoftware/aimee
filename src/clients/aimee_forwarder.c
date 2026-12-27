/* aimee-forwarder: loopback TCP<->UNIX-socket bridge forwarded to ouroboros-platform. */
#include <ouroboros/platform/tcp_forwarder.h>

#include <stdlib.h>

#define DEFAULT_PORT 3129
#define DEFAULT_SOCK "/run/aimee/aimee-http.sock"
#define MAX_CHILDREN 256

int main(void)
{
   const char *sock = getenv("AIMEE_FORWARDER_SOCK");
   if (!sock || !sock[0])
      sock = DEFAULT_SOCK;
   int port = DEFAULT_PORT;
   const char *ps = getenv("AIMEE_FORWARDER_PORT");
   if (ps && ps[0])
   {
      int p = atoi(ps);
      if (p > 0 && p < 65536)
         port = p;
   }

   ouro_tcp_forwarder_config_t cfg = {
       .listen_port = port,
       .uds_path = sock,
       .max_children = MAX_CHILDREN,
       .idle_timeout_ms = 300000,
   };
   return ouro_tcp_forwarder_run(&cfg);
}
