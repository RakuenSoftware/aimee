/* vault_custody_pkcs11.c: PKCS#11 custody provider forwarded to ouroboros-platform. */
#include "vault_custody_pkcs11.h"
#include "runtime_secret.h"
#include "vault_crypto.h"

#include <openssl/crypto.h>
#include <ouroboros/platform/pkcs11.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(VAULT_KEK_LEN == OURO_PKCS11_KEK_LEN, "KEK length must match ouro_pkcs11");

static pthread_once_t g_p11_once = PTHREAD_ONCE_INIT;
static ouro_pkcs11_t *g_p11 = NULL;

static void p11_init(void)
{
   g_p11 = ouro_pkcs11_create();
}

static ouro_pkcs11_t *p11_ctx(void)
{
   pthread_once(&g_p11_once, p11_init);
   return g_p11;
}

static int build_cfg(ouro_pkcs11_config_t *cfg, char pin[256])
{
   memset(cfg, 0, sizeof(*cfg));
   pin[0] = '\0';
   if (!runtime_secret_get("AIMEE_VAULT_PKCS11_PIN", pin, 256))
      return -1;
   cfg->module_path = getenv("AIMEE_VAULT_PKCS11_MODULE");
   const char *slot_s = getenv("AIMEE_VAULT_PKCS11_SLOT");
   if (slot_s && slot_s[0])
   {
      cfg->has_slot_index = 1;
      cfg->slot_index = strtoul(slot_s, NULL, 10);
   }
   cfg->pin = pin;
   const char *label = getenv("AIMEE_VAULT_PKCS11_LABEL");
   cfg->key_label = (label && label[0]) ? label : "aimee-kek";
   return 0;
}

static int get_kek(void *v, uint8_t out[VAULT_KEK_LEN])
{
   (void)v;
   ouro_pkcs11_config_t cfg;
   char pin[256];
   if (build_cfg(&cfg, pin) != 0)
      return -1;
   int rc = ouro_pkcs11_get_kek(p11_ctx(), &cfg, out);
   OPENSSL_cleanse(pin, sizeof(pin));
   return rc;
}

static int is_sealed(void *v)
{
   (void)v;
   return ouro_pkcs11_is_sealed(p11_ctx());
}

static int unseal(void *v, const void *p, size_t n)
{
   (void)v;
   (void)p;
   (void)n;
   ouro_pkcs11_config_t cfg;
   char pin[256];
   if (build_cfg(&cfg, pin) != 0)
      return -1;
   int rc = ouro_pkcs11_open(p11_ctx(), &cfg);
   OPENSSL_cleanse(pin, sizeof(pin));
   return rc;
}

static int seal(void *v)
{
   (void)v;
   return ouro_pkcs11_seal(p11_ctx());
}

static int rotate(void *v, const char *a, int *b, int *c, char *d, size_t e, char *f, size_t g)
{
   (void)v;
   (void)a;
   (void)b;
   (void)c;
   (void)d;
   (void)e;
   (void)f;
   (void)g;
   return -1;
}

static const vault_custody_provider_t g_provider = {
    .name = "pkcs11",
    .ctx = NULL,
    .get_kek = get_kek,
    .rotate = rotate,
    .is_sealed = is_sealed,
    .unseal = unseal,
    .seal = seal,
};

const vault_custody_provider_t *vault_custody_pkcs11_provider(void)
{
   return &g_provider;
}
