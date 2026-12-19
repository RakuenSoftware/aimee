/* runtime_secret.c — process-memory credential cache forwarded to ouroboros-platform. */
#include "runtime_secret.h"

#include <ouroboros/platform/runtime_secret.h>

void runtime_secret_wipe(void *ptr, size_t len)
{
   ouro_runtime_secret_wipe(ptr, len);
}

int runtime_secret_store(const char *name, const char *value)
{
   return ouro_runtime_secret_store(name, value);
}

int runtime_secret_get(const char *name, char *out, size_t out_len)
{
   return ouro_runtime_secret_get(name, out, out_len);
}

int runtime_secret_has(const char *name)
{
   return ouro_runtime_secret_has(name);
}

void runtime_secret_remove(const char *name)
{
   ouro_runtime_secret_remove(name);
}

void runtime_secret_clear(void)
{
   ouro_runtime_secret_clear();
}
