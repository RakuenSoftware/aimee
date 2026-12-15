/* secret_store.c: Linux secret backend forwarded to ouroboros-platform. */
#include "secrets_internal.h"
#include "log.h"

#include <ouroboros/platform/secret_store.h>

#define AIMEE_LIBSECRET_SCHEMA "com.aimee.secret"

static int libsecret_store(const char *service, const char *key, const char *value)
{
   return ouro_secret_libsecret_store(AIMEE_LIBSECRET_SCHEMA, "aimee", service, key, value);
}

static int libsecret_load(const char *service, const char *key, char *buf, size_t len)
{
   return ouro_secret_libsecret_load(AIMEE_LIBSECRET_SCHEMA, service, key, buf, len);
}

static int libsecret_remove(const char *service, const char *key)
{
   return ouro_secret_libsecret_remove(AIMEE_LIBSECRET_SCHEMA, service, key);
}

static const db1_secret_backend_t libsecret_backend = {
    .store = libsecret_store,
    .load = libsecret_load,
    .remove = libsecret_remove,
    .name = "libsecret",
};

const db1_secret_backend_t *db1_secret_backend_detect(const db1_secret_backend_t *file_fallback)
{
   if (ouro_secret_libsecret_probe(AIMEE_LIBSECRET_SCHEMA, "aimee", "__aimee_probe"))
   {
      LOG_DEBUG("secret", "secret backend: libsecret");
      return &libsecret_backend;
   }
   LOG_DEBUG("secret", "secret backend: file");
   return file_fallback;
}
