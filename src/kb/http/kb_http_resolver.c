/* kb_http_resolver.c: out-of-process DNS helper forwarded to ouroboros-connection. */
#include <ouroboros/connection/http_resolver_protocol.h>

int main(void)
{
   return ouro_dns_resolver_main();
}
