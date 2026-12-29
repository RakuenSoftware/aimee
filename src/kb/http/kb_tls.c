/* kb_tls.c: mutual-TLS context builders for aimee-kb. See kb_tls.h.
 * (distributed-mode-auth proposal, mTLS phase.)
 *
 * Identity (cert + key) and the trusted CA are loaded from PEM strings — the
 * same in-memory PEM the CA / cert-issuance layer (kb_pki.h) produces — so no
 * temp files are involved. TLS 1.2+ only. */
#include "kb_tls.h"
#include <aimee/core/connection/socket.h>
#include <aimee/core/connection/tls_openssl.h>
#include <ouroboros/connection/mtls_client.h>

#include <openssl/bn.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include "cJSON.h"
#include "kb_enroll.h" /* connection-string parse */
#include "kb_pki.h"    /* CA fingerprint for TOFU pinning */

#include <stdlib.h>
#include <string.h>

int kb_tls_cert_has_exact_role(const char *cert_pem, int server_role)
{
   return ouro_mtls_cert_has_exact_role(cert_pem, server_role);
}

SSL_CTX *kb_tls_server_ctx(const char *ca_cert_pem, const char *server_cert_pem,
                           const char *server_key_pem)
{
   return ouro_mtls_server_ctx(ca_cert_pem, server_cert_pem, server_key_pem, "aimee-kb-mtls");
}

SSL_CTX *kb_tls_client_ctx(const char *ca_cert_pem, const char *client_cert_pem,
                           const char *client_key_pem)
{
   return ouro_mtls_client_ctx(ca_cert_pem, client_cert_pem, client_key_pem);
}

int kb_tls_peer_cn(SSL *ssl, char *out, size_t cap)
{
   return ouro_mtls_peer_cn(ssl, out, cap);
}

int kb_tls_peer_fingerprint(SSL *ssl, char *hex_out, size_t cap)
{
   return ouro_mtls_peer_fingerprint(ssl, hex_out, cap);
}

int kb_tls_peer_issuer(SSL *ssl, char *out, size_t cap)
{
   return ouro_mtls_peer_issuer(ssl, out, cap);
}

int kb_tls_peer_serial(SSL *ssl, char *out, size_t cap)
{
   return ouro_mtls_peer_serial(ssl, out, cap);
}

kb_tls_client_conn_t *kb_tls_client_conn_open(const char *host, int port, const char *ca_cert_pem,
                                              const char *client_cert_pem,
                                              const char *client_key_pem)
{
   return (kb_tls_client_conn_t *)ouro_mtls_conn_open(host, port, ca_cert_pem, client_cert_pem,
                                                      client_key_pem);
}

kb_tls_client_conn_t *kb_tls_client_conn_open_ctx(const char *host, int port, SSL_CTX *ctx)
{
   return (kb_tls_client_conn_t *)ouro_mtls_conn_open_ctx(host, port, ctx);
}

kb_tls_client_conn_t *kb_tls_client_conn_open_session(const char *host, int port, SSL_CTX *ctx,
                                                      SSL_SESSION *session)
{
   return (kb_tls_client_conn_t *)ouro_mtls_conn_open_session(host, port, ctx, session);
}

int kb_tls_client_conn_set_timeout(kb_tls_client_conn_t *conn, int timeout_ms)
{
   return ouro_mtls_conn_set_timeout((ouro_mtls_conn_t *)conn, timeout_ms);
}

int kb_tls_client_conn_session_reused(const kb_tls_client_conn_t *conn)
{
   return ouro_mtls_conn_session_reused((const ouro_mtls_conn_t *)conn);
}

SSL_SESSION *kb_tls_client_conn_get1_session(const kb_tls_client_conn_t *conn)
{
   return ouro_mtls_conn_get1_session((const ouro_mtls_conn_t *)conn);
}

int kb_tls_client_conn_request_with_type(kb_tls_client_conn_t *conn, const char *method,
                                         const char *path, const char *body,
                                         const char *authorization, const char *content_type,
                                         int close_after, char *resp_out, size_t resp_cap,
                                         int *status_out, int *reusable_out)
{
   return ouro_mtls_conn_request_with_type((ouro_mtls_conn_t *)conn, method, path, body,
                                           authorization, content_type, close_after, resp_out,
                                           resp_cap, status_out, reusable_out);
}

int kb_tls_client_conn_request(kb_tls_client_conn_t *conn, const char *method, const char *path,
                               const char *body, const char *authorization, int close_after,
                               char *resp_out, size_t resp_cap, int *status_out, int *reusable_out)
{
   return ouro_mtls_conn_request((ouro_mtls_conn_t *)conn, method, path, body, authorization,
                                 close_after, resp_out, resp_cap, status_out, reusable_out);
}

void kb_tls_client_conn_close(kb_tls_client_conn_t *conn)
{
   ouro_mtls_conn_close((ouro_mtls_conn_t *)conn);
}

int kb_tls_client_request_auth(const char *host, int port, const char *ca_cert_pem,
                               const char *client_cert_pem, const char *client_key_pem,
                               const char *method, const char *path, const char *body,
                               const char *authorization, char *resp_out, size_t resp_cap,
                               int *status_out)
{
   return ouro_mtls_request_auth(host, port, ca_cert_pem, client_cert_pem, client_key_pem, method,
                                 path, body, authorization, resp_out, resp_cap, status_out);
}

int kb_tls_client_request(const char *host, int port, const char *ca_cert_pem,
                          const char *client_cert_pem, const char *client_key_pem,
                          const char *method, const char *path, const char *body, char *resp_out,
                          size_t resp_cap, int *status_out)
{
   return ouro_mtls_request(host, port, ca_cert_pem, client_cert_pem, client_key_pem, method, path,
                            body, resp_out, resp_cap, status_out);
}

/* --- TOFU CA fetch (client bootstrap) --- */

int kb_tls_fetch_ca(const char *host, int port, const char *expected_fp_hex, char *ca_out,
                    size_t ca_cap)
{
   if (!host || !host[0] || port <= 0 || port > 65535 || !expected_fp_hex || !ca_out || ca_cap == 0)
      return -1;

   /* First contact: no CA yet, so do NOT verify the server here — trust comes
    * from matching the fetched CA's fingerprint to the pinned value below. */
   SSL_CTX *ctx = aimee_core_tls_client_context();
   if (!ctx)
      return -1;
   SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL);

   char portstr[16];
   snprintf(portstr, sizeof(portstr), "%d", port);
   int fd = aimee_core_socket_connect(host, portstr, 30000);
   if (fd < 0)
   {
      SSL_CTX_free(ctx);
      return -1;
   }

   int rc = -1;
   char *raw = NULL;
   SSL *ssl = aimee_core_tls_client_session_new(ctx, fd, host, 0);
   if (!ssl)
      goto done;
   if (aimee_core_tls_handshake_client(ssl) != 0)
      goto done;

   {
      char req[256];
      int rn =
          snprintf(req, sizeof(req),
                   "GET /v1/enroll/ca HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", host);
      if (rn <= 0 || (size_t)rn >= sizeof(req) ||
          aimee_core_tls_write_all(ssl, req, (size_t)rn) != 0)
         goto done;
   }

   {
      size_t rawcap = 16384;
      raw = malloc(rawcap);
      if (!raw)
         goto done;
      size_t total = 0;
      while (total < rawcap - 1)
      {
         long n = aimee_core_tls_read(ssl, raw + total, rawcap - 1 - total);
         if (n <= 0)
            break;
         total += (size_t)n;
      }
      raw[total] = '\0';

      const char *bp = strstr(raw, "\r\n\r\n");
      if (!bp)
         goto done;
      bp += 4;
      cJSON *j = cJSON_Parse(bp);
      const cJSON *jca = j ? cJSON_GetObjectItemCaseSensitive(j, "ca_cert") : NULL;
      if (cJSON_IsString(jca))
      {
         /* Pin: the fetched CA must hash to the out-of-band fingerprint. */
         char fp[KB_PKI_FP_HEX];
         if (kb_pki_ca_fingerprint(jca->valuestring, fp, sizeof(fp)) == 0 &&
             strcmp(fp, expected_fp_hex) == 0 && strlen(jca->valuestring) < ca_cap)
         {
            snprintf(ca_out, ca_cap, "%s", jca->valuestring);
            rc = 0;
         }
      }
      cJSON_Delete(j);
   }

done:
   free(raw);
   if (ssl)
   {
      aimee_core_tls_session_free(ssl);
   }
   aimee_core_socket_close(fd);
   SSL_CTX_free(ctx);
   return rc;
}

/* --- full client enrollment (connection string -> mTLS identity) --- */

#include <openssl/evp.h>
#include <openssl/x509.h>

/* Generate a fresh RSA-2048 keypair: write its PKCS#8 private key PEM into
 * key_pem[key_cap] and a self-signed PEM CSR (CN "client"; the server overrides
 * the subject with the token scope) into csr_pem[csr_cap]. Returns 0 / -1. */
static int gen_keypair_csr(char *key_pem, size_t key_cap, char *csr_pem, size_t csr_cap)
{
   int rc = -1;
   EVP_PKEY *key = EVP_RSA_gen(2048);
   X509_REQ *req = X509_REQ_new();
   BIO *kbio = NULL, *rbio = NULL;
   if (!key || !req)
      goto done;
   X509_REQ_set_version(req, 0);
   X509_NAME *n = X509_NAME_new();
   if (!n ||
       X509_NAME_add_entry_by_txt(n, "CN", MBSTRING_ASC, (const unsigned char *)"client", -1, -1,
                                  0) != 1 ||
       X509_REQ_set_subject_name(req, n) != 1)
   {
      X509_NAME_free(n);
      goto done;
   }
   X509_NAME_free(n);
   if (X509_REQ_set_pubkey(req, key) != 1 || X509_REQ_sign(req, key, EVP_sha256()) <= 0)
      goto done;

   kbio = BIO_new(BIO_s_mem());
   if (!kbio || PEM_write_bio_PrivateKey(kbio, key, NULL, NULL, 0, NULL, NULL) != 1)
      goto done;
   {
      BUF_MEM *bm = NULL;
      BIO_get_mem_ptr(kbio, &bm);
      if (!bm || bm->length == 0 || bm->length >= key_cap)
         goto done;
      memcpy(key_pem, bm->data, bm->length);
      key_pem[bm->length] = '\0';
   }
   rbio = BIO_new(BIO_s_mem());
   if (!rbio || PEM_write_bio_X509_REQ(rbio, req) != 1)
      goto done;
   {
      BUF_MEM *bm = NULL;
      BIO_get_mem_ptr(rbio, &bm);
      if (!bm || bm->length == 0 || bm->length >= csr_cap)
         goto done;
      memcpy(csr_pem, bm->data, bm->length);
      csr_pem[bm->length] = '\0';
   }
   rc = 0;

done:
   BIO_free(kbio);
   BIO_free(rbio);
   X509_REQ_free(req);
   EVP_PKEY_free(key);
   return rc;
}

int kb_tls_enroll(const char *conn_string, char *ca_out, size_t ca_cap, char *cert_out,
                  size_t cert_cap, char *key_out, size_t key_cap)
{
   if (!conn_string || !ca_out || !cert_out || !key_out)
      return -1;

   kb_enroll_conn_t c;
   if (kb_enroll_conn_string_parse(conn_string, &c) != 0)
      return -1;

   /* 1. TOFU-fetch + pin the CA by the connection-string fingerprint. */
   if (kb_tls_fetch_ca(c.host, c.port, c.ca_sha256, ca_out, ca_cap) != 0)
      return -1;

   /* 2. Fresh keypair + CSR (the private key stays here). */
   char csr[4096];
   if (gen_keypair_csr(key_out, key_cap, csr, sizeof(csr)) != 0)
      return -1;

   /* 3. Redeem the token for a cert over the now-pinned (cert-less) connection. */
   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "token", c.enroll_token);
   cJSON_AddStringToObject(req, "csr", csr);
   char *body = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!body)
      return -1;

   char *resp = malloc(16384);
   int status = -1;
   int reqrc = resp ? kb_tls_client_request(c.host, c.port, ca_out, NULL, NULL, "POST",
                                            "/v1/enroll/redeem", body, resp, 16384, &status)
                    : -1;
   free(body);
   if (reqrc != 0 || status != 200)
   {
      free(resp);
      return -1;
   }

   cJSON *j = cJSON_Parse(resp);
   free(resp);
   const cJSON *jcert = j ? cJSON_GetObjectItemCaseSensitive(j, "client_cert") : NULL;
   int rc = -1;
   if (cJSON_IsString(jcert) && strlen(jcert->valuestring) < cert_cap)
   {
      snprintf(cert_out, cert_cap, "%s", jcert->valuestring);
      rc = 0;
   }
   cJSON_Delete(j);
   return rc;
}

/* --- cert rotation (client) --- */

#include <time.h>

int kb_tls_cert_expires_within(const char *cert_pem, long seconds)
{
   return ouro_mtls_cert_expires_within(cert_pem, seconds);
}

int kb_tls_renew(const char *host, int port, const char *ca_cert_pem, const char *cur_cert_pem,
                 const char *cur_key_pem, const char *authorization, char *cert_out,
                 size_t cert_cap, char *key_out, size_t key_cap)
{
   if (!host || !ca_cert_pem || !cur_cert_pem || !cur_key_pem || !authorization ||
       !authorization[0] || !cert_out || !key_out)
      return -1;

   /* Fresh keypair + CSR (the new private key stays here). */
   char csr[4096];
   if (gen_keypair_csr(key_out, key_cap, csr, sizeof(csr)) != 0)
      return -1;

   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "csr", csr);
   char *body = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!body)
      return -1;

   /* POST /v1/enroll/renew authenticated by the CURRENT cert (mTLS). */
   char *resp = malloc(16384);
   int status = -1;
   int reqrc = resp ? kb_tls_client_request_auth(host, port, ca_cert_pem, cur_cert_pem, cur_key_pem,
                                                 "POST", "/v1/enroll/renew", body, authorization,
                                                 resp, 16384, &status)
                    : -1;
   free(body);
   if (reqrc != 0 || status != 200)
   {
      free(resp);
      return -1;
   }
   cJSON *j = cJSON_Parse(resp);
   free(resp);
   const cJSON *jcert = j ? cJSON_GetObjectItemCaseSensitive(j, "client_cert") : NULL;
   int rc = -1;
   if (cJSON_IsString(jcert) && strlen(jcert->valuestring) < cert_cap)
   {
      snprintf(cert_out, cert_cap, "%s", jcert->valuestring);
      rc = 0;
   }
   cJSON_Delete(j);
   return rc;
}
