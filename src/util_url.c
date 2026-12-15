/* util_url.c: thin compatibility shim forwarding canonical URL helpers to ouroboros-codec. */
#include "util_url.h"

#include <ouroboros/codec/url.h>

int util_url_host_is_case_insensitive(const char *host)
{
   return ouro_url_host_is_case_insensitive(host);
}

int util_url_is_ssh(const char *url)
{
   return ouro_url_is_ssh(url);
}

int util_url_is_remote(const char *url)
{
   return ouro_url_is_remote(url);
}

char *util_url_normalize(const char *url)
{
   return ouro_url_normalize(url);
}

char *util_url_workspace_parent(const char *project_url)
{
   return ouro_url_workspace_parent(project_url);
}
