/* server_http_routes_mgmt.c: /v1/management HTTP route handlers.
 * Split out of server_http_routes.c to keep route translation units modular
 * and well below the line-check ceiling. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "../server_http_routes_mgmt.h"

#include "../server_http_mgmt_read_routes.h"
#include "../server_mgmt_audit.h"
#include "../server_mgmt_endpoint.h"
#include "../server_mgmt_jwks_cache.h"
#include "../server_mgmt_read_endpoint.h"
#include "../server_runtime_identity.h"
#include "kb_client_mtls.h"
#include "server.h"
#include "server_http.h"
#include "server_http_identity.h"
#include "server_management_jti.h"
#include "server_mgmt_status.h"
#include "server_tls.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Narrow-link route tests intentionally omit server_agent.c. The shipped
 * server provides the strong, commit-aware implementation. */
__attribute__((weak)) int server_agent_management_set_enabled(const char *name, int enabled)
{
   (void)name;
   (void)enabled;
   return -1;
}

static int mgmt_hex_key(const char *hex, unsigned char key[32])
{
   if (!hex || strlen(hex) != 64)
      return -1;
   for (int i = 0; i < 32; i++)
   {
      unsigned a = (unsigned char)hex[i * 2], b = (unsigned char)hex[i * 2 + 1];
      a = a >= '0' && a <= '9' ? a - '0' : (a >= 'a' && a <= 'f' ? a - 'a' + 10 : 99);
      b = b >= '0' && b <= '9' ? b - '0' : (b >= 'a' && b <= 'f' ? b - 'a' + 10 : 99);
      if (a > 15 || b > 15)
         return -1;
      key[i] = (unsigned char)((a << 4) | b);
   }
   return 0;
}

static int mgmt_b64url(const unsigned char *in, size_t n, char *out, size_t cap)
{
   unsigned char encoded[65];
   size_t padded = 4 * ((n + 2) / 3);
   size_t padding = n % 3 ? 3 - (n % 3) : 0;
   size_t need = padded - padding;
   if (!in || !out || padded + 1 > sizeof(encoded) || cap <= need)
      return -1;
   int got = EVP_EncodeBlock(encoded, in, (int)n);
   if (got <= 0)
      return -1;
   while (got > 0 && encoded[got - 1] == '=')
      got--;
   if ((size_t)got != need)
      return -1;
   for (int i = 0; i < got; i++)
      out[i] = encoded[i] == '+' ? '-' : (encoded[i] == '/' ? '_' : (char)encoded[i]);
   out[got] = '\0';
   OPENSSL_cleanse(encoded, sizeof(encoded));
   return 0;
}

static int management_token_verify(void *ctx, const server_mgmt_endpoint_request_t *rq,
                                   const char *digest, server_mgmt_token_claims_t *claims)
{
   (void)ctx;
   const char *path = getenv("AIMEE_SERVER_MGMT_JWKS_TRUST_BUNDLE");
   char trust[SERVER_MGMT_JWKS_BUNDLE_MAX];
   size_t trust_len = 0;
   if (!path || server_mgmt_jwks_trust_bundle_load(path, trust, sizeof(trust), &trust_len) != 0)
      return -1;
   return server_mgmt_token_verify_cached(
              rq->jwt, rq->jwt_len, trust, trust_len, rq->expected_issuer, rq->server_id,
              rq->peer->issuer, rq->peer->serial_norm, rq->peer->fingerprint, digest, rq->now,
              kb_client_mtls_management_jwks_fetch, NULL, claims) == SERVER_MGMT_TOKEN_OK
              ? 0
              : -1;
}

static int management_staple_verify(void *ctx, const server_mgmt_endpoint_request_t *rq,
                                    uint64_t *generation, char staple_digest[65])
{
   (void)ctx;
   const char *key_id = getenv("AIMEE_MGMT_STATUS_KEY_ID");
   const char *key_hex = getenv("AIMEE_MGMT_STATUS_PUBLIC_KEY");
   unsigned char pub[32], digest[SHA256_DIGEST_LENGTH];
   kb_mgmt_status_t st;
   if (!key_id || !rq->staple || rq->staple_len > KB_MGMT_STATUS_JSON_MAX ||
       mgmt_hex_key(key_hex, pub) != 0)
      return -1;
   if (kb_mgmt_status_from_json(rq->staple, &st) != 0)
   {
      memset(&st, 0, sizeof(st));
      if (kb_mgmt_status_nonce_from_json(rq->staple, st.nonce) == 0)
         (void)server_mgmt_nonce_consume_purpose(&st, rq->peer, rq->server_id,
                                                 "management.action.v1", (uint64_t)rq->now, 0);
      return -1;
   }
   uint64_t hwm = 0;
   int shape = server_mgmt_status_hwm(&hwm) == 0 &&
               kb_mgmt_status_validate(&st, (uint64_t)rq->now, hwm) == 0 &&
               kb_mgmt_status_verify_signature(&st, pub) == 0 && !strcmp(st.key_id, key_id) &&
               !strcmp(st.caller_issuer, rq->peer->issuer) &&
               !strcmp(st.caller_serial_norm, rq->peer->serial_norm) &&
               !strcmp(st.caller_fingerprint, rq->peer->fingerprint) &&
               !strcmp(st.target_server_id, rq->server_id) &&
               !strcmp(st.target_mgmt_fingerprint, rq->local_fingerprint) &&
               !strcmp(st.purpose, "management.action.v1");
   server_mgmt_nonce_result_t rc = server_mgmt_nonce_consume_purpose(
       &st, rq->peer, rq->server_id, "management.action.v1", (uint64_t)rq->now, shape);
   if (rc != SERVER_MGMT_NONCE_OK ||
       !SHA256((const unsigned char *)rq->staple, rq->staple_len, digest))
      return -1;
   for (size_t i = 0; i < sizeof(digest); i++)
      snprintf(staple_digest + i * 2, 3, "%02x", digest[i]);
   *generation = st.revocation_generation;
   return 0;
}

static server_mgmt_checkpoint_result_t
management_checkpoint(void *ctx, const server_mgmt_endpoint_request_t *rq,
                      const server_mgmt_token_claims_t *claims, uint64_t generation,
                      const char *digest)
{
   (void)ctx;
   return server_mgmt_checkpoint_client_verify(rq, claims, generation, digest);
}

static server_mgmt_endpoint_jti_result_t management_jti(void *ctx,
                                                        const server_mgmt_endpoint_request_t *rq,
                                                        const server_mgmt_token_claims_t *c)
{
   (void)ctx;
   server_management_jti_t token = {
       c->jti,
       c->issuer,
       c->kid,
       c->audience,
       c->subject,
       c->team_id,
       c->capability,
       c->peer_issuer,
       c->peer_serial,
       c->peer_fingerprint,
       c->request_sha256,
       c->correlation_id,
       c->issued_at,
       c->expires_at,
   };
   server_management_jti_result_t rc = db1_management_jti_consume(&token, rq->now);
   return rc == SERVER_MANAGEMENT_JTI_OK       ? SERVER_MGMT_JTI_OK
          : rc == SERVER_MANAGEMENT_JTI_REPLAY ? SERVER_MGMT_JTI_REPLAY
                                               : SERVER_MGMT_JTI_FAILED;
}

static int management_remote_writes(void *ctx)
{
   (void)ctx;
   return server_http_management_action_allowed() ? server_http_remote_writes() : 0;
}

static int management_audit(void *ctx, const server_mgmt_token_claims_t *c,
                            const server_mgmt_action_t *a, int outcome, int status)
{
   (void)ctx;
   return outcome
              ? server_mgmt_audit_outcome(c->subject, a->agent, c->capability, c->jti, a->digest,
                                          status)
              : server_mgmt_audit_intent(c->subject, a->agent, c->capability, c->jti, a->digest);
}

static int management_apply(void *ctx, const server_mgmt_action_t *a)
{
   (void)ctx;
   uint32_t required = server_capability_for_method(a->action);
   if (!required)
      return 1;
   return server_agent_management_set_enabled(a->agent, !strcmp(a->action, "model.enable")) == 0
              ? 0
              : 1;
}

static const char *management_server_id(char out[128])
{
   return server_runtime_server_id_load(out, 128) ? out : NULL;
}

int rh_management_action(const route_req_t *rq, char *resp, int cap)
{
   if (server_http_management_action_begin() != 0)
   {
      snprintf(resp, (size_t)cap, "{\"result\":\"failed\",\"effect\":\"none\"}");
      return 500;
   }
   const server_tls_peer_cert_t *peer = server_http_identity_peer_cert();
   char target_buf[128];
   const char *target = management_server_id(target_buf);
   const char *issuer = getenv("AIMEE_SERVER_MGMT_ISSUER");
   const char *local_fp = server_http_identity_local_fingerprint();
   const char *jwt = server_http_identity_bearer();
   const char *staple = server_http_identity_status_staple();
   server_mgmt_endpoint_request_t request = {
       rq->body,
       (size_t)rq->body_len,
       jwt,
       strlen(jwt),
       staple,
       strlen(staple),
       issuer,
       target,
       peer,
       local_fp,
       (int64_t)time(NULL),
   };
   server_mgmt_endpoint_deps_t deps = {
       management_token_verify,  management_staple_verify, management_checkpoint, management_jti,
       management_remote_writes, management_audit,         management_apply,      NULL,
   };
   server_mgmt_endpoint_result_t result;
   int status = server_mgmt_endpoint_dispatch(&request, &deps, &result);
   if (server_mgmt_endpoint_render(&result, resp, (size_t)cap) < 0)
   {
      server_http_management_action_end();
      return err_json(resp, cap, 500, "management response unavailable");
   }
   server_http_management_action_end();
   return status;
}

int rh_management_read_agents(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return server_http_mgmt_read_agents(resp, cap);
}

int rh_management_read_config(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return server_http_mgmt_read_config(resp, cap);
}

static int rh_management_challenge_purpose(const route_req_t *rq, char *resp, int cap,
                                           const char *purpose)
{
   (void)rq;
   const server_tls_peer_cert_t *peer = server_http_identity_peer_cert();
   char target_buf[128];
   const char *target = management_server_id(target_buf);
   if (!peer || !peer->management_profile || strcmp(peer->cn, "p5-kb-management") != 0)
      return err_json(resp, cap, 401, "management client certificate required");
   if (!target || !target[0])
      return err_json(resp, cap, 503, "management status is not configured");
   unsigned char nonce[32];
   uint64_t expiry = 0, now = (uint64_t)time(NULL);
   int rc = server_mgmt_nonce_issue_purpose(peer, target, purpose, now, nonce, &expiry);
   if (rc != SERVER_MGMT_NONCE_OK)
      return err_json(resp, cap, rc == SERVER_MGMT_NONCE_SATURATED ? 429 : 503,
                      rc == SERVER_MGMT_NONCE_SATURATED ? "management challenge capacity reached"
                                                        : "management challenge unavailable");
   char enc[48];
   if (mgmt_b64url(nonce, sizeof(nonce), enc, sizeof(enc)) != 0)
      return err_json(resp, cap, 503, "management challenge unavailable");
   if (!strcmp(purpose, "management.read.v1") || !strcmp(purpose, "management.read.config.v1"))
      snprintf(resp, (size_t)cap, "{\"nonce\":\"%s\",\"purpose\":\"%s\",\"expires_at\":%llu}", enc,
               purpose, (unsigned long long)expiry);
   else
      snprintf(resp, (size_t)cap, "{\"nonce\":\"%s\",\"expires_at\":\"%llu\"}", enc,
               (unsigned long long)expiry);
   if (!strcmp(purpose, "management.health.v1"))
      server_http_keepalive_set(1);
   return 200;
}

int rh_management_challenge(const route_req_t *rq, char *resp, int cap)
{
   return rh_management_challenge_purpose(rq, resp, cap, "management.health.v1");
}

int rh_management_action_challenge(const route_req_t *rq, char *resp, int cap)
{
   int status = rh_management_challenge_purpose(rq, resp, cap, "management.action.v1");
   if (status == 200)
      server_http_keepalive_set(1);
   return status;
}

int rh_management_read_challenge(const route_req_t *rq, char *resp, int cap)
{
   int status = rh_management_challenge_purpose(rq, resp, cap, "management.read.v1");
   if (status == 200)
      server_http_keepalive_set(1);
   else
      status = server_http_mgmt_read_error(
          status == 401 ? SERVER_MGMT_READ_FORBIDDEN : SERVER_MGMT_READ_UNAVAILABLE, resp, cap);
   return status;
}

int rh_management_read_config_challenge(const route_req_t *rq, char *resp, int cap)
{
   int status = rh_management_challenge_purpose(rq, resp, cap, "management.read.config.v1");
   if (status == 200)
      server_http_keepalive_set(1);
   else
      status = server_http_mgmt_read_error(
          status == 401 ? SERVER_MGMT_READ_FORBIDDEN : SERVER_MGMT_READ_UNAVAILABLE, resp, cap);
   return status;
}

int rh_management_health(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   const server_tls_peer_cert_t *peer = server_http_identity_peer_cert();
   char target_buf[128];
   const char *target = management_server_id(target_buf);
   const char *key_id = getenv("AIMEE_MGMT_STATUS_KEY_ID");
   const char *key_hex = getenv("AIMEE_MGMT_STATUS_PUBLIC_KEY");
   const char *local_fp = server_http_identity_local_fingerprint();
   const char *wire = server_http_identity_status_staple();
   unsigned char pub[32];
   kb_mgmt_status_t st;
   if (!peer || !peer->management_profile || strcmp(peer->cn, "p5-kb-management") != 0)
      return err_json(resp, cap, 401, "management client certificate required");
   if (!target || !target[0] || !key_id || !key_id[0] || mgmt_hex_key(key_hex, pub) != 0 ||
       !local_fp[0])
      return err_json(resp, cap, 503, "management status is not configured");
   if (!wire[0] || kb_mgmt_status_from_json(wire, &st) != 0)
   {
      memset(&st, 0, sizeof(st));
      if (wire[0] && kb_mgmt_status_nonce_from_json(wire, st.nonce) == 0)
      {
         server_mgmt_nonce_result_t consumed =
             server_mgmt_nonce_consume(&st, peer, target, (uint64_t)time(NULL), 0);
         if (consumed == SERVER_MGMT_NONCE_STORAGE)
            return err_json(resp, cap, 503, "management status unavailable");
      }
      return err_json(resp, cap, 401, "invalid management status staple");
   }
   uint64_t hwm = 0, now = (uint64_t)time(NULL);
   int shape =
       server_mgmt_status_hwm(&hwm) == 0 && kb_mgmt_status_validate(&st, now, hwm) == 0 &&
       kb_mgmt_status_verify_signature(&st, pub) == 0 && strcmp(st.key_id, key_id) == 0 &&
       memcmp(st.caller_issuer, peer->issuer, sizeof(st.caller_issuer)) == 0 &&
       memcmp(st.caller_serial_norm, peer->serial_norm, sizeof(st.caller_serial_norm)) == 0 &&
       memcmp(st.caller_fingerprint, peer->fingerprint, sizeof(st.caller_fingerprint)) == 0 &&
       strcmp(st.target_server_id, target) == 0 &&
       strcmp(st.target_mgmt_fingerprint, local_fp) == 0 &&
       strcmp(st.purpose, "management.health.v1") == 0;
   server_mgmt_nonce_result_t rc = server_mgmt_nonce_consume(&st, peer, target, now, shape);
   if (rc != SERVER_MGMT_NONCE_OK)
   {
      int status = rc == SERVER_MGMT_NONCE_STORAGE    ? 503
                   : rc == SERVER_MGMT_NONCE_MISMATCH ? 403
                   : rc == SERVER_MGMT_NONCE_NOT_FOUND || rc == SERVER_MGMT_NONCE_EXPIRED ||
                           rc == SERVER_MGMT_NONCE_ROLLBACK
                       ? 409
                       : 401;
      return err_json(resp, cap, status, "management status denied");
   }
   snprintf(resp, (size_t)cap, "{\"status\":\"ok\",\"server_id\":\"%s\"}", target);
   return 200;
}
