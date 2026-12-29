/* server_tls.c: see server_tls.h. Server-TLS context + handshake, incl. mTLS
 * client-cert verification + revocation. Delegates core OpenSSL server context
 * lifecycle, live reload, PEM capture, and cert inspection to
 * ouroboros/connection/server_tls.h. */
#include "server_tls.h"
#include "server_conn_io.h"
#include "config.h"
#include "aimee.h"
#include "pki.h"
#include "log.h"
#include "cJSON.h"
#include <ouroboros/connection/server_tls.h>

#include <errno.h>
#include <fcntl.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MANAGEMENT_PEM_MAX (1024U * 1024U)
#define TLS_STORE_WAIT_MS  60000
#define TLS_STORE_POLL_MS  50

static pthread_once_t g_srv_once = PTHREAD_ONCE_INIT;
static ouro_server_tls_t *g_srv = NULL;

/* Dedicated P5 management listener trust domain (process-lifetime owned). */
static SSL_CTX *g_management_ctx = NULL;
static pthread_mutex_t g_management_ctx_mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned char g_management_cert_hash[32];
static unsigned char g_management_key_hash[32];
static unsigned char g_management_ca_hash[32];

/* Enforce reciprocal pair separation against kb-client-identity.json. */
static int distinct_from_kb_client_identity(X509 *server_cert, void *ctx)
{
   (void)ctx;
   char path[MAX_PATH_LEN];
   int n = snprintf(path, sizeof(path), "%s/kb-client-identity.json", config_default_dir());
   if (n <= 0 || (size_t)n >= sizeof(path))
      return 0;
   int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
   if (fd < 0)
      return errno == ENOENT;
   struct stat st;
   int valid_file = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
                    st.st_nlink == 1 && !(st.st_mode & (S_IRWXG | S_IRWXO)) && st.st_size > 0 &&
                    st.st_size < 32768;
   char *raw = valid_file ? calloc(1, (size_t)st.st_size + 1) : NULL;
   size_t used = 0;
   while (raw && used < (size_t)st.st_size)
   {
      ssize_t got = read(fd, raw + used, (size_t)st.st_size - used);
      if (got < 0 && errno == EINTR)
         continue;
      if (got <= 0)
         break;
      used += (size_t)got;
   }
   close(fd);
   cJSON *root = raw && used == (size_t)st.st_size ? cJSON_ParseWithLength(raw, used) : NULL;
   cJSON *cert_item = root ? cJSON_GetObjectItemCaseSensitive(root, "cert") : NULL;
   BIO *client_bio = cJSON_IsString(cert_item) && cert_item->valuestring[0]
                         ? BIO_new_mem_buf(cert_item->valuestring, -1)
                         : NULL;
   X509 *client_cert = client_bio ? PEM_read_bio_X509(client_bio, NULL, NULL, NULL) : NULL;
   EVP_PKEY *server_key = server_cert ? X509_get_pubkey(server_cert) : NULL;
   EVP_PKEY *client_key = client_cert ? X509_get_pubkey(client_cert) : NULL;
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
   int cmp = (server_key && client_key) ? EVP_PKEY_eq(server_key, client_key) : -2;
#else
   int cmp = (server_key && client_key) ? EVP_PKEY_cmp(server_key, client_key) : -2;
#endif
   int distinct = (cmp == 0 || cmp == -1);
   EVP_PKEY_free(server_key);
   EVP_PKEY_free(client_key);
   X509_free(client_cert);
   BIO_free(client_bio);
   cJSON_Delete(root);
   if (raw)
   {
      OPENSSL_cleanse(raw, (size_t)st.st_size + 1);
      free(raw);
   }
   return distinct;
}

static int vault_key_load_cb(char *out, size_t cap, void *ctx)
{
   (void)ctx;
   return pki_server_tls_key_load(out, cap);
}

static int pki_revoked_cb(const char *serial_hex, void *ctx)
{
   (void)ctx;
   return pki_is_revoked(serial_hex);
}

static void server_tls_log_cb(int level, const char *msg, void *ctx)
{
   (void)ctx;
   log_level_t lvl = level == 0   ? LOG_DEBUG
                     : level == 1 ? LOG_INFO
                     : level == 2 ? LOG_WARN
                                  : LOG_ERROR;
   aimee_log(lvl, "server.tls", "%s", msg);
}

static void init_srv_once(void)
{
   ouro_server_tls_hooks_t hooks = {
       .load_key_pem = vault_key_load_cb,
       .validate_server_cert = distinct_from_kb_client_identity,
       .is_revoked = pki_revoked_cb,
       .log_msg = server_tls_log_cb,
       .session_id_ctx = "aimee-server",
       .ctx = NULL,
   };
   g_srv = ouro_server_tls_create(&hooks);
}

static ouro_server_tls_t *get_srv(void)
{
   pthread_once(&g_srv_once, init_srv_once);
   return g_srv;
}

static int management_init_captured(const ouro_tls_captured_pem_t *cert,
                                    const ouro_tls_captured_pem_t *key,
                                    const ouro_tls_captured_pem_t *ca)
{
   int rc = -1;
   pthread_mutex_lock(&g_management_ctx_mu);
   if (g_management_ctx)
   {
      int same = CRYPTO_memcmp(cert->hash, g_management_cert_hash, 32) == 0 &&
                 CRYPTO_memcmp(key->hash, g_management_key_hash, 32) == 0 &&
                 CRYPTO_memcmp(ca->hash, g_management_ca_hash, 32) == 0;
      pthread_mutex_unlock(&g_management_ctx_mu);
      return same ? 0 : -1;
   }
   pthread_mutex_unlock(&g_management_ctx_mu);

   SSL_CTX *candidate = ouro_server_tls_build_strict_mtls_ctx(cert, key, ca);
   if (!candidate)
      return -1;

   pthread_mutex_lock(&g_management_ctx_mu);
   if (!g_management_ctx)
   {
      g_management_ctx = candidate;
      candidate = NULL;
      memcpy(g_management_cert_hash, cert->hash, 32);
      memcpy(g_management_key_hash, key->hash, 32);
      memcpy(g_management_ca_hash, ca->hash, 32);
      rc = 0;
   }
   else
   {
      rc = CRYPTO_memcmp(cert->hash, g_management_cert_hash, 32) == 0 &&
                   CRYPTO_memcmp(key->hash, g_management_key_hash, 32) == 0 &&
                   CRYPTO_memcmp(ca->hash, g_management_ca_hash, 32) == 0
               ? 0
               : -1;
   }
   pthread_mutex_unlock(&g_management_ctx_mu);
   SSL_CTX_free(candidate);
   if (rc == 0)
      aimee_log(LOG_INFO, "server.tls", "dedicated management mTLS enabled");
   return rc;
}

int server_tls_management_init(const char *cert_path, const char *key_path,
                               const char *client_ca_path)
{
   ouro_tls_captured_pem_t cert = {0}, key = {0}, ca = {0};
   int rc = -1;
   if (ouro_tls_capture_pem_file(cert_path, MANAGEMENT_PEM_MAX, &cert) == 0 &&
       ouro_tls_capture_pem_file(key_path, MANAGEMENT_PEM_MAX, &key) == 0 &&
       ouro_tls_capture_pem_file(client_ca_path, MANAGEMENT_PEM_MAX, &ca) == 0)
      rc = management_init_captured(&cert, &key, &ca);
   ouro_tls_captured_pem_clear(&ca);
   ouro_tls_captured_pem_clear(&key);
   ouro_tls_captured_pem_clear(&cert);
   if (rc != 0)
      aimee_log(LOG_WARN, "server.tls", "dedicated management mTLS initialization failed");
   return rc;
}

int server_tls_management_init_vault(const char *cert_path, const char *key_pem,
                                     const char *client_ca_path)
{
   ouro_tls_captured_pem_t cert = {0}, key = {0}, ca = {0};
   int rc = -1;
   if (ouro_tls_capture_pem_file(cert_path, MANAGEMENT_PEM_MAX, &cert) == 0 &&
       ouro_tls_capture_pem_mem(key_pem, MANAGEMENT_PEM_MAX, &key) == 0 &&
       ouro_tls_capture_pem_file(client_ca_path, MANAGEMENT_PEM_MAX, &ca) == 0)
      rc = management_init_captured(&cert, &key, &ca);
   ouro_tls_captured_pem_clear(&ca);
   ouro_tls_captured_pem_clear(&key);
   ouro_tls_captured_pem_clear(&cert);
   if (rc != 0)
      aimee_log(LOG_WARN, "server.tls", "dedicated management Vault TLS initialization failed");
   return rc;
}

int server_tls_init(const char *cert_path, const char *key_path, int mtls_mode,
                    const char *client_ca_path)
{
   char default_ca[MAX_PATH_LEN];
   const char *ca = client_ca_path;
   if (mtls_mode > 0 && (!ca || !ca[0]))
   {
      snprintf(default_ca, sizeof(default_ca), "%s/tls/client-ca.crt", config_default_dir());
      ca = default_ca;
   }
   return ouro_server_tls_init(get_srv(), cert_path, key_path, mtls_mode, ca);
}

int server_tls_reload(void)
{
   return ouro_server_tls_reload(get_srv());
}

int server_tls_mtls_mode(void)
{
   return ouro_server_tls_mtls_mode(get_srv());
}

SSL_CTX *server_tls_prepare_required(void)
{
   return ouro_server_tls_prepare_required(get_srv());
}

int server_tls_activate_required(SSL_CTX *prepared)
{
   return ouro_server_tls_activate_required(get_srv(), prepared);
}

void server_tls_discard_prepared(SSL_CTX *prepared)
{
   ouro_server_tls_discard_prepared(get_srv(), prepared);
}

int server_tls_peer_identity(SSL *ssl, char *cn_out, size_t cn_len, char *serial_out,
                             size_t serial_len)
{
   return ouro_tls_peer_identity(ssl, cn_out, cn_len, serial_out, serial_len);
}

static int exact_management_common_name(X509 *cert)
{
   static const unsigned char expected[] = "p5-kb-management";
   const X509_NAME *subject = X509_get_subject_name(cert);
   if (!subject)
      return 0;
   int pos = X509_NAME_get_index_by_NID(subject, NID_commonName, -1);
   if (pos < 0 || X509_NAME_get_index_by_NID(subject, NID_commonName, pos) >= 0)
      return 0;
   const X509_NAME_ENTRY *entry = X509_NAME_get_entry(subject, pos);
   const ASN1_STRING *value = entry ? X509_NAME_ENTRY_get_data(entry) : NULL;
#if OPENSSL_VERSION_NUMBER >= 0x40100000L
   int len = value ? (int)ASN1_STRING_get_length(value) : -1;
#else
   int len = value ? ASN1_STRING_length(value) : -1;
#endif
   return value && len == (int)sizeof(expected) - 1 &&
          CRYPTO_memcmp(ASN1_STRING_get0_data(value), expected, sizeof(expected) - 1) == 0;
}

static int exact_management_marker(X509 *cert)
{
   static const unsigned char marker[] = "aimee-p5-kb-management-v1";
   ASN1_OBJECT *oid = OBJ_txt2obj("1.3.6.1.4.1.55555.5.1", 1);
   if (!oid)
      return 0;
   int pos = X509_get_ext_by_OBJ(cert, oid, -1);
   const X509_EXTENSION *ext = pos >= 0 ? X509_get_ext(cert, pos) : NULL;
   const ASN1_OCTET_STRING *value = ext ? X509_EXTENSION_get_data((X509_EXTENSION *)ext) : NULL;
#if OPENSSL_VERSION_NUMBER >= 0x40100000L
   int len = value ? (int)ASN1_STRING_get_length(value) : -1;
#else
   int len = value ? ASN1_STRING_length(value) : -1;
#endif
   int ok = ext && !X509_EXTENSION_get_critical(ext) && X509_get_ext_by_OBJ(cert, oid, pos) < 0 &&
            value && len == (int)sizeof(marker) - 1 &&
            CRYPTO_memcmp(ASN1_STRING_get0_data(value), marker, sizeof(marker) - 1) == 0;
   ASN1_OBJECT_free(oid);
   return ok;
}

int server_tls_peer_cert(SSL *ssl, server_tls_peer_cert_t *out)
{
   if (!out)
      return 0;
   memset(out, 0, sizeof(*out));
   ouro_tls_peer_cert_t oc;
   if (!ouro_tls_peer_cert(ssl, "aimee-management-channel-v1", &oc))
      return 0;
   snprintf(out->cn, sizeof(out->cn), "%s", oc.cn);
   snprintf(out->issuer, sizeof(out->issuer), "%s", oc.issuer);
   snprintf(out->serial_norm, sizeof(out->serial_norm), "%s", oc.serial_norm);
   snprintf(out->fingerprint, sizeof(out->fingerprint), "%s", oc.fingerprint);
   snprintf(out->channel_binding, sizeof(out->channel_binding), "%s", oc.channel_binding);

#if OPENSSL_VERSION_NUMBER >= 0x30000000L
   X509 *cert = SSL_get1_peer_certificate(ssl);
#else
   X509 *cert = SSL_get_peer_certificate(ssl);
#endif
   if (cert)
   {
      out->management_profile = exact_management_common_name(cert) &&
                                exact_management_marker(cert) &&
                                ouro_tls_cert_has_exact_eku(cert, NID_client_auth) &&
                                X509_check_purpose(cert, X509_PURPOSE_SSL_CLIENT, 0) == 1 &&
                                ouro_tls_cert_has_end_entity_ku(cert, 1);
      X509_free(cert);
   }
   return 1;
}

int server_tls_local_cert(SSL *ssl, server_tls_peer_cert_t *out)
{
   if (!out)
      return 0;
   memset(out, 0, sizeof(*out));
   ouro_tls_peer_cert_t oc;
   if (!ouro_tls_local_cert(ssl, &oc))
      return 0;
   snprintf(out->issuer, sizeof(out->issuer), "%s", oc.issuer);
   snprintf(out->serial_norm, sizeof(out->serial_norm), "%s", oc.serial_norm);
   snprintf(out->fingerprint, sizeof(out->fingerprint), "%s", oc.fingerprint);
   return 1;
}

SSL *server_tls_accept(int fd)
{
   return ouro_server_tls_accept(get_srv(), fd, 30);
}

static SSL *server_tls_management_accept(int fd)
{
   if (fd < 0)
      return NULL;
   pthread_mutex_lock(&g_management_ctx_mu);
   SSL_CTX *ctx = g_management_ctx;
   if (ctx)
      SSL_CTX_up_ref(ctx);
   pthread_mutex_unlock(&g_management_ctx_mu);
   if (!ctx)
      return NULL;
   SSL *ssl = ouro_server_tls_accept_ctx(ctx, fd, 30);
   SSL_CTX_free(ctx);
   return ssl;
}

int server_tls_wait_for_store(int (*store_ready)(void))
{
   if (!store_ready || config_server_api_mtls() <= 0)
      return 1;
   for (int waited_ms = 0; waited_ms < TLS_STORE_WAIT_MS && !store_ready();
        waited_ms += TLS_STORE_POLL_MS)
   {
      struct timespec ts = {0, TLS_STORE_POLL_MS * 1000000L};
      nanosleep(&ts, NULL);
   }
   if (!store_ready())
   {
      aimee_log(LOG_WARN, "server.tls",
                "the store did not answer within %dms; the mTLS ramp needs it, so TLS may be "
                "refused",
                TLS_STORE_WAIT_MS);
      return 0;
   }
   return 1;
}

int server_tls_init_default(void)
{
   char cert[MAX_PATH_LEN], key[MAX_PATH_LEN];
   snprintf(cert, sizeof(cert), "%s/tls/server.crt", config_default_dir());
   snprintf(key, sizeof(key), "%s/tls/server.key", config_default_dir());
   int effective_mtls = pki_mtls_ramp_init(config_server_api_mtls());
   if (effective_mtls < 0)
      return SERVER_TLS_INIT_ERR_MTLS_RAMP;
   if (effective_mtls == 1)
      aimee_log(LOG_WARN, "server.tls",
                "mTLS migration is optional: bearer-only clients remain accepted until the "
                "durable roster is fully presented");
   pki_ensure_self_signed_server_cert(cert, key);
   if (effective_mtls > 0 && pki_ca_ensure() != 0)
      return SERVER_TLS_INIT_ERR_CLIENT_CA;
   return server_tls_init(cert, NULL, effective_mtls, config_server_api_mtls_client_ca()) == 0
              ? SERVER_TLS_INIT_OK
              : SERVER_TLS_INIT_ERR_IDENTITY;
}

const char *server_tls_init_result_str(int result)
{
   switch (result)
   {
   case SERVER_TLS_INIT_OK:
      return "ok";
   case SERVER_TLS_INIT_ERR_MTLS_RAMP:
      return "the mTLS ramp self-test refused (DB1 pki unreachable; is the db1 module running?)";
   case SERVER_TLS_INIT_ERR_CLIENT_CA:
      return "aimee's client CA could not be created or loaded";
   case SERVER_TLS_INIT_ERR_IDENTITY:
      return "the server certificate or its Vault-held key could not be loaded";
   }
   return "unknown";
}

SSL *server_tls_begin(int fd)
{
   SSL *ssl = server_tls_accept(fd);
   if (ssl)
      server_conn_io_set_ssl(fd, ssl);
   return ssl;
}

SSL *server_tls_management_begin(int fd)
{
   SSL *ssl = server_tls_management_accept(fd);
   if (ssl)
      server_conn_io_set_ssl(fd, ssl);
   return ssl;
}

void server_tls_end(int fd, SSL *ssl)
{
   if (!ssl)
      return;
   server_conn_io_clear(fd);
   SSL_shutdown(ssl);
   SSL_free(ssl);
}
