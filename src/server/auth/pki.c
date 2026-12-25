/* pki.c: see pki.h. aimee's self-generated client-cert CA + issuance/revocation.
 * Delegates X.509 CA, leaf issuance, CSR signing, self-signed server cert,
 * SAN/CN helpers, and revocation snapshot to ouroboros/connection/pki.h. */
#include "pki.h"
#include "pki_store.h"
#include "vault_service.h"
#include "vault_principal.h"
#include "config.h"
#include "aimee.h"
#include "log.h"
#include <ouroboros/connection/pki.h>

#include <errno.h>
#include <openssl/crypto.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PKI_SNAPSHOT_MAX 4096
#define PKI_CA_AGENT     "__pki_ca__"
#define PKI_SERVER_AGENT "__pki_server__"
#define PKI_CA_CN        "aimee-client-CA"
#define PKI_CA_DAYS      3650
#define PKI_KEY_PEM_MAX  4000

static pthread_once_t g_ca_once = PTHREAD_ONCE_INIT;
static ouro_pki_ca_t *g_ca = NULL;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static void init_ca_once(void)
{
   g_ca = ouro_pki_ca_create();
}

static ouro_pki_ca_t *get_ca(void)
{
   pthread_once(&g_ca_once, init_ca_once);
   return g_ca;
}

static void ca_cert_path(char *out, size_t n)
{
   snprintf(out, n, "%s/tls/client-ca.crt", config_default_dir());
}

int pki_server_tls_key_load(char *out, size_t cap)
{
   if (!out || cap < PKI_KEY_PEM_MAX)
      return -1;
   out[0] = '\0';
   vault_status_t st = vault_service_inject_api_key("", PKI_SERVER_AGENT, out, cap, time(NULL));
   if (st != VAULT_OK || !out[0])
   {
      OPENSSL_cleanse(out, cap);
      return -1;
   }
   return 0;
}

static void snapshot_load(ouro_pki_ca_t *ca)
{
   ouro_pki_ca_revoked_clear(ca);
   char serials[PKI_SNAPSHOT_MAX][DB1_PKI_SERIAL_MAX];
   int n = db1_pki_revoked_serials(serials, PKI_SNAPSHOT_MAX);
   for (int i = 0; i < n; i++)
      if (ouro_pki_ca_revoked_add(ca, serials[i]) != 0)
         aimee_log(LOG_WARN, "pki",
                   "revocation snapshot insert failed (serial=%s); "
                   "rejection deferred to next snapshot reload",
                   serials[i]);
}

void pki_resolve_server_cn(char *out, size_t cap)
{
   ouro_pki_resolve_server_cn(getenv("AIMEE_TLS_CN"), getenv("AIMEE_TLS_EXTRA_SAN"), "aimee-server",
                              out, cap);
}

void pki_build_server_san(const char *cn, const char *extra, char *out, size_t cap)
{
   ouro_pki_build_server_san(cn, extra, out, cap);
}

int pki_ensure_self_signed_server_cert(const char *cert_path, const char *key_path)
{
   if (!cert_path || !cert_path[0] || !key_path || !key_path[0])
      return -1;

   struct stat st;
   if (stat(cert_path, &st) == 0)
   {
      char vault_key[PKI_KEY_PEM_MAX] = "", legacy_key[PKI_KEY_PEM_MAX] = "";
      int have_vault = pki_server_tls_key_load(vault_key, sizeof(vault_key)) == 0;
      int have_legacy =
          ouro_pki_read_bounded_key_file(key_path, legacy_key, sizeof(legacy_key)) == 0;
      struct stat legacy_st;
      int legacy_exists = lstat(key_path, &legacy_st) == 0;
      int rc = -1;
      if (legacy_exists && !have_legacy)
         aimee_log(LOG_ERROR, "pki", "legacy server TLS key is not a safe bounded regular file");
      else if (have_vault && ouro_pki_cert_matches_key_file(cert_path, vault_key) != 0)
         aimee_log(LOG_ERROR, "pki", "Vault-held server TLS key does not match %s", cert_path);
      else if (have_vault && have_legacy && !ouro_pki_private_keys_equal(vault_key, legacy_key))
         aimee_log(LOG_ERROR, "pki", "legacy server TLS key conflicts with the Vault identity");
      else if (!have_vault &&
               (!have_legacy || ouro_pki_cert_matches_key_file(cert_path, legacy_key) != 0))
         aimee_log(LOG_ERROR, "pki", "server TLS certificate has no matching Vault key");
      else
      {
         if (!have_vault &&
             vault_service_set_server(PKI_SERVER_AGENT, VAULT_API_KEY_CRED, legacy_key) != VAULT_OK)
            aimee_log(LOG_ERROR, "pki", "failed to seal legacy server TLS key into Vault");
         else
         {
            char verify[PKI_KEY_PEM_MAX] = "";
            if (pki_server_tls_key_load(verify, sizeof(verify)) == 0 &&
                ouro_pki_cert_matches_key_file(cert_path, verify) == 0 &&
                (!have_legacy || ouro_pki_erase_key_file(key_path) == 0))
            {
               rc = 0;
               aimee_log(LOG_DEBUG, "pki", "server TLS cert present at %s; Vault identity kept",
                         cert_path);
            }
            OPENSSL_cleanse(verify, sizeof(verify));
         }
      }
      OPENSSL_cleanse(vault_key, sizeof(vault_key));
      OPENSSL_cleanse(legacy_key, sizeof(legacy_key));
      return rc;
   }

   struct stat orphan_st;
   if (lstat(key_path, &orphan_st) == 0)
   {
      if (ouro_pki_erase_key_file(key_path) != 0)
      {
         aimee_log(LOG_ERROR, "pki", "cannot safely erase orphaned legacy server TLS key");
         return -1;
      }
   }
   else if (errno != ENOENT)
   {
      aimee_log(LOG_ERROR, "pki", "cannot inspect legacy server TLS key path");
      return -1;
   }

   char cn[256];
   pki_resolve_server_cn(cn, sizeof(cn));
   char san[1024];
   pki_build_server_san(cn, getenv("AIMEE_TLS_EXTRA_SAN"), san, sizeof(san));

   char *cert_pem = NULL, *key_pem = NULL;
   if (ouro_pki_generate_self_signed_server_cert(cn, san, 3650, &cert_pem, &key_pem) != 0)
      return -1;

   char dir[MAX_PATH_LEN];
   snprintf(dir, sizeof(dir), "%s/tls", config_default_dir());
   mkdir(dir, 0700);

   int rc = -1;
   if (vault_service_set_server(PKI_SERVER_AGENT, VAULT_API_KEY_CRED, key_pem) == VAULT_OK)
   {
      char verify[PKI_KEY_PEM_MAX] = "";
      if (pki_server_tls_key_load(verify, sizeof(verify)) == 0 &&
          ouro_pki_private_keys_equal(key_pem, verify))
      {
         FILE *cf = fopen(cert_path, "w");
         if (cf)
         {
            fputs(cert_pem, cf);
            if (fclose(cf) == 0 && ouro_pki_cert_matches_key_file(cert_path, verify) == 0 &&
                (access(key_path, F_OK) != 0 || ouro_pki_erase_key_file(key_path) == 0))
               rc = 0;
         }
      }
      OPENSSL_cleanse(verify, sizeof(verify));
   }
   OPENSSL_cleanse(key_pem, strlen(key_pem));
   free(key_pem);
   free(cert_pem);

   if (rc == 0)
      aimee_log(LOG_INFO, "pki", "generated self-signed server TLS cert (CN=%s) at %s", cn,
                cert_path);
   else
      aimee_log(LOG_ERROR, "pki", "failed to seal server TLS identity or write cert %s", cert_path);
   return rc;
}

static int ca_load(ouro_pki_ca_t *ca)
{
   char key_pem[MAX_API_KEY_LEN] = "";
   if (vault_service_inject_api_key("", PKI_CA_AGENT, key_pem, sizeof(key_pem), time(NULL)) !=
           VAULT_OK ||
       !key_pem[0])
      return -1;
   char path[MAX_PATH_LEN];
   ca_cert_path(path, sizeof(path));
   int rc = ouro_pki_ca_load_cert_file_and_key_pem(ca, path, key_pem);
   OPENSSL_cleanse(key_pem, sizeof(key_pem));
   return rc;
}

static int ca_generate_and_persist(ouro_pki_ca_t *ca)
{
   char *cert_pem = NULL, *key_pem = NULL;
   if (ouro_pki_ca_generate(ca, PKI_CA_CN, PKI_CA_DAYS, &cert_pem, &key_pem) != 0)
      return -1;

   vault_status_t vs = vault_service_set_server(PKI_CA_AGENT, VAULT_API_KEY_CRED, key_pem);
   OPENSSL_cleanse(key_pem, strlen(key_pem));
   free(key_pem);
   if (vs != VAULT_OK)
   {
      aimee_log(LOG_ERROR, "pki", "failed to seal CA key in vault: %s", vault_status_str(vs));
      free(cert_pem);
      return -1;
   }

   char path[MAX_PATH_LEN], dir[MAX_PATH_LEN];
   snprintf(dir, sizeof(dir), "%s/tls", config_default_dir());
   mkdir(dir, 0700);
   ca_cert_path(path, sizeof(path));
   FILE *f = fopen(path, "w");
   if (f)
   {
      fputs(cert_pem, f);
      fclose(f);
   }
   free(cert_pem);
   if (!f)
      return -1;

   aimee_log(LOG_INFO, "pki", "generated client CA (%s)", PKI_CA_CN);
   return 0;
}

int pki_ca_ensure(void)
{
   ouro_pki_ca_t *ca = get_ca();
   if (!ca)
      return -1;
   pthread_mutex_lock(&g_mu);
   int rc = 0;
   if (!ouro_pki_ca_is_loaded(ca))
      rc = (ca_load(ca) == 0) ? 0 : ca_generate_and_persist(ca);
   snapshot_load(ca);
   pthread_mutex_unlock(&g_mu);
   return rc;
}

int pki_issue(const char *cn, int validity_days, char *cert_pem, size_t cert_len, char *key_pem,
              size_t key_len, char *serial_out, size_t serial_len)
{
   char san[VAULT_CERT_CN_MAX + 1];
   if (!cn || !vault_principal_name_sanitize(cn, san, sizeof(san)) || !cert_pem || !key_pem ||
       !serial_out)
      return -1;
   if (validity_days <= 0)
      validity_days = 90;
   if (pki_ca_ensure() != 0)
      return -1;

   if (ouro_pki_ca_issue_client(get_ca(), san, validity_days, cert_pem, cert_len, key_pem, key_len,
                                serial_out, serial_len) != 0)
      return -1;

   long now = (long)time(NULL);
   if (db1_pki_cert_upsert(serial_out, san, now, now + (long)validity_days * 24 * 3600) != 0)
   {
      OPENSSL_cleanse(key_pem, key_len);
      if (cert_len)
         cert_pem[0] = '\0';
      if (serial_len)
         serial_out[0] = '\0';
      return -1;
   }
   aimee_log(LOG_INFO, "pki.audit", "issued client cert cn=%s serial=%s days=%d", san, serial_out,
             validity_days);
   return 0;
}

int pki_sign_csr(const char *cn, int validity_days, const char *csr_pem, char *cert_pem,
                 size_t cert_len, char *serial_out, size_t serial_len)
{
   char san[VAULT_CERT_CN_MAX + 1];
   if (!cn || !vault_principal_name_sanitize(cn, san, sizeof(san)) || !csr_pem || !cert_pem ||
       !serial_out || cert_len == 0 || serial_len == 0)
      return -1;
   if (validity_days <= 0)
      validity_days = 90;
   if (pki_ca_ensure() != 0)
      return -1;

   if (ouro_pki_ca_sign_client_csr(get_ca(), san, validity_days, csr_pem, cert_pem, cert_len,
                                   serial_out, serial_len) != 0)
      return -1;

   long now = (long)time(NULL);
   if (db1_pki_cert_upsert(serial_out, san, now, now + (long)validity_days * 24 * 3600) != 0)
   {
      cert_pem[0] = serial_out[0] = '\0';
      return -1;
   }
   aimee_log(LOG_INFO, "pki.audit", "signed client CSR cn=%s serial=%s days=%d", san, serial_out,
             validity_days);
   return 0;
}

int pki_is_revoked(const char *serial)
{
   return ouro_pki_ca_is_revoked(get_ca(), serial);
}

const char *pki_cert_status_str(pki_cert_status_t s)
{
   switch (s)
   {
   case PKI_CERT_VALID:
      return "VALID";
   case PKI_CERT_REVOKED:
      return "REVOKED";
   case PKI_CERT_EXPIRED:
      return "EXPIRED";
   case PKI_CERT_UNKNOWN:
      return "UNKNOWN";
   case PKI_CERT_ERROR:
      return "ERROR";
   }
   return "ERROR";
}

int pki_revoke(const char *serial)
{
   if (!serial || !serial[0])
      return -1;
   if (db1_pki_cert_revoke(serial) != 0)
      return -1;
   if (ouro_pki_ca_revoked_add(get_ca(), serial) != 0)
      aimee_log(LOG_WARN, "pki",
                "revocation snapshot insert failed (serial=%s); "
                "rejection deferred to next snapshot reload",
                serial);
   aimee_log(LOG_INFO, "pki.audit", "revoked client cert serial=%s", serial);
   return 0;
}

pki_cert_status_t pki_cert_check(const char *serial, long now)
{
   switch (db1_pki_cert_check(serial, now))
   {
   case DB1_PKI_CERT_VALID:
      return PKI_CERT_VALID;
   case DB1_PKI_CERT_REVOKED:
      return PKI_CERT_REVOKED;
   case DB1_PKI_CERT_EXPIRED:
      return PKI_CERT_EXPIRED;
   case DB1_PKI_CERT_UNKNOWN:
      return PKI_CERT_UNKNOWN;
   default:
      return PKI_CERT_ERROR;
   }
}

#define PRESENTATION_NOTE_WINDOW_SECS 300
#define PRESENTATION_NOTE_SLOTS       64

static struct
{
   char serial[DB1_PKI_SERIAL_MAX];
   long noted_at;
} g_presented[PRESENTATION_NOTE_SLOTS];
static pthread_mutex_t g_presented_mu = PTHREAD_MUTEX_INITIALIZER;

int pki_mtls_note_presentation(const char *serial, long now)
{
   if (!serial || !serial[0])
      return db1_pki_note_presentation(serial, now);
   uint32_t h = 2166136261u;
   for (const char *p = serial; *p; p++)
      h = (h ^ (unsigned char)*p) * 16777619u;
   size_t slot = h % PRESENTATION_NOTE_SLOTS;
   pthread_mutex_lock(&g_presented_mu);
   int recent = strcmp(g_presented[slot].serial, serial) == 0 &&
                now - g_presented[slot].noted_at < PRESENTATION_NOTE_WINDOW_SECS &&
                now >= g_presented[slot].noted_at;
   pthread_mutex_unlock(&g_presented_mu);
   if (recent)
      return 1;
   int rc = db1_pki_note_presentation(serial, now);
   if (rc == 0)
   {
      pthread_mutex_lock(&g_presented_mu);
      snprintf(g_presented[slot].serial, sizeof g_presented[slot].serial, "%s", serial);
      g_presented[slot].noted_at = now;
      pthread_mutex_unlock(&g_presented_mu);
   }
   return rc;
}

int pki_mtls_ramp_init(int configured_mode)
{
   int rc = db1_pki_ramp_init(configured_mode);
   if (rc < 0)
      aimee_log(LOG_WARN, "pki.ramp", "mTLS ramp startup self-test failed; refusing mTLS startup");
   return rc;
}

int pki_mtls_ramp_ready(long now)
{
   return db1_pki_ramp_ready(now);
}

int pki_mtls_ramp_advance(long now)
{
   return db1_pki_ramp_advance(now);
}

int pki_list(void (*cb)(void *ctx, const char *serial, const char *cn, long issued_at,
                        long expires_at, int revoked),
             void *ctx)
{
   if (!cb)
      return -1;
   db1_pki_cert_t rows[PKI_SNAPSHOT_MAX];
   int n = db1_pki_cert_list(rows, PKI_SNAPSHOT_MAX);
   if (n < 0)
      return -1;
   for (int i = 0; i < n; i++)
      cb(ctx, rows[i].serial, rows[i].cn, (long)rows[i].issued_at, (long)rows[i].expires_at,
         rows[i].revoked);
   return n;
}
