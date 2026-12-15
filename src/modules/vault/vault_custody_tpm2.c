/* vault_custody_tpm2.c: TPM 2.0 custody provider forwarded to ouroboros-platform. */
#include "vault_custody_tpm2.h"
#include "config.h"
#include "vault_crypto.h"
#include "vault_server_key.h"

#include <ouroboros/platform/tpm2.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(VAULT_KEK_LEN == OURO_TPM2_KEK_LEN, "KEK length mismatch");
_Static_assert(sizeof(vault_tpm2_reseal_receipt_t) == sizeof(ouro_tpm2_reseal_receipt_t),
               "reseal receipt size mismatch");

static int aimee_tpm2_resolve_config(char *tcti_out, size_t tcti_cap, char *blob_path_out,
                                     size_t blob_path_cap, uint32_t *nv_index_out)
{
   char cfg_tcti[CONFIG_COPY_MAX];
   char cfg_blob_path[CONFIG_COPY_MAX];
   char cfg_nv_index[CONFIG_COPY_MAX];
   config_vault_tpm2_tcti_copy(cfg_tcti, sizeof(cfg_tcti));
   config_vault_tpm2_blob_path_copy(cfg_blob_path, sizeof(cfg_blob_path));
   config_vault_tpm2_nv_index_copy(cfg_nv_index, sizeof(cfg_nv_index));

   const char *env_tcti = getenv("AIMEE_VAULT_TPM2_TCTI");
   const char *tcti = (env_tcti && env_tcti[0]) ? env_tcti
                      : (cfg_tcti[0] != 0)      ? cfg_tcti
                                                : CONFIG_DEFAULT_VAULT_TPM2_TCTI;
   snprintf(tcti_out, tcti_cap, "%s", tcti);

   const char *env_blob = getenv("AIMEE_VAULT_TPM2_BLOB_PATH");
   if (env_blob && env_blob[0])
      snprintf(blob_path_out, blob_path_cap, "%s", env_blob);
   else if (cfg_blob_path[0])
      snprintf(blob_path_out, blob_path_cap, "%s", cfg_blob_path);
   else
   {
      const char *base = config_default_dir();
      if (!base || !base[0])
         return -1;
      snprintf(blob_path_out, blob_path_cap, "%s/vault/tpm2-kek.blob", base);
   }

   const char *env_nv = getenv("AIMEE_VAULT_TPM2_NV_INDEX");
   const char *nvs = (env_nv && env_nv[0])    ? env_nv
                     : (cfg_nv_index[0] != 0) ? cfg_nv_index
                                              : CONFIG_DEFAULT_VAULT_TPM2_NV_INDEX;
   char *nv_end = NULL;
   unsigned long nv_val = strtoul(nvs, &nv_end, 0);
   if (!nv_end || *nv_end != '\0' || nv_val == 0 || nv_val > 0xFFFFFFFFUL)
      return -1;
   *nv_index_out = (uint32_t)nv_val;
   return 0;
}

static int aimee_tpm2_derive_auth(const uint8_t *root, size_t root_len, const uint8_t *salt,
                                  size_t salt_len, uint8_t out[OURO_TPM2_KEK_LEN])
{
   return vault_kek_derive(root, root_len, salt, salt_len, out);
}

static pthread_once_t g_hooks_once = PTHREAD_ONCE_INIT;

static void register_hooks(void)
{
   ouro_tpm2_hooks_t hooks = {
       .resolve_config = aimee_tpm2_resolve_config,
       .derive_auth = aimee_tpm2_derive_auth,
   };
   ouro_tpm2_set_hooks(&hooks);
}

static void ensure_hooks(void)
{
   pthread_once(&g_hooks_once, register_hooks);
}

static int tpm2_get_kek(void *vctx, uint8_t kek[VAULT_KEK_LEN])
{
   (void)vctx;
   ensure_hooks();
   return ouro_tpm2_get_kek(kek);
}

static int tpm2_rotate(void *vctx, const char *server_principal, int *out_principals,
                       int *out_creds, char *backup_path, size_t backup_path_len, char *errbuf,
                       size_t errlen)
{
   (void)vctx;
   (void)server_principal;
   (void)out_principals;
   (void)out_creds;
   (void)backup_path;
   (void)backup_path_len;
   if (errbuf && errlen)
   {
      const char *msg =
          ouro_tpm2_available()
              ? "tpm2 custody KEK rotation must run via the coordinated vault-rotate flow"
              : "aimee built without TPM2 support (rebuild WITH_TPM2=1)";
      snprintf(errbuf, errlen, "%s", msg);
   }
   return -1;
}

static int tpm2_is_sealed(void *vctx)
{
   (void)vctx;
   ensure_hooks();
   return ouro_tpm2_is_sealed();
}

static int tpm2_unseal(void *vctx, const void *params, size_t len)
{
   (void)vctx;
   ensure_hooks();
   return ouro_tpm2_unseal(params, len);
}

static int tpm2_seal(void *vctx)
{
   (void)vctx;
   ensure_hooks();
   return ouro_tpm2_seal();
}

static int tpm2_local_status(void *vctx, unsigned timeout_ms)
{
   (void)vctx;
   ensure_hooks();
   return ouro_tpm2_local_status(timeout_ms);
}

static void tpm2_after_fork_child(void *vctx)
{
   (void)vctx;
   ouro_tpm2_after_fork_child();
}

static int tpm2_authorization_preflight(void *vctx, const void *secret, size_t secret_len,
                                        uint64_t expected_generation)
{
   (void)vctx;
   ensure_hooks();
   return ouro_tpm2_authorization_preflight(secret, secret_len, expected_generation);
}

static int tpm2_typed_unseal(void *vctx, const void *secret, size_t secret_len)
{
   (void)vctx;
   ensure_hooks();
   return ouro_tpm2_typed_unseal(secret, secret_len);
}

static int tpm2_authorization_preflight_current(void *vctx, const void *secret, size_t secret_len,
                                                uint64_t *generation)
{
   (void)vctx;
   ensure_hooks();
   return ouro_tpm2_authorization_preflight_current(secret, secret_len, generation);
}

static const vault_custody_provider_t g_tpm2_provider = {
    .name = "tpm2",
    .ctx = NULL,
    .get_kek = tpm2_get_kek,
    .rotate = tpm2_rotate,
    .is_sealed = tpm2_is_sealed,
    .unseal = tpm2_unseal,
    .seal = tpm2_seal,
    .local_status = tpm2_local_status,
    .after_fork_child = tpm2_after_fork_child,
    .authorization_preflight = tpm2_authorization_preflight,
    .typed_unseal = tpm2_typed_unseal,
    .authorization_preflight_current = tpm2_authorization_preflight_current,
};

const vault_custody_provider_t *vault_custody_tpm2_provider(void)
{
   ensure_hooks();
   return &g_tpm2_provider;
}

int vault_custody_tpm2_provision(const uint8_t kek[VAULT_KEK_LEN], const char *secret, char *errbuf,
                                 size_t errlen)
{
   ensure_hooks();
   return ouro_tpm2_provision(kek, secret, errbuf, errlen);
}

int vault_custody_tpm2_reseal(const uint8_t new_kek[VAULT_KEK_LEN], const char *secret)
{
   ensure_hooks();
   return ouro_tpm2_reseal(new_kek, secret);
}

int vault_custody_tpm2_nv_generation(const char *secret, uint64_t *out_gen)
{
   ensure_hooks();
   return ouro_tpm2_nv_generation(secret, out_gen);
}

int vault_custody_tpm2_reseal_prepare(const uint8_t operation_id[16],
                                      uint64_t expected_old_generation,
                                      const uint8_t new_kek[VAULT_KEK_LEN], const char *secret,
                                      vault_tpm2_reseal_receipt_t *out)
{
   ensure_hooks();
   return ouro_tpm2_reseal_prepare(operation_id, expected_old_generation, new_kek, secret,
                                   (ouro_tpm2_reseal_receipt_t *)out);
}

int vault_custody_tpm2_reseal_discover(const uint8_t operation_id[16],
                                       uint64_t expected_old_generation, const char *secret,
                                       vault_tpm2_reseal_receipt_t *receipt,
                                       vault_tpm2_reseal_status_t *status)
{
   ensure_hooks();
   ouro_tpm2_reseal_status_t st = OURO_TPM2_RESEAL_ABSENT;
   int rc = ouro_tpm2_reseal_discover(operation_id, expected_old_generation, secret,
                                      (ouro_tpm2_reseal_receipt_t *)receipt, status ? &st : NULL);
   if (status)
      *status = (vault_tpm2_reseal_status_t)st;
   return rc;
}

int vault_custody_tpm2_reseal_recover_kek(const vault_tpm2_reseal_receipt_t *receipt,
                                          const char *secret, uint8_t new_kek[VAULT_KEK_LEN])
{
   ensure_hooks();
   return ouro_tpm2_reseal_recover_kek((const ouro_tpm2_reseal_receipt_t *)receipt, secret,
                                       new_kek);
}

int vault_custody_tpm2_reseal_status(const vault_tpm2_reseal_receipt_t *receipt, const char *secret,
                                     vault_tpm2_reseal_status_t *out)
{
   ensure_hooks();
   ouro_tpm2_reseal_status_t st = OURO_TPM2_RESEAL_ABSENT;
   int rc = ouro_tpm2_reseal_status((const ouro_tpm2_reseal_receipt_t *)receipt, secret,
                                    out ? &st : NULL);
   if (out)
      *out = (vault_tpm2_reseal_status_t)st;
   return rc;
}

int vault_custody_tpm2_reseal_commit(const vault_tpm2_reseal_receipt_t *receipt, const char *secret,
                                     vault_tpm2_reseal_status_t *out)
{
   ensure_hooks();
   ouro_tpm2_reseal_status_t st = OURO_TPM2_RESEAL_ABSENT;
   int rc = ouro_tpm2_reseal_commit((const ouro_tpm2_reseal_receipt_t *)receipt, secret,
                                    out ? &st : NULL);
   if (out)
      *out = (vault_tpm2_reseal_status_t)st;
   return rc;
}

int vault_custody_tpm2_reseal_abort(const vault_tpm2_reseal_receipt_t *receipt, const char *secret)
{
   ensure_hooks();
   return ouro_tpm2_reseal_abort((const ouro_tpm2_reseal_receipt_t *)receipt, secret);
}

int vault_custody_tpm2_reseal_cleanup(const vault_tpm2_reseal_receipt_t *receipt,
                                      const char *secret,
                                      vault_tpm2_cleanup_authorization_t authorization)
{
   ensure_hooks();
   return ouro_tpm2_reseal_cleanup((const ouro_tpm2_reseal_receipt_t *)receipt, secret,
                                   (ouro_tpm2_cleanup_authorization_t)authorization);
}
