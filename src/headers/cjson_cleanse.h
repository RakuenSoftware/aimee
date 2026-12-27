#ifndef AIMEE_CJSON_CLEANSE_H
#define AIMEE_CJSON_CLEANSE_H 1

#include "cJSON.h"

#include <openssl/crypto.h>
#include <string.h>

/* Recursively scrub sensitive string values and keys in a cJSON tree before
 * freeing. Header-only so any TU that already links OpenSSL can share one
 * implementation without extra link dependencies. */
static inline void aimee_cjson_cleanse(cJSON *item)
{
   for (cJSON *p = item; p; p = p->next)
   {
      if (p->child)
         aimee_cjson_cleanse(p->child);
      if (p->valuestring)
         OPENSSL_cleanse(p->valuestring, strlen(p->valuestring));
      if (p->string)
         OPENSSL_cleanse(p->string, strlen(p->string));
   }
}

static inline void aimee_cjson_cleanse_delete(cJSON *item)
{
   aimee_cjson_cleanse(item);
   cJSON_Delete(item);
}

#endif /* AIMEE_CJSON_CLEANSE_H */
