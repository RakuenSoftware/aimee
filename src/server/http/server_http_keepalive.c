#include "server_http_internal.h"
#include "server.h"
#include <ouroboros/connection/http1_server.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

int server_http_gzip_route_eligible(const char *path)
{
   /* An explicit allowlist keeps new and sensitive routes identity encoded.
    * Split literals keep the OpenAPI route scanner from mistaking policy data
    * for dispatch declarations. Adjacent literals are identical at runtime. */
   static const char *const allowed[] = {"/v1/"
                                         "responses",
                                         "/v1/"
                                         "completions",
                                         "/v1/"
                                         "embeddings",
                                         "/v1/"
                                         "messages",
                                         NULL};
   for (int i = 0; allowed[i]; i++)
      if (strcmp(path, allowed[i]) == 0)
         return 1;
   return 0;
}

int server_http_keepalive_route_eligible(const char *path)
{
   return !strstr(path, "/events") && !strstr(path, "/stream") && !strstr(path, "/live");
}

uint32_t server_http_enrollment_caps(uint32_t caps, int is_tcp, int mtls_authenticated,
                                     int native_tls, const char *bearer, const char *method,
                                     const char *path)
{
   /* An unscoped deployment bearer over verified native TLS may sign exactly
    * the CSR needed to leave optional-mTLS migration, or enroll an additional
    * client bearer without requiring a write-tier grant first. Route handlers
    * still enforce their own operation. */
   if (is_tcp && !mtls_authenticated && native_tls && bearer && bearer[0] &&
       strncmp(bearer, "scope:", 6) != 0 && method && path && strcmp(method, "POST") == 0)
   {
      if (strcmp(path, "/v1/cert/sign") == 0)
         return caps | CAP_DELEGATE;
      if (strcmp(path, "/v1/api/enroll_bearer") == 0)
         return caps | CAP_SESSION_ADMIN;
   }
   return caps;
}

/* Validate one unambiguous HTTP/1.1 message boundary before any data-plane
 * request is authenticated or dispatched. It also makes a connection safe to
 * reuse when keep-alive is enabled. */
int server_http_request_framing_valid(const char *request, size_t total)
{
   return ouro_http1_request_framing_valid(request, total);
}
