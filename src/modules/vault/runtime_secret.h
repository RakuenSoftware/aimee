#ifndef AIMEE_RUNTIME_SECRET_H
#define AIMEE_RUNTIME_SECRET_H 1

#include <ouroboros/platform/runtime_secret.h>
#include <stddef.h>

static inline int runtime_secret_store(const char *name, const char *value)
{
   return ouro_runtime_secret_store(name, value);
}

static inline int runtime_secret_get(const char *name, char *out, size_t out_len)
{
   return ouro_runtime_secret_get(name, out, out_len);
}

static inline int runtime_secret_has(const char *name)
{
   return ouro_runtime_secret_has(name);
}

static inline void runtime_secret_remove(const char *name)
{
   ouro_runtime_secret_remove(name);
}

static inline void runtime_secret_wipe(void *ptr, size_t len)
{
   ouro_runtime_secret_wipe(ptr, len);
}

static inline void runtime_secret_clear(void)
{
   ouro_runtime_secret_clear();
}

#endif /* AIMEE_RUNTIME_SECRET_H */
