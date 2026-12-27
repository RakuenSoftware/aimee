/* posix/web_egress.c: SSRF-safe HTTP egress.
 * Delegates IPv4/IPv6 deny-list, IPv6 transition normalization, URL splitting,
 * and DNS-pinned resolution to ouroboros/connection/egress_guard.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "aimee.h"
#include "agent_exec.h"
#include "log.h"
#include "web_egress.h"
#include <ouroboros/connection/egress_guard.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int web_egress_addr_blocked(const struct sockaddr *sa)
{
   return ouro_egress_addr_blocked(sa);
}

int web_egress_private_endpoint_allowed(void)
{
   const char *v = getenv("AIMEE_SEARCH_ALLOW_PRIVATE_ENDPOINT");
   return (v && v[0] == '1' && v[1] == '\0') ? 1 : 0;
}

char *web_egress_fetch_pinned(const char *url, web_egress_policy_t policy,
                              const char *extra_headers, int timeout_ms, size_t max_bytes,
                              char *pinned_out, size_t pinned_out_len, const char **err)
{
   if (pinned_out && pinned_out_len)
      pinned_out[0] = '\0';
   const char *local_err = NULL;
   if (!err)
      err = &local_err;
   *err = NULL;

   char scheme[8], host[256];
   int port = 0;
   if (ouro_egress_split_http_url(url, scheme, sizeof(scheme), host, sizeof(host), &port, err) != 0)
      return NULL;

   char pinned[64];
   if (ouro_egress_resolve_pinned(host, 0, pinned, err) != 0)
   {
      if (policy == WEB_EGRESS_CONFIGURED && web_egress_private_endpoint_allowed())
      {
         aimee_log(LOG_INFO, "web_egress",
                   "configured endpoint %s resolves to a private address; permitted by "
                   "AIMEE_SEARCH_ALLOW_PRIVATE_ENDPOINT",
                   host);
         *err = NULL;
         if (ouro_egress_resolve_pinned(host, 1, pinned, err) != 0)
            return NULL;
      }
      else
      {
         return NULL;
      }
   }

   if (pinned_out && pinned_out_len)
      snprintf(pinned_out, pinned_out_len, "%s", pinned);
   char *resp = NULL;
   int status = agent_http_get_pinned(url, pinned, extra_headers, &resp, timeout_ms);
   if (status < 0 || !resp)
   {
      free(resp);
      *err = "fetch failed";
      return NULL;
   }
   if (status >= 300 && status < 400)
   {
      free(resp);
      *err = "redirected; pass the final URL (redirects are not followed for egress safety)";
      return NULL;
   }
   if (status != 200)
   {
      free(resp);
      *err = "non-200 response";
      return NULL;
   }
   if (max_bytes && strlen(resp) > max_bytes)
      resp[max_bytes] = '\0';
   return resp;
}

char *web_egress_fetch(const char *url, web_egress_policy_t policy, const char *extra_headers,
                       int timeout_ms, size_t max_bytes, const char **err)
{
   return web_egress_fetch_pinned(url, policy, extra_headers, timeout_ms, max_bytes, NULL, 0, err);
}
