/* util_url.h: canonical URL handling forwarded to ouroboros-codec. */
#ifndef DEC_UTIL_URL_H
#define DEC_UTIL_URL_H 1

#include <ouroboros/codec/url.h>

#ifdef __cplusplus
extern "C"
{
#endif

   static inline char *util_url_normalize(const char *url)
   {
      return ouro_url_normalize(url);
   }

   static inline char *util_url_workspace_parent(const char *project_url)
   {
      return ouro_url_workspace_parent(project_url);
   }

   static inline int util_url_is_ssh(const char *url)
   {
      return ouro_url_is_ssh(url);
   }

   static inline int util_url_is_remote(const char *url)
   {
      return ouro_url_is_remote(url);
   }

   static inline int util_url_host_is_case_insensitive(const char *host)
   {
      return ouro_url_host_is_case_insensitive(host);
   }

#ifdef __cplusplus
}
#endif

#endif /* DEC_UTIL_URL_H */
