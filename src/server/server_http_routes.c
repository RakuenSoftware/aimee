/* server_http_routes.c: split from server_http.c into a real translation unit
 * (was server_http_routes.inc, textually included only to stay under the
 * line-check ceiling). Cross-TU declarations live in the module header. */
#ifndef _GNU_SOURCE /* strcasestr/memmem are GNU extensions (container gcc) */
#define _GNU_SOURCE
#endif
#include "server_http_internal.h"
#include <aimee/ir/session_event.h>
#include <aimee/translation/hook_ir.h>
#include "server_http_routes_workspace.h"
#include "server_http.h"
#include "shadow_mirror.h"
#include "server.h"         /* CAP_* / CAPS_* capability bits, server_capability_for_method */
#include "server_conn_io.h" /* transport-aware fd I/O (native-TLS phase 1) */
#include "server_tls.h"     /* native TLS termination (phase 1b) */
#include "modules/workspace/workspace_runner_registry.h" /* ws_runner_registry_poll/_respond for the /v1 reverse channel */
#include <time.h>
#include "persona.h"
#include "role_templates.h"
#include "agent_config.h" /* clear request-local agent credentials between pooled op runs */
#include "util.h"         /* safe_strdup, aimee_base64_* */
#include "cli_session_pty.h"
#include "config.h"
#include "prompts.h"
#include <aimee/delegates/delegate_role.h>
#include "log.h"
#include "aimee_version.h"
#include "openai_shape.h"
#include "ingress_preinject.h"
#include "openapi_server_data.h" /* AIMEE_OPENAPI_SERVER_YAML_STR (generated from api/openapi-server-v1.yaml) */
#include "openai_runs_store.h"
#include "roundtable_pipeline_capture.h" /* pipeline op-run capture seam (#18/#20) */
#include "presence.h"
#include "turn_registry.h"
#include "server_session_capture.h"
#include "db1_client/primary_sessions.h"
#include "db1_client/server_sessions.h"
#include "request_context.h"
#include "server_http_identity.h" /* WP-C.0 attested-identity capture/threading */
#include "server_mgmt_status.h"
#include "server_mgmt_endpoint.h"
#include "server_mgmt_read_endpoint.h"
#include "server_http_mgmt_read_routes.h"
#include "server_mgmt_jwks_cache.h"
#include "server_management_jti.h"
#include "server_mgmt_audit.h"
#include "server_runtime_identity.h"
#include "kb_client_mtls.h"
#include "server_workflow_api.h" /* W7: /v1/workflow read+author handlers */
#include "server_native_runtime_helpers.h"
#include "workflow_control_bus.h" /* public workflow routes -> the workflows control stage */
#include "cJSON.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <stdatomic.h>

/* Narrow-link route tests intentionally omit server_agent.c.  The shipped
 * server provides the strong, commit-aware implementation. */
__attribute__((weak)) int server_agent_management_set_enabled(const char *name, int enabled)
{
   (void)name;
   (void)enabled;
   return -1;
}
/* Route-handler deps used below but not needed by server_http.c's own body
 * (kept here, not in server_http.c, to respect its 2000-line limit). */
#include "modules/git/git_forge_vault.h" /* GIT_FORGE_VAULT_AGENT/SSHKEY_CRED — per-webuser ssh-key vault */
#include "modules/git/git_host_cred.h" /* per-host git credential store for /v1/git/credentials */
#include <aimee/git/git_ops.h>         /* git_ops_run for /v1/workspace/git (WP-E) */
#include "modules/git/git_ssh_agent.h" /* git_ssh_agent_stop — drop live key handles on revoke */
#include "vault_service.h" /* vault_service_set/delete for the per-webuser ssh-key route */
#include "modules/git/git_project.h"   /* git_project_clone for /v1/workspace/clone (WP-D) */
#include "modules/git/git_org_repos.h" /* git_org_repos_list for /v1/workspace/org-repos */
#include "webuser_editor.h"            /* webuser_editor_ensure for /v1/workspace/editor (WP-I) */
#include "modules/workspace/workspace_scope.h" /* ws_scope_user_root — project workspace root */
#include "server_session_control.h"
#include "webchat_live.h" /* db1_webchat_live_get — the browser's live-turn poll */
#include "kb_client.h"    /* kb_client_index_scan — push webuser clones into aimee-kb */
#include "aimee_home.h"   /* aimee_home — proposal artifact dir for /v1/dev/submit */
#include <math.h>         /* isfinite — validate the /v1/dev/submit budget cap */
#include <errno.h>        /* strtol overflow detection for /v1/dev/submit caps */
#include "wfe_engine.h"   /* wfe_work_item_create — POST /v1/dev/submit intake */
#include "json_fluent.h"  /* jo_cstr — parse the CI-event webhook body */
#include <openssl/hmac.h> /* HMAC-SHA256 for the CI-event webhook (server links -lcrypto) */
#include <openssl/evp.h>
#include <openssl/crypto.h>
#include <openssl/sha.h>
#include <openssl/rand.h>
#include "router_advise.h"        /* S4: router_autonomous_pick/_audit for dev-submit parity */
#include "wfe_scheduler.h"        /* wfe_scheduler_notify — resume the autonomy driver */
#include "wfe_approval.h"         /* wfe_approval_record/present — human-gate approval */
#include "db1_client/wfe_store.h" /* db1_work_item_* — gate approve/reject */
#include <sys/stat.h>             /* mkdir for the proposal artifact dir */
#include <time.h>                 /* unique proposal artifact filename */

/* route_req_t + route_handler_fn now live in server_http_internal.h (shared so
 * server_ci_route.c can define its own handler). */

static int mgmt_hex_key(const char *hex, unsigned char key[32]);

/* ── route handler adapters ───────────────────────────────────────────────
 * Thin uniform-signature wrappers over the existing route_* helpers so a single
 * function-pointer table can dispatch them all. */

static int rh_health(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_health(resp, cap);
}

static int rh_ready(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_ready(resp, cap);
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

static int rh_management_action(const route_req_t *rq, char *resp, int cap)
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

static int rh_management_read_agents(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return server_http_mgmt_read_agents(resp, cap);
}

static int rh_management_read_config(const route_req_t *rq, char *resp, int cap)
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

static int rh_management_challenge(const route_req_t *rq, char *resp, int cap)
{
   return rh_management_challenge_purpose(rq, resp, cap, "management.health.v1");
}

static int rh_management_action_challenge(const route_req_t *rq, char *resp, int cap)
{
   int status = rh_management_challenge_purpose(rq, resp, cap, "management.action.v1");
   if (status == 200)
      server_http_keepalive_set(1);
   return status;
}

static int rh_management_read_challenge(const route_req_t *rq, char *resp, int cap)
{
   int status = rh_management_challenge_purpose(rq, resp, cap, "management.read.v1");
   if (status == 200)
      server_http_keepalive_set(1);
   else
      status = server_http_mgmt_read_error(
          status == 401 ? SERVER_MGMT_READ_FORBIDDEN : SERVER_MGMT_READ_UNAVAILABLE, resp, cap);
   return status;
}

static int rh_management_read_config_challenge(const route_req_t *rq, char *resp, int cap)
{
   int status = rh_management_challenge_purpose(rq, resp, cap, "management.read.config.v1");
   if (status == 200)
      server_http_keepalive_set(1);
   else
      status = server_http_mgmt_read_error(
          status == 401 ? SERVER_MGMT_READ_FORBIDDEN : SERVER_MGMT_READ_UNAVAILABLE, resp, cap);
   return status;
}

static int rh_management_health(const route_req_t *rq, char *resp, int cap)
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
static int rh_version(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_version(resp, cap);
}
static int rh_capabilities(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_capabilities(resp, cap);
}
static int rh_models(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_models(resp, cap);
}
static int rh_openapi(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   snprintf(resp, (size_t)cap, "%s", AIMEE_OPENAPI_SERVER_YAML_STR);
   return 200;
}

static int rh_rules(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_json_provider(g_rules_provider, resp, cap, "rules");
}
static int rh_dashboard_memory(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_json_provider(g_dashboard_memory_provider, resp, cap, "dashboard");
}
static int rh_dashboard_reminders(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_json_provider(g_dashboard_reminders_provider, resp, cap, "dashboard");
}
static int rh_kb_status(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = rq->body ? cJSON_Parse(rq->body) : NULL;
   cJSON *project = body ? cJSON_GetObjectItemCaseSensitive(body, "project") : NULL;
   if (cJSON_IsString(project) && project->valuestring && project->valuestring[0])
   {
      char *json = kb_client_project_status_json(project->valuestring);
      cJSON_Delete(body);
      if (!json)
         return err_json(resp, cap, 502, "kb project status unavailable");
      snprintf(resp, (size_t)cap, "%s", json);
      free(json);
      return 200;
   }
   cJSON_Delete(body);
   return route_json_provider(g_kb_status_provider, resp, cap, "kb status");
}
static int rh_kb_ingest_status(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   char *json = kb_client_ingest_status_json();
   if (!json)
      return err_json(resp, cap, 502, "kb ingest status unavailable");
   snprintf(resp, (size_t)cap, "%s", json);
   free(json);
   return 200;
}
/* Curator observability provider (§4). Kept here rather than in server_http.c
 * (which is at its line-count limit); routes.inc is part of the same TU. */
static server_http_json_provider g_kb_curator_provider = NULL;
void server_http_set_kb_curator_provider(server_http_json_provider fn)
{
   g_kb_curator_provider = fn;
}
static int rh_kb_curator(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_json_provider(g_kb_curator_provider, resp, cap, "kb curator");
}
static int rh_agents(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_json_provider(g_agents_provider, resp, cap, "agents");
}
static int rh_roadmap(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_json_provider(g_roadmap_provider, resp, cap, "roadmap");
}
static int rh_notes(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_json_provider(g_notes_list_provider, resp, cap, "notes");
}

static int rh_kb_search(const route_req_t *rq, char *resp, int cap)
{
   return route_native_post(g_kb_search_handler, rq->body, resp, cap,
                            "knowledge search is not available on this server");
}
static int rh_memory_recall(const route_req_t *rq, char *resp, int cap)
{
   /* Recall activation is session-local state in DB1.  The HTTP parser already
    * captures the credential-bound aimee-session-id for this request; bind it
    * around the synchronous native handler so the DB1 snapshot and subsequent
    * activation record use the caller's conversation rather than a worker's
    * process-derived fallback id. */
   const char *sid = server_http_identity_session_hdr();
   int bound = sid && sid[0];
   /* session_id_set_override owns a 64-byte buffer. Reject rather than
    * truncate, because two long caller ids that share a prefix must not share
    * cooldown state. */
   if (bound && (!is_safe_id(sid) || strlen(sid) >= 64))
   {
      snprintf(resp, (size_t)cap,
               "{\"error\":{\"message\":\"invalid aimee-session-id\","
               "\"type\":\"invalid_request_error\"}}");
      return 400;
   }
   if (bound)
      session_id_set_override(sid);
   int status = route_native_post(g_memory_recall_handler, rq->body, resp, cap,
                                  "memory recall is not available on this server");
   if (bound)
      session_id_clear_override();
   return status;
}
static int rh_native_primitive(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = rq->body ? cJSON_Parse(rq->body) : NULL;
   if (!cJSON_IsObject(body))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "native primitive requires a JSON object");
   }

   int native_budget_tokens = AIMEE_NATIVE_DEFAULT_BUDGET_TOKENS;
   int slot0_tokens = 0;
   int slot1_tokens = 0;
   int limit_tokens = 1024;
   int native_remaining_tokens = 0;
   int prefetch_enabled = 1;

   const cJSON *jnb = cJSON_GetObjectItemCaseSensitive(body, "native_budget_tokens");
   const cJSON *js0 = cJSON_GetObjectItemCaseSensitive(body, "slot0_tokens");
   const cJSON *js1 = cJSON_GetObjectItemCaseSensitive(body, "slot1_tokens");
   const cJSON *jl = cJSON_GetObjectItemCaseSensitive(body, "limit_tokens");
   const cJSON *jpf = cJSON_GetObjectItemCaseSensitive(body, "prefetch");
   if (jnb)
   {
      if (!cJSON_IsNumber(jnb) || jnb->valuedouble < 512.0 || jnb->valuedouble > 262144.0)
      {
         cJSON_Delete(body);
         return err_json(resp, cap, 400, "invalid native_budget_tokens");
      }
      native_budget_tokens = (int)jnb->valuedouble;
   }
   if (js0)
   {
      if (!cJSON_IsNumber(js0) || js0->valuedouble < 0.0)
      {
         cJSON_Delete(body);
         return err_json(resp, cap, 400, "invalid slot0_tokens");
      }
      slot0_tokens = (int)js0->valuedouble;
   }
   if (js1)
   {
      if (!cJSON_IsNumber(js1) || js1->valuedouble < 0.0)
      {
         cJSON_Delete(body);
         return err_json(resp, cap, 400, "invalid slot1_tokens");
      }
      slot1_tokens = (int)js1->valuedouble;
   }
   if (cJSON_IsNumber(jl) && jl->valuedouble >= 1.0 && jl->valuedouble <= 32768.0)
      limit_tokens = (int)jl->valuedouble;
   if (jpf && cJSON_IsBool(jpf))
      prefetch_enabled = cJSON_IsTrue(jpf) ? 1 : 0;

   if (!server_native_budget_check(native_budget_tokens, slot0_tokens, slot1_tokens, limit_tokens,
                                   0, &native_remaining_tokens))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400,
                      "combined aimee-native slots exceed configured native_budget_tokens");
   }

   const cJSON *jh = cJSON_GetObjectItemCaseSensitive(body, "task_hint");
   if (!cJSON_IsString(jh) || !jh->valuestring[0])
      jh = cJSON_GetObjectItemCaseSensitive(body, "query");
   cJSON *prefetch_hints =
       (prefetch_enabled && cJSON_IsString(jh) && jh->valuestring && jh->valuestring[0])
           ? server_native_extract_prefetch_hints(jh->valuestring, 4)
           : NULL;

   cJSON_DeleteItemFromObjectCaseSensitive(body, "native_primitive");
   cJSON_AddBoolToObject(body, "native_primitive", 1);
   char *wire = cJSON_PrintUnformatted(body);
   cJSON_Delete(body);
   if (!wire)
   {
      cJSON_Delete(prefetch_hints);
      return err_json(resp, cap, 500, "native primitive unavailable");
   }
   route_req_t projected = *rq;
   projected.body = wire;
   int status = rh_memory_recall(&projected, resp, cap);
   free(wire);

   if (status == 200)
   {
      cJSON *out = cJSON_Parse(resp);
      if (cJSON_IsObject(out))
      {
         cJSON *nb = cJSON_AddObjectToObject(out, "native_budget");
         if (nb)
         {
            cJSON_AddNumberToObject(nb, "configured_tokens", native_budget_tokens);
            cJSON_AddNumberToObject(nb, "slot0_tokens", slot0_tokens);
            cJSON_AddNumberToObject(nb, "slot1_tokens", slot1_tokens);
            cJSON_AddNumberToObject(nb, "slot2_budget_tokens", limit_tokens);
            cJSON_AddNumberToObject(nb, "remaining_tokens", native_remaining_tokens);
         }
         if (prefetch_hints && cJSON_GetArraySize(prefetch_hints) > 0)
         {
            cJSON_AddItemToObject(out, "prefetch_hints", prefetch_hints);
            prefetch_hints = NULL;
         }
         char *enriched = cJSON_PrintUnformatted(out);
         if (enriched && (int)strlen(enriched) < cap)
            snprintf(resp, (size_t)cap, "%s", enriched);
         free(enriched);
      }
      cJSON_Delete(out);
   }
   cJSON_Delete(prefetch_hints);
   return status;
}
static int rh_notes_search(const route_req_t *rq, char *resp, int cap)
{
   return route_native_post(g_notes_search_handler, rq->body, resp, cap,
                            "notes search is not available on this server");
}
static int rh_runs_post(const route_req_t *rq, char *resp, int cap)
{
   return route_native_post(g_runs_handler, rq->body, resp, cap,
                            "runs are not available on this server");
}

/* POST /v1/dev/submit {proposal_md, workflow?, repo?} — autonomous development
 * intake. Seeds the proposal as a work-item artifact, creates an AUTONOMOUS wfe
 * work item on the chosen workflow (default "build"), and notifies the scheduler
 * to drive it server-side. The run proceeds independent of this connection;
 * human gates park it for approval. Returns {work_item_id}. This is the ONLY way
 * an autonomous run begins — aimee never self-initiates. */
static int rh_dev_submit(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = rq->body ? cJSON_Parse(rq->body) : NULL;
   cJSON *jprop = body ? cJSON_GetObjectItemCaseSensitive(body, "proposal_md") : NULL;
   cJSON *jwf = body ? cJSON_GetObjectItemCaseSensitive(body, "workflow") : NULL;
   cJSON *jrepo = body ? cJSON_GetObjectItemCaseSensitive(body, "repo") : NULL;
   const char *proposal = (jprop && cJSON_IsString(jprop)) ? jprop->valuestring : "";
   const char *workflow_opt =
       (jwf && cJSON_IsString(jwf) && jwf->valuestring[0]) ? jwf->valuestring : NULL;
   const char *repo = (jrepo && cJSON_IsString(jrepo)) ? jrepo->valuestring : "";

   cJSON *out = NULL;
   char err[256] = "";
   int st = dev_submit_run(proposal, workflow_opt, repo, server_http_identity_principal(), &out,
                           err, sizeof err);
   cJSON_Delete(body);
   if (st == 200 && out)
   {
      char *s = cJSON_PrintUnformatted(out);
      snprintf(resp, cap, "%s", s ? s : "{}");
      free(s);
      cJSON_Delete(out);
      return 200;
   }
   cJSON_Delete(out);
   return err_json(resp, cap, st, err[0] ? err : "submit failed");
}

/* Loop-back retry cap for operator rejects on a `retry_on_reject` gate: bounds an
 * operator who keeps rejecting from churning a work item forever (audit-row blowup
 * / resource exhaustion). Counted from the immutable lifecycle log, so no schema
 * change; at/above the cap a reject is forced terminal. */
#define GATE_MAX_REJECT_RETRIES 3

/* Count prior reject_retry loop-backs at THIS gate for this work item (per-gate
 * budget: the audit row's stage column is the gate). Returns -1 on a DB read error
 * so the caller fails CLOSED (a lifecycle-table outage must not silently lift the
 * cap, since gate_apply on the work_item table would still succeed). */
static int gate_count_reject_retries(const char *id, const char *gate)
{
   db1_lifecycle_event_t *ev = NULL;
   int n = db1_lifecycle_event_list(id, &ev);
   if (n < 0)
      return -1; /* fail closed */
   int c = 0;
   for (int i = 0; i < n; i++)
      if (strcmp(ev[i].kind, "reject_retry") == 0 && strcmp(ev[i].stage, gate) == 0)
         c++;
   free(ev);
   return c;
}

/* POST /v1/workflow/items/<id>/gate {decision:"approve"|"reject", gate?} —
 * approve or reject the human gate a run is parked at. Operator-level
 * (CAP_WORKFLOW_ADMIN, outside CAPS_AUTHENTICATED) so a mere delegate/authenticated
 * bearer cannot drive a gate.
 *
 * The state change is applied via db1_work_item_gate_apply — a single guarded
 * UPDATE (WHERE current_stage + content_hash match AND pause_reason='pending_human')
 * so a double-action / reject-after-approve / concurrent-operator race cannot
 * double-apply: a precondition miss returns 409 instead of corrupting state.
 * Content is immutable while parked, so content_hash is the row's identity guard.
 *
 * Approve records a non-repudiable, content-hash-bound approval (HMAC-signed with
 * the operator key) then clears the pause. Reject is TERMINAL by default; a gate
 * may opt into loop-back via `retry_on_reject: true` (following its on_fail edge),
 * bounded by GATE_MAX_REJECT_RETRIES. Every decision appends a lifecycle audit
 * event (approve | reject | reject_retry); the append-only log is unsigned by
 * design (matching all other lifecycle events) — approvals carry their own signed
 * record for non-repudiation. The scheduler then resumes the run. */
static int rh_workflow_gate(const route_req_t *rq, char *resp, int cap)
{
   const char *id = rq->id;
   if (!id || !id[0])
   {
      return err_json(resp, cap, 400, "missing work item id");
   }
   db1_work_item_t wi;
   if (db1_work_item_get(id, &wi) != 1)
   {
      return err_json(resp, cap, 404, "no such work item");
   }
   cJSON *body = rq->body ? cJSON_Parse(rq->body) : NULL;
   cJSON *jdec = body ? cJSON_GetObjectItemCaseSensitive(body, "decision") : NULL;
   cJSON *jgate = body ? cJSON_GetObjectItemCaseSensitive(body, "gate") : NULL;
   /* Copy the decision OUT of `body` now: the cJSON doc is deleted before the
    * final response is formatted, so a pointer into it must not outlive it
    * (this was a use-after-free that echoed garbage in the success response). */
   char decision_buf[16] = "";
   if (jdec && cJSON_IsString(jdec) && jdec->valuestring)
      snprintf(decision_buf, sizeof decision_buf, "%s", jdec->valuestring);
   const char *decision = decision_buf;
   const char *actor = server_http_identity_principal();
   if (!actor || !actor[0])
      actor = "operator";

   /* The gate is ALWAYS the stage the row is currently parked at (read from the
    * row, never the request). It is the sole input to the retry decision and the
    * audit event, closing a confused-deputy where a request could name a different
    * (terminal-only) gate than the one actually parked. A request naming a
    * mismatching gate is refused rather than silently retargeted. */
   const char *gate = wi.current_stage;
   if (jgate && cJSON_IsString(jgate) && jgate->valuestring[0] &&
       strcmp(jgate->valuestring, gate) != 0)
   {
      char msg[192];
      snprintf(msg, sizeof msg, "run is parked at gate '%s', not '%s'", gate, jgate->valuestring);
      cJSON_Delete(body);
      return err_json(resp, cap, 409, msg);
   }
   if (strcmp(decision, "approve") != 0 && strcmp(decision, "reject") != 0)
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "decision must be 'approve' or 'reject'");
   }
   /* Approving a ROUNDTABLE gate is refused, mirroring wfe_gate_override's rail
    * (a human must not force-pass a panel): previously this endpoint recorded a
    * phantom approval + cleared the pause, and the engine simply re-ran the
    * gate — misleading the operator into thinking approve crossed it. The
    * levers for an escalated roundtable are: let the panel re-converge (the
    * pause clears on resume of the loop budget), raise the node's max_iters,
    * or reject. */
   if (strcmp(decision, "approve") == 0)
   {
      char ferr[256];
      wfe_def_t *gdef = wfe_load_workflow(wi.workflow_name, ferr, sizeof ferr);
      const wfe_node_t *gnode = gdef ? wfe_def_node(gdef, wi.current_stage) : NULL;
      int is_rt = gnode && gnode->block == WFE_BLK_GATE_ROUNDTABLE;
      if (gdef)
         wfe_def_free(gdef);
      if (is_rt)
      {
         char msg[256];
         snprintf(msg, sizeof msg,
                  "'%s' is a roundtable gate — a human cannot force-pass a panel. "
                  "Resume re-runs the panel; reject terminates.",
                  wi.current_stage);
         cJSON_Delete(body);
         return err_json(resp, cap, 409, msg);
      }
   }

   const char *result_kind = decision; /* audit kind; a reject may become reject_retry */
   char detail[256] = "";

   if (strcmp(decision, "approve") == 0)
   {
      /* Record the non-repudiable approval first (idempotent on a duplicate hash),
       * THEN atomically clear the pause — so the pause is never cleared without a
       * preceding signed approval. */
      int present = wfe_approval_present(id, gate, wi.content_hash);
      if (!present && wfe_approval_record(id, gate, wi.content_hash, actor) != 0)
      {
         cJSON_Delete(body);
         return err_json(resp, cap, 500, "could not record approval");
      }
      int g = db1_work_item_gate_apply(id, wi.current_stage, wi.content_hash, NULL, NULL);
      if (g < 0)
      {
         cJSON_Delete(body);
         return err_json(resp, cap, 500, "gate apply failed");
      }
      if (g == 0)
      {
         /* Not in the observed parked state. A prior identical approve having
          * already resumed it is idempotent success; anything else is a conflict. */
         cJSON_Delete(body);
         if (present)
         {
            snprintf(resp, cap,
                     "{\"work_item_id\":\"%s\",\"gate\":\"%s\",\"decision\":\"approve\"}", id,
                     gate);
            return 200;
         }
         return err_json(resp, cap, 409, "run not parked at this gate (state changed)");
      }
      /* No detail: the audit row's gate column already carries the stage. */
   }
   else /* reject — terminal by default; loop back only on an in-budget opt-in gate */
   {
      int retries = gate_count_reject_retries(id, gate); /* per-gate; -1 on DB error */
      const char *new_stage = NULL, *terminal_state = "rejected";
      char target[WFE_ID_LEN] = "";
      /* The atomic gate_apply below serializes rejects per parked state (a
       * successful loop-back changes current_stage + clears the pause, so any
       * concurrent reject hits the guard and 409s), so this pre-read retry count
       * cannot be raced past the cap. A negative count is a DB read error -> fail
       * closed (terminal), never silently unbounded. */
      if (retries < 0)
         LOG_WARN("server.workflow",
                  "gate reject %s/%s: retry count unavailable; failing closed (terminal)", id,
                  gate);
      else if (retries < GATE_MAX_REJECT_RETRIES)
      {
         char ferr[256];
         wfe_def_t *def = wfe_load_workflow(wi.workflow_name, ferr, sizeof ferr);
         if (def)
         {
            if (wfe_gate_reject_target(def, gate, target, sizeof target) == WFE_GATE_REJECT_RETRY)
            {
               new_stage = target;
               terminal_state = NULL;
               result_kind = "reject_retry";
            }
            wfe_def_free(def);
         }
         else /* unloadable def degrades to terminal, but loudly so ops can see it */
            LOG_WARN("server.workflow",
                     "gate reject %s/%s: workflow '%s' unloadable (%s); terminal", id, gate,
                     wi.workflow_name, ferr);
      }
      int g = db1_work_item_gate_apply(id, wi.current_stage, wi.content_hash, new_stage,
                                       terminal_state);
      if (g < 0)
      {
         cJSON_Delete(body);
         return err_json(resp, cap, 500, "gate apply failed");
      }
      if (g == 0)
      {
         cJSON_Delete(body);
         return err_json(resp, cap, 409, "run not parked at this gate (state changed)");
      }
      if (new_stage)
         snprintf(detail, sizeof detail, "from=%s to=%s", gate, new_stage);
      else if (retries < 0)
         snprintf(detail, sizeof detail, "stage=%s reason=retry_count_unavailable", gate);
      else if (retries >= GATE_MAX_REJECT_RETRIES)
         snprintf(detail, sizeof detail, "stage=%s reason=retry_cap_exceeded", gate);
      else
         snprintf(detail, sizeof detail, "stage=%s reason=rejected", gate);
   }

   cJSON_Delete(body);
   /* Append-only audit event (unsigned by design, like every lifecycle event;
    * non-repudiation for approvals lives in the signed approval record). The 6th
    * arg is content_hash (string); the 7th is cost (double). */
   db1_lifecycle_event_add(id, gate, result_kind, actor, detail, wi.content_hash, 0.0);
   wfe_scheduler_notify(); /* resume the run server-side */
   snprintf(resp, cap, "{\"work_item_id\":\"%s\",\"gate\":\"%s\",\"decision\":\"%s\"}", id, gate,
            result_kind);
   return 200;
}

static int rh_chat(const route_req_t *rq, char *resp, int cap)
{
   return route_completion(g_chat_handler, rq->body, resp, cap);
}
static int rh_completions(const route_req_t *rq, char *resp, int cap)
{
   return route_completion(g_completion_handler, rq->body, resp, cap);
}
static int rh_embeddings(const route_req_t *rq, char *resp, int cap)
{
   return route_completion(g_embeddings_handler, rq->body, resp, cap);
}
static int rh_responses(const route_req_t *rq, char *resp, int cap)
{
   return route_completion(g_responses_handler, rq->body, resp, cap);
}
/* POST /v1/messages buffered (stream:false). The stream:true case is intercepted
 * in handle_conn before the buffered router (see g_messages_stream_handler). */
static int rh_messages(const route_req_t *rq, char *resp, int cap)
{
   return route_completion(g_messages_handler, rq->body, resp, cap);
}
static int rh_count_tokens(const route_req_t *rq, char *resp, int cap)
{
   return route_completion(g_count_tokens_handler, rq->body, resp, cap);
}

/* POST /v1/shadow/enable -- arm shadow publishing at RUNTIME. Always boots
 * disarmed and this never persists, so it cannot survive a restart: a reboot
 * always comes up with shadow publishing OFF. CAP_SHADOW_ADMIN (full-trust). */
static int rh_shadow_enable(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   shadow_mirror_set_armed(1);
   snprintf(resp, cap,
            "{\"status\":\"armed\",\"note\":\"runtime-only; resets to off on restart\"}");
   return 200;
}

/* POST /v1/shadow/disable -- disarm and forget all subscribers. */
static int rh_shadow_disable(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   shadow_mirror_set_armed(0);
   snprintf(resp, cap, "{\"status\":\"disarmed\"}");
   return 200;
}

/* POST /v1/shadow/subscribe {"url":"<base>","bearer":"<tok>"} -- register this
 * caller's REAL ingress to receive a copy of every completion request. Gated by
 * CAP_SHADOW_ADMIN (full-trust only) AND the shadow_publish_enabled master switch;
 * a subscriber sees all prompt/response content, so both gates must be open. */
static int rh_shadow_subscribe(const route_req_t *rq, char *resp, int cap)
{
   if (!shadow_mirror_publish_enabled())
   {
      return err_json(resp, cap, 403, "shadow publishing disabled");
   }
   cJSON *body = rq->body ? cJSON_Parse(rq->body) : NULL;
   const cJSON *ju = body ? cJSON_GetObjectItemCaseSensitive(body, "url") : NULL;
   const cJSON *jb = body ? cJSON_GetObjectItemCaseSensitive(body, "bearer") : NULL;
   const char *url = (ju && cJSON_IsString(ju)) ? ju->valuestring : NULL;
   const char *bearer = (jb && cJSON_IsString(jb)) ? jb->valuestring : NULL;
   int rc = shadow_mirror_subscribe(url, bearer);
   cJSON_Delete(body);
   if (rc != 0)
   {
      return err_json(resp, cap, 400, "subscribe failed (missing url or table full)");
   }
   snprintf(resp, cap, "{\"status\":\"subscribed\",\"subscribers\":%d}",
            shadow_mirror_subscriber_count());
   return 200;
}

/* POST /v1/shadow/unsubscribe {"url":"<base>"} -- remove a subscriber. */
static int rh_shadow_unsubscribe(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = rq->body ? cJSON_Parse(rq->body) : NULL;
   const cJSON *ju = body ? cJSON_GetObjectItemCaseSensitive(body, "url") : NULL;
   const char *url = (ju && cJSON_IsString(ju)) ? ju->valuestring : NULL;
   int rc = shadow_mirror_unsubscribe(url);
   cJSON_Delete(body);
   snprintf(resp, cap, "{\"status\":\"%s\",\"subscribers\":%d}",
            rc == 0 ? "unsubscribed" : "absent", shadow_mirror_subscriber_count());
   return 200;
}

/* ── server-hosted Claude PTY session (terminal forwarding) ────────────────
 * POST /v1/cli/session            — create/ensure a server-hosted claude session
 * POST /v1/cli/session/<id>/input — queue raw input (base64) to the PTY
 * POST /v1/cli/session/<id>/resize— set the PTY window size
 * DELETE /v1/cli/session/<id>     — kill the session
 * GET  /v1/cli/session/<id>/stream— SSE of raw PTY output (handle_conn, no handler)
 * The cli_cmd is fixed server-side to "claude" (scope: Claude only) so a client
 * cannot turn this into arbitrary command execution. */
static int rh_cli_session_create(const route_req_t *rq, char *resp, int cap)
{
   if (!cli_session_pty_forwarding_enabled())
      return err_json(resp, cap, 404, "cli session forwarding disabled");
   cJSON *req = rq->body ? cJSON_Parse(rq->body) : NULL;
   if (!req)
      return err_json(resp, cap, 400, "invalid JSON body");
   cJSON *jid = cJSON_GetObjectItemCaseSensitive(req, "session_id");
   const char *id = cJSON_IsString(jid) ? jid->valuestring : NULL;
   if (!id || !id[0] || !is_safe_id(id))
   {
      cJSON_Delete(req);
      return err_json(resp, cap, 400, "valid session_id required");
   }
   cJSON *jrows = cJSON_GetObjectItemCaseSensitive(req, "rows");
   cJSON *jcols = cJSON_GetObjectItemCaseSensitive(req, "cols");
   int rows = cJSON_IsNumber(jrows) ? jrows->valueint : 0;
   int cols = cJSON_IsNumber(jcols) ? jcols->valueint : 0;
   char err[160] = "";
   int rc = cli_session_pty_ensure(id, "claude", NULL, rows, cols, err, sizeof(err));
   cJSON_Delete(req);
   if (rc != 0)
      return err_json(resp, cap, 500, err[0] ? err : "failed to create session");
   snprintf(resp, (size_t)cap, "{\"status\":\"ok\"}");
   return 200;
}
static int rh_cli_session_input(const route_req_t *rq, char *resp, int cap)
{
   if (!cli_session_pty_forwarding_enabled())
      return err_json(resp, cap, 404, "cli session forwarding disabled");
   cJSON *req = rq->body ? cJSON_Parse(rq->body) : NULL;
   if (!req)
      return err_json(resp, cap, 400, "invalid JSON body");
   cJSON *jd = cJSON_GetObjectItemCaseSensitive(req, "data");
   if (!cJSON_IsString(jd))
   {
      cJSON_Delete(req);
      return err_json(resp, cap, 400, "base64 \"data\" required");
   }
   size_t blen = strlen(jd->valuestring);
   unsigned char *buf = malloc(blen + 1);
   if (!buf)
   {
      cJSON_Delete(req);
      return err_json(resp, cap, 500, "oom");
   }
   size_t n = aimee_base64_decode(jd->valuestring, buf, blen + 1);
   int rc = (n == (size_t)-1) ? -1 : cli_session_pty_input(rq->id, buf, n);
   free(buf);
   cJSON_Delete(req);
   if (rc != 0)
      return err_json(resp, cap, 404, "unknown session or invalid input");
   snprintf(resp, (size_t)cap, "{\"status\":\"ok\"}");
   return 200;
}
static int rh_cli_session_resize(const route_req_t *rq, char *resp, int cap)
{
   if (!cli_session_pty_forwarding_enabled())
      return err_json(resp, cap, 404, "cli session forwarding disabled");
   cJSON *req = rq->body ? cJSON_Parse(rq->body) : NULL;
   if (!req)
      return err_json(resp, cap, 400, "invalid JSON body");
   cJSON *jr = cJSON_GetObjectItemCaseSensitive(req, "rows");
   cJSON *jc = cJSON_GetObjectItemCaseSensitive(req, "cols");
   int rows = cJSON_IsNumber(jr) ? jr->valueint : 0;
   int cols = cJSON_IsNumber(jc) ? jc->valueint : 0;
   int rc = cli_session_pty_resize(rq->id, rows, cols);
   cJSON_Delete(req);
   if (rc != 0)
      return err_json(resp, cap, 404, "unknown session or bad dimensions");
   snprintf(resp, (size_t)cap, "{\"status\":\"ok\"}");
   return 200;
}
static int rh_cli_session_delete(const route_req_t *rq, char *resp, int cap)
{
   if (!cli_session_pty_forwarding_enabled())
      return err_json(resp, cap, 404, "cli session forwarding disabled");
   cli_session_pty_kill(rq->id);
   snprintf(resp, (size_t)cap, "{\"status\":\"ok\"}");
   return 200;
}

static int rh_runs_get(const route_req_t *rq, char *resp, int cap)
{
   return route_runs_get(rq->id, resp, cap);
}
static int rh_runs_stop(const route_req_t *rq, char *resp, int cap)
{
   return route_runs_stop(rq->id, resp, cap);
}

static int rh_persona_current(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_persona_current(resp, cap);
}
static int rh_personas_list(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_personas_list(resp, cap);
}
static int rh_personas_create(const route_req_t *rq, char *resp, int cap)
{
   return route_persona_upsert(NULL, rq->body, resp, cap);
}
static int rh_persona_show(const route_req_t *rq, char *resp, int cap)
{
   return route_persona_show(rq->id, resp, cap);
}
static int rh_persona_put(const route_req_t *rq, char *resp, int cap)
{
   return route_persona_upsert(rq->id, rq->body, resp, cap);
}
static int rh_persona_delete(const route_req_t *rq, char *resp, int cap)
{
   return route_persona_remove(rq->id, resp, cap);
}

static int rh_role_templates_list(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_role_templates_list(resp, cap);
}
static int rh_role_template_show(const route_req_t *rq, char *resp, int cap)
{
   return route_role_template_show(rq->id, resp, cap);
}
static int rh_role_template_put(const route_req_t *rq, char *resp, int cap)
{
   return route_role_template_upsert(rq->id, rq->body, resp, cap);
}
static int rh_role_template_delete(const route_req_t *rq, char *resp, int cap)
{
   return route_role_template_remove(rq->id, resp, cap);
}

static int rh_roundtables_list(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_roundtables_list(resp, cap);
}
static int rh_roundtables_create(const route_req_t *rq, char *resp, int cap)
{
   return route_roundtable_upsert(NULL, rq->body, resp, cap);
}
static int rh_roundtable_set_active(const route_req_t *rq, char *resp, int cap)
{
   return route_roundtable_set_active(rq->body, resp, cap);
}
static int rh_roundtable_show(const route_req_t *rq, char *resp, int cap)
{
   return route_roundtable_show(rq->id, resp, cap);
}
static int rh_roundtable_put(const route_req_t *rq, char *resp, int cap)
{
   return route_roundtable_upsert(rq->id, rq->body, resp, cap);
}
static int rh_roundtable_delete(const route_req_t *rq, char *resp, int cap)
{
   return route_roundtable_remove(rq->id, resp, cap);
}

static int rh_sessions_list(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return route_sessions_list(resp, cap);
}
static int rh_session_attach(const route_req_t *rq, char *resp, int cap)
{
   return route_session_attach(rq->id, rq->body, resp, cap);
}
static int rh_session_detach(const route_req_t *rq, char *resp, int cap)
{
   return route_session_detach(rq->id, rq->body, resp, cap);
}
static int rh_session_persona_get(const route_req_t *rq, char *resp, int cap)
{
   return route_session_persona_get(rq->id, resp, cap);
}
static int rh_session_persona_set(const route_req_t *rq, char *resp, int cap)
{
   return route_session_persona_set(rq->id, rq->body, resp, cap);
}
static int rh_session_primary_get(const route_req_t *rq, char *resp, int cap)
{
   return route_session_primary_get(rq->id, resp, cap);
}
static int rh_session_primary_set(const route_req_t *rq, char *resp, int cap)
{
   return route_session_primary_set(rq->id, rq->body, resp, cap);
}
static int rh_session_primary_clear(const route_req_t *rq, char *resp, int cap)
{
   return route_session_primary_clear(rq->id, resp, cap);
}

/* ── workflow visual composer (W7) ────────────────────────────────────────
 * Read+author surface over the wfe_ definition model + DB1 run-state; logic in
 * server_workflow_api.c (self-contained JSON envelopes). */
static int rh_wf_blocks(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return wf_api_blocks(resp, cap);
}
static int rh_wf_block_put(const route_req_t *rq, char *resp, int cap)
{
   return wf_api_block_put(rq->id, rq->body, resp, cap);
}
static int rh_wf_block_delete(const route_req_t *rq, char *resp, int cap)
{
   return wf_api_block_delete(rq->id, resp, cap);
}
static int rh_wf_list(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return wf_api_list(resp, cap);
}
static int rh_wf_triggers(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return wf_api_triggers(resp, cap);
}
static int rh_wf_get(const route_req_t *rq, char *resp, int cap)
{
   return wf_api_get(rq->id, resp, cap);
}
static int rh_wf_validate(const route_req_t *rq, char *resp, int cap)
{
   return wf_api_validate(rq->body, resp, cap);
}
static int rh_wf_save(const route_req_t *rq, char *resp, int cap)
{
   return wf_api_save(rq->body, resp, cap);
}
static int rh_wf_items(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return wf_api_items(resp, cap);
}
static int rh_wf_items_all(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   return wf_api_items_all(resp, cap);
}
static int rh_wf_item(const route_req_t *rq, char *resp, int cap)
{
   return wf_api_item(rq->id, resp, cap);
}
/* rh_query_long is declared in server_http_internal.h and defined in
 * server_http_config_routes.c (moved there to keep this TU under the line cap). */
static int rh_wf_events(const route_req_t *rq, char *resp, int cap)
{
   long after = rh_query_long("after", 0);
   int limit = (int)rh_query_long("limit", 200);
   return wf_api_events(rq->id, after, limit, resp, cap);
}
static int rh_wf_proposal(const route_req_t *rq, char *resp, int cap)
{
   return wf_api_proposal(rq->id, resp, cap);
}

/* The Workflow Actions lifecycle (rh_wf_item_pause/resume/stop/delete) and
 * project-file-browser (rh_wf_repo_tree/file) route adapters are defined in
 * server_http_config_routes.c (declared in server_http_internal.h) so this TU
 * stays under the line-check ceiling; the route table below references them. */

/* The POST /v1/rpc bridge was retired once every dispatch method gained a
 * first-class /v1 route (op-parity complete; check-v1-method-coverage reports 0
 * excluded). The thin client and all co-located callers now use the dedicated
 * routes via rh_dispatch_op below; loopback_rpc remains the shared dispatch seam. */

/* Generic adapter for routes backed directly by an NDJSON method via the
 * server_dispatch loopback bridge: it injects the row's `op` as the request
 * "method" into a copy of the request body and runs it. This is the P1
 * op-parity mechanism — a new REST family is a table row (verb + path + op +
 * rh_dispatch_op), with no bespoke handler. Capability is the row's op-derived
 * cap, enforced by the outer route gate AND re-checked per method by
 * server_dispatch against the connection caps (g_rpc_conn_caps). Only safe for
 * single-response methods (the buffered HTTP listener must not block): streaming
 * or foreground-blocking methods must not use this. */
int rh_dispatch_op(const route_req_t *rq, char *resp, int cap)
{
   if (!rq->op || !rq->op[0])
      return err_json(resp, cap, 500, "route has no dispatch method");
   int tool_hook = !strcmp(rq->op, "hooks.pre") || !strcmp(rq->op, "hooks.post");
   cJSON *req = tool_hook
                    ? (rq->body_len > 0 && (size_t)rq->body_len <= AIMEE_HOOK_FRAME_MAX
                           ? aimee_ir_json_parse_frame(rq->body, (size_t)rq->body_len)
                           : NULL)
                    : ((rq->body && rq->body[0]) ? cJSON_Parse(rq->body) : cJSON_CreateObject());
   if (!req || !cJSON_IsObject(req))
   {
      cJSON_Delete(req);
      return err_json(resp, cap, 400, "invalid JSON body");
   }
   /* config.set is normally a generic dispatch-backed route, but roundtable
    * policy needs an HTTP-level 403 before entering the legacy NDJSON bridge.
    * Keep the matching guard in handle_config_set as defense in depth for
    * direct RPC callers, whose transport cannot express an HTTP status. */
   if (strcmp(rq->op, "config.set") == 0)
   {
      cJSON *jkey = cJSON_GetObjectItemCaseSensitive(req, "key");
      const char *key = cJSON_IsString(jkey) ? jkey->valuestring : NULL;
      if (roundtable_policy_config_key(key) &&
          !route_roundtable_mutation_authorized(server_http_identity_principal()))
      {
         cJSON_Delete(req);
         return err_json(resp, cap, 403,
                         "roundtable changes require the authenticated appliance administrator");
      }
      /* The memory backend is reserved the same way; refuse it here too so the
       * caller sees 403 rather than the bridge's generic error status. */
      if (key && (!strncmp(key, "memory.backend", 14) || !strncmp(key, "memory_backend", 14)) &&
          !route_roundtable_mutation_authorized(server_http_identity_principal()))
      {
         cJSON_Delete(req);
         return err_json(resp, cap, 403,
                         "memory backend changes require the appliance administrator");
      }
   }
   /* method is server-set from the matched row, never the client body. */
   cJSON_DeleteItemFromObjectCaseSensitive(req, "method");
   cJSON_AddStringToObject(req, "method", rq->op);
   char *line = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!line)
      return err_json(resp, cap, 500, "out of memory");
   int rc = loopback_rpc(line, (int)strlen(line), resp, cap, g_rpc_conn_caps);
   free(line);
   return rc;
}

static void protected_http_wipe_strings(cJSON *value)
{
   for (cJSON *item = value; item; item = item->next)
   {
      if (item->child)
         protected_http_wipe_strings(item->child);
      if (item->valuestring)
         OPENSSL_cleanse(item->valuestring, strlen(item->valuestring));
      if (item->string)
         OPENSSL_cleanse(item->string, strlen(item->string));
   }
}

/* Strict outer transport shape prevents malformed/nested caller method names
 * reaching the generic dispatch size/error path. No raw input leaves this
 * process; the private intake client sends only its safe publication frames. */
static int rh_protected_intake(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = rq->body && rq->body_len > 0
                     ? aimee_ir_json_parse_frame(rq->body, (size_t)rq->body_len)
                     : NULL;
   const cJSON *operation = cJSON_GetObjectItemCaseSensitive(body, "operation_uuid");
   const cJSON *value = cJSON_GetObjectItemCaseSensitive(body, "value");
   int valid = cJSON_IsObject(body) && cJSON_GetArraySize(body) == 2 && cJSON_IsString(operation) &&
               strlen(operation->valuestring) == 36 && cJSON_IsString(value) &&
               strlen(value->valuestring) <= 64 * 1024;
   enum
   {
      LINE_CAPACITY = 6 * 64 * 1024 + 1024
   };
   char *line = valid ? calloc(1, LINE_CAPACITY) : NULL;
   int printed = line && cJSON_AddStringToObject(body, "method", "memory.protected-intake") &&
                 cJSON_PrintPreallocated(body, line, LINE_CAPACITY, 0);
   protected_http_wipe_strings(body);
   cJSON_Delete(body);
   if (!printed)
   {
      if (line)
         OPENSSL_cleanse(line, LINE_CAPACITY);
      free(line);
      return err_json(resp, cap, valid ? 503 : 400,
                      valid ? "protected intake unavailable" : "invalid protected intake envelope");
   }
   size_t length = strlen(line);
   int result = loopback_rpc(line, (int)length, resp, cap, g_rpc_conn_caps);
   OPENSSL_cleanse(line, LINE_CAPACITY);
   free(line);
   return result;
}

/* Async dispatch-backed operation lifetime lives in server_http_op_runs.c. */

/* ── workspace resource plane (workspace-resource-plane §1) ───────────────────
 * The instance-scoped workspace registry over /v1. The backing RPCs
 * (workspace.add/get/list/remove) take a positional `args` array, so register
 * (REST body) and the {id}-bearing get/remove need bespoke shaping rather than
 * rh_dispatch_op. The {id} segment is the workspace's absolute path, carried
 * percent-encoded so its '/'s survive as one path segment. */

/* Only the root-UDS-attested web backend may deliver an operator decision.
 * An agent's own MCP/ingress bearer cannot approve its pending tool request. */
static int rh_chat_control_reply(const route_req_t *rq, char *resp, int cap)
{
   server_conn_t identity = {0};
   server_http_identity_apply(&identity);
   if (!server_http_identity_browser_operator() || !identity.vault_principal[0])
      return err_json(resp, cap, 403, "control replies require an authenticated browser user");
   cJSON *body = rq->body && rq->body_len > 0
                     ? aimee_ir_json_parse_frame(rq->body, (size_t)rq->body_len)
                     : NULL;
   const char *session = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "session_id"));
   const char *request = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "request_id"));
   const cJSON *reply = cJSON_GetObjectItemCaseSensitive(body, "reply");
   if (!session || !request || !cJSON_IsObject(reply))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "session_id, request_id and reply are required");
   }
   int rc = server_control_reply(session, request, identity.vault_principal, reply);
   cJSON_Delete(body);
   if (rc != 0)
      return err_json(resp, cap, rc == 1 ? 409 : 403,
                      "control request is stale, invalid or belongs to another user");
   snprintf(resp, cap, "{\"status\":\"ok\",\"queued\":true}");
   return 200;
}

/* Exact browser stop never queues a historical or replacement user message.
 * Legacy callers without turn_id retain the dispatch-backed operation. */
static int rh_chat_graceful_cancel(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = rq->body && rq->body_len > 0
                     ? aimee_ir_json_parse_frame(rq->body, (size_t)rq->body_len)
                     : NULL;
   if (!cJSON_IsObject(body))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "invalid cancellation frame");
   }
   const cJSON *turn_value = cJSON_GetObjectItemCaseSensitive(body, "turn_id");
   if (!turn_value)
   {
      cJSON_Delete(body);
      return rh_dispatch_op(rq, resp, cap);
   }
   server_conn_t identity = {0};
   server_http_identity_apply(&identity);
   if (!server_http_identity_browser_operator() || !identity.vault_principal[0])
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 403, "cancellation requires an authenticated browser user");
   }
   const char *session = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "session_id"));
   const char *turn = cJSON_GetStringValue(turn_value);
   if (!session || !session[0] || strlen(session) > 128 || !turn || !turn[0] ||
       strlen(turn) > 128 || cJSON_GetArraySize(body) != 2)
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "exact session_id and turn_id required");
   }
   db1_server_session_owner_t owner;
   if (db1_server_session_owner_get(session, &owner))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 503, "session ownership unavailable");
   }
   if (strcmp(owner.principal, identity.vault_principal))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 403, "session ownership mismatched");
   }
   int local = turn_registry_match_exact(session, turn);
   char sequence[32] = "";
   int rc = local < 0 ? 1
                      : server_session_capture_cancel_owned(identity.vault_principal, session, turn,
                                                            sequence, db1_session_ir_cancel);
   /* Only the durable owner's exact native-active refusal authorizes a local
    * native stop without an operator terminal. Generic refusals never do. */
   if (rc == 2 && local != 1)
      rc = 1;
   if (rc != 0 && rc != 2)
   {
      cJSON_Delete(body);
      return err_json(resp, cap, rc == 1 ? 409 : 503,
                      "exact turn cancellation refused or unavailable");
   }
   int flagged = turn_registry_cancel_exact(session, turn);
   if (rc == 2 && flagged != 1)
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 409, "native turn is no longer locally owned");
   }
   cJSON *result = cJSON_CreateObject();
   cJSON_AddStringToObject(result, "status", "ok");
   cJSON_AddStringToObject(result, "session_id", session);
   cJSON_AddStringToObject(result, "turn_id", turn);
   cJSON_AddStringToObject(result, "disposition", flagged == 1 ? "stopping" : "cancelled");
   if (rc == 0)
      cJSON_AddStringToObject(result, "terminal_sequence", sequence);
   char *wire = cJSON_PrintUnformatted(result);
   int n = wire ? snprintf(resp, (size_t)cap, "%s", wire) : -1;
   free(wire);
   cJSON_Delete(result);
   cJSON_Delete(body);
   return n > 0 && n < cap ? 200 : err_json(resp, cap, 500, "cancellation reply unavailable");
}

/* POST /v1/chat/live {session_id, since_rev} — the browser's polling source of
 * truth for an in-flight turn. The server mirrors the tmux pane scrape into the
 * db1 webchat_live row as the answer streams; the browser tails it on a fixed
 * ~500ms timer instead of reconciling the per-token SSE stream client-side (which
 * pegged a core). Returns the row ONLY when its monotonic rev advanced past
 * since_rev, so an unchanged turn returns changed:false and the browser does no
 * work. CAP_SESSION_READ (a session read, like /events). */
static int rh_chat_live(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = (rq->body && rq->body[0]) ? cJSON_Parse(rq->body) : NULL;
   if (!body || !cJSON_IsObject(body))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "invalid JSON body");
   }
   const cJSON *jsid = cJSON_GetObjectItemCaseSensitive(body, "session_id");
   const cJSON *jsince = cJSON_GetObjectItemCaseSensitive(body, "since_rev");
   const char *sid = (cJSON_IsString(jsid) && jsid->valuestring) ? jsid->valuestring : NULL;
   long long since = cJSON_IsNumber(jsince) ? (long long)jsince->valuedouble : -1;
   if (!sid || !sid[0])
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "session_id required");
   }
   char *turn_id = NULL, *text = NULL, *status = NULL;
   long long rev = 0;
   int found = db1_webchat_live_get(sid, since, &turn_id, &text, &status, &rev);
   cJSON_Delete(body);
   cJSON *out = cJSON_CreateObject();
   cJSON_AddBoolToObject(out, "changed", found == 1);
   if (found == 1)
   {
      cJSON_AddNumberToObject(out, "rev", (double)rev);
      cJSON_AddStringToObject(out, "turn_id", turn_id ? turn_id : "");
      cJSON_AddStringToObject(out, "text", text ? text : "");
      cJSON_AddStringToObject(out, "status", status ? status : "");
   }
   else
      cJSON_AddNumberToObject(out, "rev", (double)since); /* echo the cursor back */
   free(turn_id);
   free(text);
   free(status);
   char *s = cJSON_PrintUnformatted(out);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(out);
   return (n > 0 && n < cap) ? 200 : err_json(resp, cap, 500, "live response too large");
}

/* ── detached-runner reverse channel over /v1 (workspace-resource-plane §3) ──
 * The filesystem-authority client serving a `detached` workspace polls for the
 * next op the server needs done against its working tree, executes it locally,
 * and posts the result back. These are the TCP-reachable twins of the
 * local-socket `runner.poll` / `runner.respond` RPCs — gated by tool:execute
 * (the caller IS the fs/exec authority), so a remote serving client can drive
 * them over the authenticated /v1 listener. The HTTP poll uses a SHORT bounded
 * wait (the single-threaded listener must not block on the 25s socket poll);
 * the client simply re-polls, exactly as its serve loop already does. */
#define V1_RUNNER_POLL_MS 2000

static const char *rq_body_str(const cJSON *body, const char *key)
{
   const cJSON *v = body ? cJSON_GetObjectItemCaseSensitive(body, key) : NULL;
   return (cJSON_IsString(v) && v->valuestring) ? v->valuestring : NULL;
}

/* POST /v1/runner/poll {workspace_id} → {ok, have_op, op?} */
static int rh_runner_poll(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = (rq->body && rq->body[0]) ? cJSON_Parse(rq->body) : NULL;
   const char *wsid = rq_body_str(body, "workspace_id");
   if (!wsid || !wsid[0])
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "missing workspace_id");
   }
   /* A CLI that has finished closes its private channel (no op is fetched). */
   if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(body, "close")))
   {
      int closed = ws_runner_registry_close_channel(wsid);
      cJSON_Delete(body);
      if (closed != 0)
         return err_json(resp, cap, 400, "only a runner channel can be closed");
      snprintf(resp, (size_t)cap, "{\"ok\":true,\"closed\":true}");
      return 200;
   }
   int unserved = 0; /* poll paces an unserved tree itself; see its header */
   (void)ws_runner_registry_register_configured(wsid);
   cJSON *op = ws_runner_registry_poll(wsid, V1_RUNNER_POLL_MS, &unserved);
   cJSON_Delete(body);

   cJSON *out = cJSON_CreateObject();
   if (!out)
   {
      cJSON_Delete(op);
      return err_json(resp, cap, 500, "out of memory");
   }
   cJSON_AddBoolToObject(out, "ok", 1);
   cJSON_AddBoolToObject(out, "have_op", op != NULL);
   /* Distinct from have_op: "there is no work" vs "there is no runner". A
    * client that knows the difference can stop or warn instead of polling a
    * tree that will never answer. */
   cJSON_AddBoolToObject(out, "served", !unserved);
   if (op)
      cJSON_AddItemToObject(out, "op", op); /* transfers ownership */
   char *s = cJSON_PrintUnformatted(out);
   cJSON_Delete(out);
   if (!s)
      return err_json(resp, cap, 500, "out of memory");
   snprintf(resp, (size_t)cap, "%s", s);
   free(s);
   return 200;
}

/* POST /v1/runner/respond {workspace_id, response:{...}} → {ok} */
static int rh_runner_respond(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = (rq->body && rq->body[0]) ? cJSON_Parse(rq->body) : NULL;
   const char *wsid = rq_body_str(body, "workspace_id");
   const cJSON *r = body ? cJSON_GetObjectItemCaseSensitive(body, "response") : NULL;
   if (!wsid || !wsid[0] || !cJSON_IsObject(r))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "missing workspace_id or response object");
   }
   cJSON *owned = cJSON_Duplicate(r, 1);
   int rc = owned ? ws_runner_registry_respond(wsid, owned) : -1;
   cJSON_Delete(body);
   if (rc != 0)
      return err_json(resp, cap, 404, "no runner registered for workspace");
   snprintf(resp, (size_t)cap, "{\"ok\":true}");
   return 200;
}

/* ── the registry ─────────────────────────────────────────────────────────
 * Rows are matched first-to-last; matches are mutually exclusive across
 * (verb, path, suffix), so order is not significant for correctness. */
const http_route_t g_v1_routes[] = {
    /* Public: liveness, capability advertisement, model catalog, contract. */
    {"GET", "/v1/health", NULL, RM_EXACT, NULL, 0, rh_health},
    {"GET", "/v1/ready", NULL, RM_EXACT, NULL, 0, rh_ready},
    {"POST", "/v1/management/challenge", NULL, RM_EXACT, NULL, 0, rh_management_challenge},
    {"POST", "/v1/management/action/challenge", NULL, RM_EXACT, NULL, 0,
     rh_management_action_challenge},
    {"POST", "/v1/management/read/challenge", NULL, RM_EXACT, NULL, 0,
     rh_management_read_challenge},
    {"POST", "/v1/management/read/config/challenge", NULL, RM_EXACT, NULL, 0,
     rh_management_read_config_challenge},
    {"GET", "/v1/management/health", NULL, RM_EXACT, NULL, 0, rh_management_health},
    {"POST", "/v1/management/action", NULL, RM_EXACT, NULL, 0, rh_management_action},
    {"GET", "/v1/management/read/agents", NULL, RM_EXACT, NULL, 0, rh_management_read_agents},
    {"GET", "/v1/management/read/config", NULL, RM_EXACT, NULL, 0, rh_management_read_config},
    {"GET", "/v1/version", NULL, RM_EXACT, NULL, 0, rh_version},
    {"GET", "/v1/capabilities", NULL, RM_EXACT, NULL, 0, rh_capabilities},
    {"GET", "/v1/models", NULL, RM_EXACT, NULL, 0, rh_models},
    {"GET", "/v1/openapi.json", NULL, RM_EXACT, NULL, 0, rh_openapi},
    /* The client's route map. Public for the same reason the OpenAPI document
     * is: it describes the surface, it grants nothing, and a client that cannot
     * read it cannot address the server at all — so gating it would make an
     * auth failure look like a missing command. */
    {"GET", "/v1/cli/manifest", NULL, RM_EXACT, NULL, 0, rh_cli_manifest},
    {"GET", "/v1/openapi.yaml", NULL, RM_EXACT, NULL, 0, rh_openapi},

    /* Reads / queries — cap derived from the NDJSON twin where one exists, else
     * a direct dashboard/session-read classification. */
    {"GET", "/v1/rules", NULL, RM_EXACT, "rules.list", 0, rh_rules},
    {"GET", "/v1/dashboard/memory", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_dashboard_memory},
    {"GET", "/v1/dashboard/reminders", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ,
     rh_dashboard_reminders},
    {"GET", "/v1/kb/status", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_kb_status},
    {"GET", "/v1/kb/ingest/status", NULL, RM_EXACT, NULL, CAP_INDEX_READ, rh_kb_ingest_status},
    /* There are no write-tier grant routes here, deliberately. This comment used
     * to describe a UDS-only family that has since been removed: see
     * v1_route_requires_uds, which kept the reason -- proxying grant
     * administration meant aimee-server holding an administrative identity on
     * aimee-kb, which a single-tenant data-plane service should not have.
     * Grants are administered against aimee-kb's own /v1/write-tier-grants
     * routes. The comment outlived the routes and read as if they were below. */
    {"GET", "/v1/kb/curator", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_kb_curator},
    {"GET", "/v1/agents", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_agents},
    {"GET", "/v1/roadmap", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_roadmap},
    {"GET", "/v1/curiosity", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_curiosity},
    {"GET", "/v1/notes", NULL, RM_EXACT, NULL, CAP_SESSION_READ, rh_notes},

    /* Native query POSTs. */
    {"POST", "/v1/kb/search", NULL, RM_EXACT, NULL, CAP_INDEX_READ, rh_kb_search},
    {"POST", "/v1/memory/recall", NULL, RM_EXACT, "memory.recall", 0, rh_memory_recall},
    {"POST", "/v1/native/primitive", NULL, RM_EXACT, NULL, CAP_MEMORY_READ, rh_native_primitive},
    {"POST", "/v1/native/tools", NULL, RM_EXACT, NULL, CAP_SESSION_READ, rh_native_tools},
    {"POST", "/v1/notes/search", NULL, RM_EXACT, NULL, CAP_SESSION_READ, rh_notes_search},

    /* Memory read family (hub-migration P1), dispatch-backed; caps derived from
     * the op (memory.* reads -> CAP_MEMORY_READ). memory.store (write) is not
     * exposed here. (memory.recall above keeps its bespoke native handler.) */
    {"POST", "/v1/memory/validity", NULL, RM_EXACT, "memory.validity", 0, rh_dispatch_op},
    {"POST", "/v1/memory/hygiene", NULL, RM_EXACT, "memory.hygiene", 0, rh_dispatch_op},
    {"POST", "/v1/memory/search", NULL, RM_EXACT, "memory.search", 0, rh_dispatch_op},
    {"POST", "/v1/memory/list", NULL, RM_EXACT, "memory.list", 0, rh_dispatch_op},
    {"POST", "/v1/memory/review", NULL, RM_EXACT, "memory.review_list", 0, rh_dispatch_op},
    {"POST", "/v1/memory/reject", NULL, RM_EXACT, "memory.reject", 0, rh_dispatch_op},
    {"POST", "/v1/memory/restore", NULL, RM_EXACT, "memory.restore", 0, rh_dispatch_op},
    {"GET", "/v1/memory/stats", NULL, RM_EXACT, "memory.stats", 0, rh_dispatch_op},
    {"POST", "/v1/memory/get", NULL, RM_EXACT, "memory.get", 0, rh_dispatch_op},
    {"POST", "/v1/memory/evidence", NULL, RM_EXACT, "memory.evidence", 0, rh_dispatch_op},
    {"POST", "/v1/action/receipt", NULL, RM_EXACT, "action.receipt", 0, rh_dispatch_op},
    {"POST", "/v1/task/projection", NULL, RM_EXACT, "task.projection", 0, rh_dispatch_op},
    {"POST", "/v1/memory/serve", NULL, RM_EXACT, "memory.serve", 0, rh_dispatch_op},
    {"POST", "/v1/memory/claim-card", NULL, RM_EXACT, "memory.claim_card", 0, rh_dispatch_op},
    {"POST", "/v1/memory/delete", NULL, RM_EXACT, "memory.delete", 0, rh_dispatch_op},
    {"POST", "/v1/memory/supersede", NULL, RM_EXACT, "memory.supersede", 0, rh_dispatch_op},
    {"POST", "/v1/memory/correction_proposals", NULL, RM_EXACT, "memory.correction_proposals", 0,
     rh_dispatch_op},
    {"POST", "/v1/memory/review_correction", NULL, RM_EXACT, "memory.review_correction", 0,
     rh_dispatch_op},
    {"GET", "/v1/memory/read", NULL, RM_EXACT, "memory.read", 0, rh_dispatch_op},

    /* Write families (hub-migration P1), dispatch-backed data-plane writes:
     * their ops are listed in g_v1_write_ops, so the TCP listener denies them at
     * remote_writes=off and allows them only at remote_writes=data/full after
     * capability checks. caps still derive from the op. */
    {"POST", "/v1/console/memory", NULL, RM_EXACT, NULL, CAP_MEMORY_ADMIN, rh_module_console_admin},
    {"POST", "/v1/console/memory/", NULL, RM_EXACT, NULL, CAP_MEMORY_ADMIN,
     rh_module_console_admin},
    {"POST", "/v1/memory/store", NULL, RM_EXACT, "memory.store", 0, rh_dispatch_op},
    {"POST", "/v1/memory/protected-intake", NULL, RM_EXACT, "memory.protected-intake", 0,
     rh_protected_intake},
    {"POST", "/v1/wm/set", NULL, RM_EXACT, "wm.set", 0, rh_dispatch_op},
    {"POST", "/v1/attempts/record", NULL, RM_EXACT, "attempt.record", 0, rh_dispatch_op},
    {"POST", "/v1/rules/delete", NULL, RM_EXACT, "rules.delete", 0, rh_dispatch_op},
    /* Typed-fact correction surface (§3 / §4). Data-plane writes, so their ops are
     * listed in g_v1_write_ops below — without that a caller holding only the
     * shared bearer would reach them with no write grant at all. */
    {"POST", "/v1/facts/retract", NULL, RM_EXACT, "facts.retract", 0, rh_dispatch_op},
    {"POST", "/v1/entities/merge", NULL, RM_EXACT, "entities.merge", 0, rh_dispatch_op},
    {"POST", "/v1/entities/unmerge", NULL, RM_EXACT, "entities.unmerge", 0, rh_dispatch_op},
    {"POST", "/v1/collab_rules/approve", NULL, RM_EXACT, "collab_rules.approve", 0, rh_dispatch_op},
    {"POST", "/v1/collab_rules/reject", NULL, RM_EXACT, "collab_rules.reject", 0, rh_dispatch_op},
    {"POST", "/v1/collab_rules/retire", NULL, RM_EXACT, "collab_rules.retire", 0, rh_dispatch_op},
    {"POST", "/v1/skills/create", NULL, RM_EXACT, "skill.create", 0, rh_dispatch_op},
    {"POST", "/v1/skills/edit", NULL, RM_EXACT, "skill.edit", 0, rh_dispatch_op},
    {"POST", "/v1/skills/archive", NULL, RM_EXACT, "skill.archive", 0, rh_dispatch_op},
    {"POST", "/v1/skills/pin", NULL, RM_EXACT, "skill.pin", 0, rh_dispatch_op},

    /* Code-index read family (hub-migration P1). First-class REST routes backed
     * by their NDJSON method twins through the server_dispatch loopback bridge
     * (rh_dispatch_op); cap derived from the op == CAP_INDEX_READ. index.scan
     * (a write) is intentionally not exposed here. */
    {"POST", "/v1/index/find", NULL, RM_EXACT, "index.find", 0, rh_dispatch_op},
    {"POST", "/v1/index/list", NULL, RM_EXACT, "index.list", 0, rh_dispatch_op},
    {"POST", "/v1/index/verify", NULL, RM_EXACT, "index.verify", 0, rh_dispatch_op},
    {"POST", "/v1/index/structure", NULL, RM_EXACT, "index.structure", 0, rh_dispatch_op},
    {"POST", "/v1/index/span", NULL, RM_EXACT, "index.span", 0, rh_dispatch_op},
    {"POST", "/v1/index/history", NULL, RM_EXACT, "index.history", 0, rh_dispatch_op},
    {"POST", "/v1/index/investigate", NULL, RM_EXACT, "index.investigate", 0, rh_dispatch_op},
    {"POST", "/v1/index/hybrid", NULL, RM_EXACT, "index.hybrid", 0, rh_dispatch_op},
    {"POST", "/v1/index/find_callers", NULL, RM_EXACT, "index.find_callers", 0, rh_dispatch_op},
    {"POST", "/v1/index/deps", NULL, RM_EXACT, "index.deps", 0, rh_dispatch_op},
    {"POST", "/v1/index/blast_radius", NULL, RM_EXACT, "index.blast_radius", 0, rh_dispatch_op},

    /* Skill + work-queue read families (hub-migration P1), same dispatch-backed
     * pattern; caps derived from the op (skill.list/show, work.list/stats are all
     * CAP_SESSION_READ). Mutating skill and work methods are not exposed here. */
    {"GET", "/v1/skills", NULL, RM_EXACT, "skill.list", 0, rh_dispatch_op},
    {"POST", "/v1/skills/show", NULL, RM_EXACT, "skill.show", 0, rh_dispatch_op},
    {"GET", "/v1/hosts", NULL, RM_EXACT, "hosts.list", 0, rh_dispatch_op},
    {"GET", "/v1/embedders", NULL, RM_EXACT, "embedders.list", 0, rh_dispatch_op},

    /* HUD status + trajectory export read families (hub-migration P1),
     * dispatch-backed; caps derived from the op (both CAP_SESSION_READ). */
    {"GET", "/v1/hud", NULL, RM_EXACT, "hud.status", 0, rh_dispatch_op},
    {"POST", "/v1/trajectory/export", NULL, RM_EXACT, "trajectory.export", 0, rh_dispatch_op},

    /* Toolset / collab-rule / working-memory / attempt-log / aux-config read
     * families (hub-migration P1), dispatch-backed; caps derived from the op
     * (CAP_SESSION_READ, except collab_rules reads which are CAP_RULES_READ).
     * Mutating twins (toolset writes, collab_rules approve/reject/retire, wm.set,
     * attempt.record, aux.test) are not exposed here. */
    {"GET", "/v1/toolsets", NULL, RM_EXACT, "toolset.list", 0, rh_dispatch_op},
    {"POST", "/v1/toolsets/show", NULL, RM_EXACT, "toolset.show", 0, rh_dispatch_op},

    /* Harness hooks + tool execution. These dispatch CAP_TOOL_EXECUTE methods, so
     * server_http_route_allowed gates them to remote_writes==full over the TCP
     * listener (privileged tier) while the local UDS — the co-located AI-tool
     * integration that actually drives them — bypasses as the trusted same-user
     * peer. Giving them first-class routes lets the CLI reach them without the
     * retired generic dispatch endpoint (op-parity: removed from
     * check-v1-method-coverage's EXCLUDED). */
    {"POST", "/v1/hooks/pre", NULL, RM_EXACT, "hooks.pre", 0, rh_dispatch_op},
    {"POST", "/v1/hooks/post", NULL, RM_EXACT, "hooks.post", 0, rh_dispatch_op},
    {"POST", "/v1/hooks/session_start", NULL, RM_EXACT, "hooks.session_start", 0, rh_dispatch_op},
    {"POST", "/v1/hooks/session_end", NULL, RM_EXACT, "hooks.session_end", 0, rh_dispatch_op},
    /* Workspace-independent SessionStart brief for the remote thin client
     * (Proposal 1 Phase 1): side-effect-free build_session_context assembly,
     * distinct from /v1/sessions/brief (which reads a persisted brief). */
    {"POST", "/v1/session/brief_assemble", NULL, RM_EXACT, "session.brief_assemble", 0,
     rh_dispatch_op},
    {"POST", "/v1/memory/user_capture", NULL, RM_EXACT, "memory.user_capture", 0, rh_dispatch_op},
    {"POST", "/v1/tools/execute", NULL, RM_EXACT, "tool.execute", 0, rh_dispatch_op},
    {"GET", "/v1/collab_rules", NULL, RM_EXACT, "collab_rules.list", 0, rh_dispatch_op},
    {"GET", "/v1/collab_rules/active", NULL, RM_EXACT, "collab_rules.list_active", 0,
     rh_dispatch_op},
    {"POST", "/v1/wm/list", NULL, RM_EXACT, "wm.list", 0, rh_dispatch_op},
    {"POST", "/v1/attempts/list", NULL, RM_EXACT, "attempt.list", 0, rh_dispatch_op},
    {"GET", "/v1/aux/config", NULL, RM_EXACT, "aux.config_show", 0, rh_dispatch_op},
    {"GET", "/v1/config", NULL, RM_EXACT, "config.show", 0, rh_dispatch_op},
    {"POST", "/v1/config/get", NULL, RM_EXACT, "config.get", 0, rh_dispatch_op},
    {"GET", "/v1/config/deploy-env", NULL, RM_EXACT, "config.deploy_env", 0, rh_dispatch_op},
    {"POST", "/v1/config/set", NULL, RM_EXACT, "config.set", 0, rh_dispatch_op},

    /* cron.* family (op-parity P1 wave 1) — single-response, object-body
     * methods, so each is a plain dispatch-op row. */
    {"GET", "/v1/cron", NULL, RM_EXACT, "cron.list", 0, rh_dispatch_op},
    {"POST", "/v1/cron/add", NULL, RM_EXACT, "cron.add", 0, rh_dispatch_op},
    {"POST", "/v1/cron/show", NULL, RM_EXACT, "cron.show", 0, rh_dispatch_op},
    {"POST", "/v1/cron/history", NULL, RM_EXACT, "cron.history", 0, rh_dispatch_op},
    {"POST", "/v1/cron/run", NULL, RM_EXACT, "cron.run", 0, rh_dispatch_op},
    {"POST", "/v1/cron/enable", NULL, RM_EXACT, "cron.enable", 0, rh_dispatch_op},
    {"POST", "/v1/cron/disable", NULL, RM_EXACT, "cron.disable", 0, rh_dispatch_op},
    {"POST", "/v1/cron/remove", NULL, RM_EXACT, "cron.remove", 0, rh_dispatch_op},

    /* delegate.* / job.* / jobs.* / agent.* / episode.* (op-parity wave 2).
     * launch/start/setup return a job id immediately (async), so they are safe
     * for the inline dispatch bridge; none stream. */
    {"GET", "/v1/delegate/log", NULL, RM_EXACT, "delegate.log", 0, rh_dispatch_op},
    {"GET", "/v1/delegate/backend_list", NULL, RM_EXACT, "delegate.backend_list", 0,
     rh_dispatch_op},
    {"POST", "/v1/delegate/status", NULL, RM_EXACT, "delegate.status", 0, rh_dispatch_op},
    {"GET", "/v1/delegate/sandbox/images", NULL, RM_EXACT, "delegate.sandbox_list", 0,
     rh_dispatch_op},
    {"POST", "/v1/delegate/sandbox/gc", NULL, RM_EXACT, "delegate.sandbox_gc", 0, rh_dispatch_op},
    /* Credential vault (WP-C.1): the vault gates on the attested UDS principal
     * (a TCP caller gets no principal and the service refuses the root-key push),
     * so these are dispatched through the same inline bridge as the delegate
     * methods. None stream. */
    {"POST", "/v1/vault/unlock", NULL, RM_EXACT, "vault.unlock", 0, rh_dispatch_op},
    {"POST", "/v1/vault/rekey", NULL, RM_EXACT, "vault.rekey", 0, rh_dispatch_op},
    {"POST", "/v1/vault/set", NULL, RM_EXACT, "vault.set", 0, rh_dispatch_op},
    {"POST", "/v1/vault/set_server", NULL, RM_EXACT, "vault.set_server", 0, rh_dispatch_op},
    {"POST", "/v1/vault/capability", NULL, RM_EXACT, "vault.capability", 0, rh_dispatch_op},
    {"POST", "/v1/vault/list", NULL, RM_EXACT, "vault.list", 0, rh_dispatch_op},
    {"POST", "/v1/vault/delete", NULL, RM_EXACT, "vault.delete", 0, rh_dispatch_op},
    {"POST", "/v1/vault/lock", NULL, RM_EXACT, "vault.lock", 0, rh_dispatch_op},
    {"POST", "/v1/cert/issue", NULL, RM_EXACT, "cert.issue", 0, rh_dispatch_op},
    {"POST", "/v1/cert/sign", NULL, RM_EXACT, "cert.sign", 0, rh_dispatch_op},
    {"POST", "/v1/cert/list", NULL, RM_EXACT, "cert.list", 0, rh_dispatch_op},
    {"POST", "/v1/cert/revoke", NULL, RM_EXACT, "cert.revoke", 0, rh_dispatch_op},
    /* Background-only over /v1: the thin client forces `background` (returns a
     * job_id to poll via the /v1/jobs routes); a foreground delegate streams and
     * would tie up a listener thread, so remote callers use background mode. */
    {"POST", "/v1/delegate/run", NULL, RM_EXACT, "delegate", 0, rh_dispatch_op},
    {"POST", "/v1/delegate/reply", NULL, RM_EXACT, "delegate.reply", 0, rh_dispatch_op},
    {"POST", "/v1/delegate/launch", NULL, RM_EXACT, "delegate.launch", 0, rh_dispatch_op},
    {"POST", "/v1/delegate/reservation/forget", NULL, RM_EXACT, "delegate.reservation.forget", 0,
     rh_dispatch_op},
    {"POST", "/v1/delegate/cancel_unassigned", NULL, RM_EXACT, "delegate.cancel_unassigned", 0,
     rh_dispatch_op},
    {"POST", "/v1/delegate/backend_exec", NULL, RM_EXACT, "delegate.backend_exec", 0,
     rh_dispatch_op},
    {"GET", "/v1/job/list", NULL, RM_EXACT, "job.list", 0, rh_dispatch_op},
    {"POST", "/v1/job/start", NULL, RM_EXACT, "job.start", 0, rh_dispatch_op},
    {"POST", "/v1/job/status", NULL, RM_EXACT, "job.status", 0, rh_dispatch_op},
    {"POST", "/v1/job/cancel", NULL, RM_EXACT, "job.cancel", 0, rh_dispatch_op},
    {"GET", "/v1/jobs/list", NULL, RM_EXACT, "jobs.list", 0, rh_dispatch_op},
    {"POST", "/v1/jobs/status", NULL, RM_EXACT, "jobs.status", 0, rh_dispatch_op},
    {"POST", "/v1/jobs/logs", NULL, RM_EXACT, "jobs.logs", 0, rh_dispatch_op},
    {"POST", "/v1/jobs/cancel", NULL, RM_EXACT, "jobs.cancel", 0, rh_dispatch_op},
    {"GET", "/v1/model/list", NULL, RM_EXACT, "model.list", 0, rh_dispatch_op},
    {"GET", "/v1/model/local", NULL, RM_EXACT, "model.local", 0, rh_dispatch_op},
    {"POST", "/v1/model/add", NULL, RM_EXACT, "model.add", 0, rh_dispatch_op},
    {"POST", "/v1/model/remove", NULL, RM_EXACT, "model.remove", 0, rh_dispatch_op},
    {"POST", "/v1/model/enable", NULL, RM_EXACT, "model.enable", 0, rh_dispatch_op},
    {"POST", "/v1/model/roles", NULL, RM_EXACT, "model.roles", 0, rh_dispatch_op},
    {"POST", "/v1/model/personas", NULL, RM_EXACT, "model.personas", 0, rh_dispatch_op},
    {"POST", "/v1/model/set", NULL, RM_EXACT, "model.set", 0, rh_dispatch_op},
    {"POST", "/v1/model/disable", NULL, RM_EXACT, "model.disable", 0, rh_dispatch_op},
    {"POST", "/v1/model/probe", NULL, RM_EXACT, "model.probe", 0, rh_dispatch_op},
    {"GET", "/v1/model/stats", NULL, RM_EXACT, "model.stats", 0, rh_dispatch_op},
    {"POST", "/v1/model/draft", NULL, RM_EXACT, "model.draft", 0, rh_dispatch_op},
    {"POST", "/v1/model/generate", NULL, RM_EXACT, "model.generate", 0, rh_dispatch_op},
    {"POST", "/v1/model/setup", NULL, RM_EXACT, "model.setup", 0, rh_dispatch_op},
    {"POST", "/v1/model/setup_poll", NULL, RM_EXACT, "model.setup_poll", 0, rh_dispatch_op},
    {"POST", "/v1/model/cli_oauth_start", NULL, RM_EXACT, "model.cli_oauth_start", 0,
     rh_dispatch_op},
    {"POST", "/v1/model/cli_oauth_code", NULL, RM_EXACT, "model.cli_oauth_code", 0, rh_dispatch_op},
    {"POST", "/v1/model/cli_oauth_poll", NULL, RM_EXACT, "model.cli_oauth_poll", 0, rh_dispatch_op},
    {"POST", "/v1/model/episodes", NULL, RM_EXACT, "model.episodes", 0, rh_dispatch_op},
    /* Pre-rename spelling of the roster routes, kept because /v1 is a PUBLISHED
     * contract (api/openapi-server-v1.yaml, the generated SDKs, third-party
     * clients) and nothing required this path to be freed -- unlike the model
     * routes, which the catalog had to vacate. They dispatch the same ops, so
     * the two spellings cannot diverge in behaviour. */
    {"GET", "/v1/agent/list", NULL, RM_EXACT, "model.list", 0, rh_dispatch_op},
    {"GET", "/v1/agent/local", NULL, RM_EXACT, "model.local", 0, rh_dispatch_op},
    {"POST", "/v1/agent/add", NULL, RM_EXACT, "model.add", 0, rh_dispatch_op},
    {"POST", "/v1/agent/remove", NULL, RM_EXACT, "model.remove", 0, rh_dispatch_op},
    {"POST", "/v1/agent/enable", NULL, RM_EXACT, "model.enable", 0, rh_dispatch_op},
    {"POST", "/v1/agent/roles", NULL, RM_EXACT, "model.roles", 0, rh_dispatch_op},
    {"POST", "/v1/agent/personas", NULL, RM_EXACT, "model.personas", 0, rh_dispatch_op},
    {"POST", "/v1/agent/set", NULL, RM_EXACT, "model.set", 0, rh_dispatch_op},
    {"POST", "/v1/agent/disable", NULL, RM_EXACT, "model.disable", 0, rh_dispatch_op},
    {"POST", "/v1/agent/probe", NULL, RM_EXACT, "model.probe", 0, rh_dispatch_op},
    {"GET", "/v1/agent/stats", NULL, RM_EXACT, "model.stats", 0, rh_dispatch_op},
    {"POST", "/v1/agent/draft", NULL, RM_EXACT, "model.draft", 0, rh_dispatch_op},
    {"POST", "/v1/agent/setup", NULL, RM_EXACT, "model.setup", 0, rh_dispatch_op},
    {"POST", "/v1/agent/setup_poll", NULL, RM_EXACT, "model.setup_poll", 0, rh_dispatch_op},
    {"POST", "/v1/agent/cli_oauth_start", NULL, RM_EXACT, "model.cli_oauth_start", 0,
     rh_dispatch_op},
    {"POST", "/v1/agent/cli_oauth_code", NULL, RM_EXACT, "model.cli_oauth_code", 0, rh_dispatch_op},
    {"POST", "/v1/agent/cli_oauth_poll", NULL, RM_EXACT, "model.cli_oauth_poll", 0, rh_dispatch_op},
    {"POST", "/v1/agent/episodes", NULL, RM_EXACT, "model.episodes", 0, rh_dispatch_op},
    {"GET", "/v1/episode/list", NULL, RM_EXACT, "episode.list", 0, rh_dispatch_op},

    /* provider.* / model.* / api.* (op-parity wave 3). */
    {"POST", "/v1/provider/connection_models", NULL, RM_EXACT, "provider.connection_models", 0,
     rh_dispatch_op},
    {"GET", "/v1/provider/connections", NULL, RM_EXACT, "provider.connections", 0, rh_dispatch_op},
    {"POST", "/v1/provider/save_connection", NULL, RM_EXACT, "provider.save_connection", 0,
     rh_dispatch_op},
    {"POST", "/v1/provider/remove_connection", NULL, RM_EXACT, "provider.remove_connection", 0,
     rh_dispatch_op},
    {"GET", "/v1/provider/list", NULL, RM_EXACT, "provider.list", 0, rh_dispatch_op},
    {"GET", "/v1/provider/models", NULL, RM_EXACT, "provider.models", 0, rh_dispatch_op},
    {"POST", "/v1/provider/get", NULL, RM_EXACT, "provider.get", 0, rh_dispatch_op},
    {"POST", "/v1/provider/show", NULL, RM_EXACT, "provider.show", 0, rh_dispatch_op},
    {"POST", "/v1/provider/set", NULL, RM_EXACT, "provider.set", 0, rh_dispatch_op},
    {"POST", "/v1/provider/quota", NULL, RM_EXACT, "provider.quota", 0, rh_dispatch_op},
    {"POST", "/v1/provider/test", NULL, RM_EXACT, "provider.test", 0, rh_dispatch_op},
    {"GET", "/v1/catalog/list", NULL, RM_EXACT, "catalog.list", 0, rh_dispatch_op},
    {"GET", "/v1/catalog/show", NULL, RM_EXACT, "catalog.show", 0, rh_dispatch_op},
    {"POST", "/v1/catalog/refresh", NULL, RM_EXACT, "catalog.refresh", 0, rh_dispatch_op},
    {"GET", "/v1/api/status", NULL, RM_EXACT, "api.status", 0, rh_dispatch_op},
    {"POST", "/v1/api/enable", NULL, RM_EXACT, "api.enable", 0, rh_dispatch_op},
    {"POST", "/v1/api/rotate_bearer", NULL, RM_EXACT, "api.rotate_bearer", 0, rh_dispatch_op},
    {"POST", "/v1/api/enroll_bearer", NULL, RM_EXACT, "api.enroll_bearer", 0, rh_dispatch_op},
    {"POST", "/v1/api/disable", NULL, RM_EXACT, "api.disable", 0, rh_dispatch_op},
    /* dashboard/insights/identity/dogfood/lsp op-parity wave 4; read views are GET. */
    {"GET", "/v1/dashboard/all", NULL, RM_EXACT, "dashboard.all", 0, rh_dispatch_op},
    {"GET", "/v1/dashboard/audit", NULL, RM_EXACT, "dashboard.audit", 0, rh_dispatch_op},
    {"POST", "/v1/memory/receipt/forget", NULL, RM_EXACT, "memory.receipt_forget", 0,
     rh_dispatch_op},
    {"POST", "/v1/memory/health", NULL, RM_EXACT, "memory.health", 0, rh_dispatch_op},
    {"POST", "/v1/memory/receipt", NULL, RM_EXACT, "memory.receipt", 0, rh_dispatch_op},
    {"POST", "/v1/learning/task_cost", NULL, RM_EXACT, "learning.task_cost", 0, rh_dispatch_op},
    {"POST", "/v1/learning/application", NULL, RM_EXACT, "learning.application", 0, rh_dispatch_op},
    {"GET", "/v1/audit/verify", NULL, RM_EXACT, "audit.verify", 0, rh_dispatch_op},
    {"GET", "/v1/audit/captures", NULL, RM_EXACT, "audit.captures", 0, rh_dispatch_op},
    {"POST", "/v1/audit/replay", NULL, RM_EXACT, "audit.replay", 0, rh_dispatch_op},
    {"POST", "/v1/audit/checkpoint", NULL, RM_EXACT, "audit.checkpoint", 0, rh_dispatch_op},
    {"POST", "/v1/audit/seal", NULL, RM_EXACT, "audit.seal", 0, rh_dispatch_op},
    {"POST", "/v1/audit/snapshot", NULL, RM_EXACT, "audit.snapshot", 0, rh_dispatch_op},
    {"GET", "/v1/dashboard/delegations", NULL, RM_EXACT, "dashboard.delegations", 0,
     rh_dispatch_op},
    {"GET", "/v1/dashboard/logs", NULL, RM_EXACT, "dashboard.logs", 0, rh_dispatch_op},
    {"GET", "/v1/dashboard/memory_stats", NULL, RM_EXACT, "dashboard.memory_stats", 0,
     rh_dispatch_op},
    {"GET", "/v1/dashboard/metrics", NULL, RM_EXACT, "dashboard.metrics", 0, rh_dispatch_op},
    {"GET", "/v1/economizer/stats", NULL, RM_EXACT, "economizer.stats", 0, rh_dispatch_op},
    {"GET", "/v1/dashboard/onboard", NULL, RM_EXACT, "dashboard.onboard", 0, rh_dispatch_op},
    {"GET", "/v1/dashboard/plans", NULL, RM_EXACT, "dashboard.plans", 0, rh_dispatch_op},
    {"GET", "/v1/dashboard/traces", NULL, RM_EXACT, "dashboard.traces", 0, rh_dispatch_op},
    {"GET", "/v1/insights/overview", NULL, RM_EXACT, "insights.overview", 0, rh_dispatch_op},
    {"GET", "/v1/optimize/export", NULL, RM_EXACT, "optimize.export", 0, rh_dispatch_op},
    {"POST", "/v1/optimize/promote", NULL, RM_EXACT, "optimize.promote", 0, rh_dispatch_op},
    {"POST", "/v1/optimize/replay-record", NULL, RM_EXACT, "optimize.replay_record", 0,
     rh_dispatch_op},
    {"GET", "/v1/calibration/readiness", NULL, RM_EXACT, "calibration.readiness", 0,
     rh_dispatch_op},
    {"GET", "/v1/demotion/check", NULL, RM_EXACT, "demotion.check", 0, rh_dispatch_op},
    {"GET", "/v1/intelligence/ranker/export-view", NULL, RM_EXACT, "ranker.export_view", 0,
     rh_dispatch_op},
    {"POST", "/v1/intelligence/ranker/fit", NULL, RM_EXACT, "ranker.fit", 0, rh_dispatch_op},
    {"GET", "/v1/identity/show", NULL, RM_EXACT, "identity.show", 0, rh_dispatch_op},
    {"POST", "/v1/identity/diff", NULL, RM_EXACT, "identity.diff", 0, rh_dispatch_op},
    {"POST", "/v1/identity/snapshot", NULL, RM_EXACT, "identity.snapshot", 0, rh_dispatch_op},
    {"GET", "/v1/dogfood/report", NULL, RM_EXACT, "dogfood.report", 0, rh_dispatch_op},
    {"POST", "/v1/dogfood/review", NULL, RM_EXACT, "dogfood.review", 0, rh_dispatch_op},
    {"POST", "/v1/dogfood/tag", NULL, RM_EXACT, "dogfood.tag", 0, rh_dispatch_op},
    {"POST", "/v1/lsp/diagnostics_summary", NULL, RM_EXACT, "lsp.diagnostics_summary", 0,
     rh_dispatch_op},
    /* curator.* (queries) / graph.explain / trajectory.batch (op-parity wave 5).
     * Long-running kb.build/ingest/update, graph.sync_code, index.scan,
     * memory.benchmark and curator.synthesize are deliberately NOT inline-
     * dispatched here (they would stall the single-threaded /v1 listener) —
     * see docs/v1-op-parity-buildout.md; they belong on async /v1/runs. */
    {"POST", "/v1/curator/contradictions", NULL, RM_EXACT, "curator.contradictions", 0,
     rh_dispatch_op},
    {"POST", "/v1/curator/implements", NULL, RM_EXACT, "curator.implements", 0, rh_dispatch_op},
    {"POST", "/v1/curator/invalidated", NULL, RM_EXACT, "curator.invalidated", 0, rh_dispatch_op},
    {"POST", "/v1/curator/stages", NULL, RM_EXACT, "curator.stages", 0, rh_dispatch_op},
    {"POST", "/v1/graph/explain", NULL, RM_EXACT, "graph.explain", 0, rh_dispatch_op},
    {"POST", "/v1/code/audit", NULL, RM_EXACT, "code.audit", 0, rh_dispatch_op},
    {"POST", "/v1/audit/trace", NULL, RM_EXACT, "evidence.trace_retrieval_event", 0,
     rh_dispatch_op},
    {"POST", "/v1/audit/provenance", NULL, RM_EXACT, "evidence.provenance_retrieval_event", 0,
     rh_dispatch_op},
    {"POST", "/v1/audit/fidelity", NULL, RM_EXACT, "evidence.fidelity_retrieval_event", 0,
     rh_dispatch_op},
    {"POST", "/v1/css/signals", NULL, RM_EXACT, "css.signals", 0, rh_dispatch_op},
    {"POST", "/v1/trajectory/batch", NULL, RM_EXACT, "trajectory.batch", 0, rh_dispatch_op},

    /* work.* / wm.* / skill.* / session.* / toolset.* / mcp.* / trigger.* and
     * assorted singletons (op-parity wave 6). Reuses the existing plural family
     * prefixes (/v1/skills, /v1/sessions, /v1/workspaces, /v1/toolsets); these
     * exact paths do not collide with the suffixed {id} prefix routes.
     * rules.generate and eval.run are deliberately excluded (LLM/long-running —
     * see docs/v1-op-parity-buildout.md). */
    {"POST", "/v1/wm/context", NULL, RM_EXACT, "wm.context", 0, rh_dispatch_op},
    {"POST", "/v1/wm/get", NULL, RM_EXACT, "wm.get", 0, rh_dispatch_op},
    {"POST", "/v1/skills/autostub", NULL, RM_EXACT, "skill.autostub", 0, rh_dispatch_op},
    {"POST", "/v1/skills/eval", NULL, RM_EXACT, "skill.eval", 0, rh_dispatch_op},
    {"POST", "/v1/skills/eval-exec", NULL, RM_EXACT, "skill.eval_exec", CAP_TOOL_EXECUTE,
     rh_dispatch_op},
    {"POST", "/v1/skills/lifecycle", NULL, RM_EXACT, "skill.lifecycle", 0, rh_dispatch_op},
    {"POST", "/v1/skills/lint", NULL, RM_EXACT, "skill.lint", 0, rh_dispatch_op},
    {"POST", "/v1/skills/patch", NULL, RM_EXACT, "skill.patch", 0, rh_dispatch_op},
    {"POST", "/v1/skills/unpin", NULL, RM_EXACT, "skill.unpin", 0, rh_dispatch_op},
    {"POST", "/v1/sessions/create", NULL, RM_EXACT, "session.create", 0, rh_dispatch_op},
    {"POST", "/v1/sessions/record_transcript", NULL, RM_EXACT, "session.record_transcript", 0,
     rh_dispatch_op},
    {"POST", "/v1/sessions/close", NULL, RM_EXACT, "session.close", 0, rh_dispatch_op},
    {"POST", "/v1/sessions/get", NULL, RM_EXACT, "session.get", 0, rh_dispatch_op},
    {"POST", "/v1/sessions/list", NULL, RM_EXACT, "session.list", 0, rh_dispatch_op},
    {"POST", "/v1/sessions/brief", NULL, RM_EXACT, "session.brief", 0, rh_dispatch_op},
    {"GET", "/v1/sessions/presence", NULL, RM_EXACT, "session.presence", 0, rh_dispatch_op},
    {"POST", "/v1/toolsets/resolve", NULL, RM_EXACT, "toolset.resolve", 0, rh_dispatch_op},
    {"POST", "/v1/blast_radius/preview", NULL, RM_EXACT, "blast_radius.preview", 0, rh_dispatch_op},
    {"GET", "/v1/mcp/tools_list", NULL, RM_EXACT, "mcp.tools_list", 0, rh_dispatch_op},
    {"POST", "/v1/mcp/tools_wait", NULL, RM_EXACT, "mcp.tools_wait", 0, rh_dispatch_op},
    {"POST", "/v1/mcp/audit", NULL, RM_EXACT, "mcp.audit", 0, rh_dispatch_op},
    {"POST", "/v1/mcp/recheck", NULL, RM_EXACT, "mcp.recheck", 0, rh_dispatch_op},
    {"POST", "/v1/mcp/call", NULL, RM_EXACT, "mcp.call", 0, rh_dispatch_op},
    {"POST", "/v1/help", NULL, RM_EXACT, "help.get", 0, rh_dispatch_op},
    {"POST", "/v1/workspaces/context", NULL, RM_EXACT, "workspace.context", 0, rh_dispatch_op},
    {"POST", "/v1/worktree/gc", NULL, RM_EXACT, "worktree.gc", 0, rh_dispatch_op},
    {"POST", "/v1/aux/test", NULL, RM_EXACT, "aux.test", 0, rh_dispatch_op},
    {"GET", "/v1/eval/results", NULL, RM_EXACT, "eval.results", 0, rh_dispatch_op},
    /* Synthesised regression candidates: bounded DB + filesystem work with no
     * LLM step, so both the read and the write stay on the synchronous bridge. */
    {"GET", "/v1/eval/candidates", NULL, RM_EXACT, "eval.candidates", 0, rh_dispatch_op},
    {"POST", "/v1/eval/candidates", NULL, RM_EXACT, "eval.candidates-update", 0, rh_dispatch_op},
    /* Learning surfaces: advisory recall, measured credit, bounded drain. */
    {"POST", "/v1/learning/approaches", NULL, RM_EXACT, "learning.approaches", CAP_MEMORY_READ,
     rh_dispatch_op},
    {"GET", "/v1/learning/attribution", NULL, RM_EXACT, "learning.attribution", 0, rh_dispatch_op},
    {"POST", "/v1/learning/resolve", NULL, RM_EXACT, "learning.resolve", 0, rh_dispatch_op},
    {"POST", "/v1/learning/fate", NULL, RM_EXACT, "learning.fate", 0, rh_dispatch_op},
    /* Roundtable authoring pipelines. Every one of these is a DB-backed state
     * machine (rtp_* accessors in server_pipeline.c) that returns the next action
     * for the caller to take -- none of them runs a panel or any other LLM work
     * inline -- so they belong on the synchronous bridge, not the async lane. */
    {"GET", "/v1/pipeline/list", NULL, RM_EXACT, "pipeline.list", 0, rh_dispatch_op},
    {"POST", "/v1/pipeline/status", NULL, RM_EXACT, "pipeline.status", 0, rh_dispatch_op},
    {"POST", "/v1/pipeline/start", NULL, RM_EXACT, "pipeline.start", 0, rh_dispatch_op},
    {"POST", "/v1/pipeline/cancel", NULL, RM_EXACT, "pipeline.cancel", 0, rh_dispatch_op},
    {"POST", "/v1/pipeline/resume", NULL, RM_EXACT, "pipeline.resume", 0, rh_dispatch_op},
    {"POST", "/v1/pipeline/advance", NULL, RM_EXACT, "pipeline.advance", 0, rh_dispatch_op},
    {"POST", "/v1/pipeline/gate", NULL, RM_EXACT, "pipeline.gate", 0, rh_dispatch_op},
    {"GET", "/v1/trigger/list", NULL, RM_EXACT, "trigger.list", 0, rh_dispatch_op},
    {"POST", "/v1/trigger/status", NULL, RM_EXACT, "trigger.status", 0, rh_dispatch_op},
    {"POST", "/v1/trigger/fire", NULL, RM_EXACT, "trigger.fire", 0, rh_dispatch_op},
    {"POST", "/v1/trigger/cancel", NULL, RM_EXACT, "trigger.cancel", 0, rh_dispatch_op},
    {"POST", "/v1/init/run", NULL, RM_EXACT, "init.run", 0, rh_dispatch_op},
    {"POST", "/v1/launch/run", NULL, RM_EXACT, "launch.run", 0, rh_dispatch_op},
    {"GET", "/v1/server/info", NULL, RM_EXACT, "server.info", 0, rh_dispatch_op},
    {"GET", "/v1/server/health", NULL, RM_EXACT, "server.health", 0, rh_dispatch_op},
    {"GET", "/v1/workers", NULL, RM_EXACT, "workers", 0, rh_dispatch_op},

    /* Long-running / LLM methods, exposed async (rh_dispatch_op_async): each
     * returns a queued run handle; poll GET /v1/runs/{id}. They must NOT use the
     * inline rh_dispatch_op bridge — that would stall the single /v1 listener. */
    {"POST", "/v1/kb/build", NULL, RM_EXACT, "kb.build", 0, rh_dispatch_op_async},
    {"POST", "/v1/kb/ingest", NULL, RM_EXACT, "kb.ingest", 0, rh_dispatch_op_async},
    {"POST", "/v1/kb/update", NULL, RM_EXACT, "kb.update", 0, rh_dispatch_op_async},
    {"POST", "/v1/kb/docs/push", NULL, RM_EXACT, "kb.docs.push", 0, rh_dispatch_op_async},
    /* Both rebuild vectors and can run for minutes on a real corpus, so they take
     * the async lane like the rest: kb.reembed drops and recreates every derived
     * vector table, memory.embed re-embeds the memory corpus after it. */
    {"POST", "/v1/kb/reembed", NULL, RM_EXACT, "kb.reembed", 0, rh_dispatch_op_async},
    {"POST", "/v1/memory/embed", NULL, RM_EXACT, "memory.embed", 0, rh_dispatch_op_async},
    {"POST", "/v1/graph/sync_code", NULL, RM_EXACT, "graph.sync_code", 0, rh_dispatch_op_async},
    {"POST", "/v1/index/scan", NULL, RM_EXACT, "index.scan", 0, rh_dispatch_op_async},
    {"POST", "/v1/index/ingest", NULL, RM_EXACT, "index.ingest", 0, rh_dispatch_op_async},
    {"POST", "/v1/memory/benchmark", NULL, RM_EXACT, "memory.benchmark", 0, rh_dispatch_op_async},
    {"POST", "/v1/curator/synthesize", NULL, RM_EXACT, "curator.synthesize", 0,
     rh_dispatch_op_async},
    {"POST", "/v1/rules/generate", NULL, RM_EXACT, "rules.generate", 0, rh_dispatch_op_async},
    {"POST", "/v1/eval/run", NULL, RM_EXACT, "eval.run", 0, rh_dispatch_op_async},
    {"POST", "/v1/delegate/aggregate", NULL, RM_EXACT, "delegate.aggregate", 0,
     rh_dispatch_op_async},
    {"POST", "/v1/roundtable/review", NULL, RM_EXACT, "roundtable.review", 0, rh_dispatch_op_async},
    {"POST", "/v1/dev/sweep", NULL, RM_EXACT, "dev.sweep", 0, rh_dispatch_op_async},

    /* Compute / inference — consume model budget; map to the chat twin's cap. */
    {"POST", "/v1/chat/completions", NULL, RM_EXACT, "chat.send_stream", 0, rh_chat},
    {"POST", "/v1/completions", NULL, RM_EXACT, "chat.send_stream", 0, rh_completions},
    {"POST", "/v1/responses", NULL, RM_EXACT, "chat.send_stream", 0, rh_responses},
    {"POST", "/v1/embeddings", NULL, RM_EXACT, NULL, CAP_CHAT, rh_embeddings},
    /* Anthropic Messages API ingress (Claude Code). Buffered row handles
     * stream:false; the stream:true case is dispatched by handle_conn (this row
     * still drives the capability gate + conformance scan for it). */
    {"POST", "/v1/messages", NULL, RM_EXACT, "chat.send_stream", 0, rh_messages},
    {"POST", "/v1/messages/count_tokens", NULL, RM_EXACT, NULL, CAP_CHAT, rh_count_tokens},
    /* Shadow-traffic control (operator-only; CAP_SHADOW_ADMIN = full-trust). Arming
     * is runtime-only and never persists -- a reboot always boots disarmed. */
    {"POST", "/v1/shadow/enable", NULL, RM_EXACT, NULL, CAP_SHADOW_ADMIN, rh_shadow_enable},
    {"POST", "/v1/shadow/disable", NULL, RM_EXACT, NULL, CAP_SHADOW_ADMIN, rh_shadow_disable},
    {"POST", "/v1/shadow/subscribe", NULL, RM_EXACT, NULL, CAP_SHADOW_ADMIN, rh_shadow_subscribe},
    {"POST", "/v1/shadow/unsubscribe", NULL, RM_EXACT, NULL, CAP_SHADOW_ADMIN,
     rh_shadow_unsubscribe},
    /* Streaming chat over HTTP: dispatched by handle_conn; row exists for the
     * capability gate + conformance scan. */
    {"POST", "/v1/chat/stream", NULL, RM_EXACT, "chat.send_stream", 0, NULL},
    {"POST", "/v1/modules/user-source", NULL, RM_EXACT, "chat.send_stream", 0, NULL},
    /* Steering: stop the in-flight turn + queue a follow-up the server
     * auto-continues (streamed to the session's /events). */
    {"POST", "/v1/chat/graceful_cancel", NULL, RM_EXACT, "chat.graceful_cancel", 0,
     rh_chat_graceful_cancel},
    {"POST", "/v1/chat/interrupt", NULL, RM_EXACT, "chat.interrupt", 0, rh_dispatch_op},
    {"POST", "/v1/chat/control-reply", NULL, RM_EXACT, NULL, CAP_CHAT, rh_chat_control_reply},
    /* The browser's fixed-timer poll for the live turn (db1 webchat_live mirror),
     * replacing client-side SSE reconciliation. */
    {"POST", "/v1/chat/live", NULL, RM_EXACT, NULL, CAP_SESSION_READ, rh_chat_live},

    /* Server-hosted Claude PTY session (terminal forwarding). All consume model
     * budget (spawn/drive claude), so they map to the chat capability. The
     * /stream row carries no handler — handle_conn offloads it to an SSE worker.
     * The prefix rows precede nothing ambiguous: the one-segment <id> rule keeps
     * /input and /resize and bare DELETE distinct. */
    {"POST", "/v1/cli/session", NULL, RM_EXACT, NULL, CAP_CHAT, rh_cli_session_create},
    {"POST", "/v1/cli/session/", "/input", RM_PREFIX, NULL, CAP_CHAT, rh_cli_session_input},
    {"POST", "/v1/cli/session/", "/resize", RM_PREFIX, NULL, CAP_CHAT, rh_cli_session_resize},
    {"GET", "/v1/cli/session/", "/stream", RM_PREFIX, NULL, CAP_CHAT, NULL},
    {"DELETE", "/v1/cli/session/", NULL, RM_PREFIX, NULL, CAP_CHAT, rh_cli_session_delete},

    /* Runs: create (compute), cancel (compute), live events (read, streamed by
     * handle_conn), status (read). The /events and /stop rows precede the bare
     * /v1/runs/<id> row; the one-segment <id> rule keeps them unambiguous. */
    /* Autonomous development intake: submit a proposal for end-to-end execution
     * (CAP_DELEGATE — it spawns delegate work). The only way an autonomous run
     * begins; aimee never self-initiates. */
    {"POST", "/v1/dev/submit", NULL, RM_EXACT, NULL, CAP_DELEGATE, rh_dev_submit},
    /* CI webhook: HMAC-signed (own integrity), so it needs no capability bit — a
     * machine caller has no attested principal. */
    {"POST", "/v1/dev/ci-event", NULL, RM_EXACT, NULL, 0, rh_dev_ci_event},
    {"POST", "/v1/runs", NULL, RM_EXACT, NULL, CAP_CHAT, rh_runs_post},
    {"POST", "/v1/runs/", "/stop", RM_PREFIX, NULL, CAP_CHAT, rh_runs_stop},
    /* Registry-declared commands, including a plugin module's. RM_PREFIX so the
     * "<group>.<verb>" method rides in the path, matching what GET /v1/cli/manifest
     * advertises for these rows. */
    {"POST", "/v1/commands/", NULL, RM_PREFIX, NULL, CAP_CHAT, rh_command_invoke},
    {"GET", "/v1/runs/", "/events", RM_PREFIX, NULL, CAP_SESSION_READ, NULL},
    {"GET", "/v1/runs/", NULL, RM_PREFIX, NULL, CAP_SESSION_READ, rh_runs_get},

    /* Personas: read (session-read), create/edit/delete (session-admin config). */
    {"GET", "/v1/persona", NULL, RM_EXACT, NULL, CAP_SESSION_READ, rh_persona_current},
    {"GET", "/v1/personas", NULL, RM_EXACT, NULL, CAP_SESSION_READ, rh_personas_list},
    {"POST", "/v1/personas", NULL, RM_EXACT, NULL, CAP_SESSION_ADMIN, rh_personas_create},
    {"GET", "/v1/personas/", NULL, RM_PREFIX, NULL, CAP_SESSION_READ, rh_persona_show},
    {"PUT", "/v1/personas/", NULL, RM_PREFIX, NULL, CAP_SESSION_ADMIN, rh_persona_put},
    {"DELETE", "/v1/personas/", NULL, RM_PREFIX, NULL, CAP_SESSION_ADMIN, rh_persona_delete},

    /* Delegate role templates: read like personas, mutate as admin. */
    {"GET", "/v1/role_templates", NULL, RM_EXACT, NULL, CAP_SESSION_READ, rh_role_templates_list},
    {"GET", "/v1/role_templates/", NULL, RM_PREFIX, NULL, CAP_SESSION_READ, rh_role_template_show},
    {"PUT", "/v1/role_templates/", NULL, RM_PREFIX, NULL, CAP_SESSION_ADMIN, rh_role_template_put},
    {"DELETE", "/v1/role_templates/", NULL, RM_PREFIX, NULL, CAP_SESSION_ADMIN,
     rh_role_template_delete},

    /* Named roundtable presets: read like personas, mutate as admin. The exact
     * POST /v1/roundtables/active (set active preset) precedes the prefix routes
     * so it is not captured as a preset name. */
    {"GET", "/v1/roundtables", NULL, RM_EXACT, NULL, CAP_SESSION_READ, rh_roundtables_list},
    {"POST", "/v1/roundtables", NULL, RM_EXACT, NULL, CAP_SESSION_ADMIN, rh_roundtables_create},
    {"POST", "/v1/roundtables/active", NULL, RM_EXACT, NULL, CAP_SESSION_ADMIN,
     rh_roundtable_set_active},
    {"GET", "/v1/roundtables/", NULL, RM_PREFIX, NULL, CAP_SESSION_READ, rh_roundtable_show},
    {"PUT", "/v1/roundtables/", NULL, RM_PREFIX, NULL, CAP_SESSION_ADMIN, rh_roundtable_put},
    {"DELETE", "/v1/roundtables/", NULL, RM_PREFIX, NULL, CAP_SESSION_ADMIN, rh_roundtable_delete},

    /* Unified presence: list / attach / detach / persona / events are
     * session-scoped on the owner's own presence. */
    /* Workflow visual composer (W7): read+author the wfe_ definition model and
     * read work-item run-state. Reads (incl. validate, which never mutates) are
     * dashboard-read; save is session-admin (authoring write). */
    {"GET", "/v1/workflow/blocks", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_wf_blocks},
    {"PUT", "/v1/workflow/blocks/", NULL, RM_PREFIX, NULL, CAP_SESSION_ADMIN, rh_wf_block_put},
    {"DELETE", "/v1/workflow/blocks/", NULL, RM_PREFIX, NULL, CAP_SESSION_ADMIN,
     rh_wf_block_delete},
    {"GET", "/v1/workflow/defs", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_wf_list},
    {"GET", "/v1/workflow/triggers", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_wf_triggers},
    {"GET", "/v1/workflow/defs/", NULL, RM_PREFIX, NULL, CAP_DASHBOARD_READ, rh_wf_get},
    {"POST", "/v1/workflow/validate", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_wf_validate},
    {"POST", "/v1/workflow/save", NULL, RM_EXACT, NULL, CAP_SESSION_ADMIN, rh_wf_save},
    {"GET", "/v1/workflow/items", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_wf_items},
    /* Operator view of ALL items (not submitter-scoped) — exact row precedes the
     * /<id> prefix row so "all" isn't parsed as a work-item id. */
    {"GET", "/v1/workflow/items/all", NULL, RM_EXACT, NULL, CAP_WORKFLOW_ADMIN, rh_wf_items_all},
    /* Operator-only: approve/reject the human gate a run is parked at. The
     * suffix rows precede the bare /<id> row. */
    {"POST", "/v1/workflow/items/", "/gate", RM_PREFIX, NULL, CAP_WORKFLOW_ADMIN, rh_workflow_gate},
    /* Proposal read surfaces (ownership enforced in-handler, not by the route cap):
     * the timeline and the source markdown, owner-scoped in wf_api_*. */
    {"GET", "/v1/workflow/items/", "/events", RM_PREFIX, NULL, CAP_DASHBOARD_READ, rh_wf_events},
    {"GET", "/v1/workflow/items/", "/proposal", RM_PREFIX, NULL, CAP_DASHBOARD_READ,
     rh_wf_proposal},
    /* Lifecycle mutations. Route cap admits owners (CAP_DASHBOARD_READ); the
     * handler additionally allows operators (CAP_WORKFLOW_ADMIN) and 403s a
     * non-owner non-operator. Suffix rows precede the bare /<id> rows. */
    {"POST", "/v1/workflow/items/", "/pause", RM_PREFIX, NULL, CAP_DASHBOARD_READ,
     rh_wf_item_pause},
    {"POST", "/v1/workflow/items/", "/resume", RM_PREFIX, NULL, CAP_DASHBOARD_READ,
     rh_wf_item_resume},
    {"POST", "/v1/workflow/items/", "/stop", RM_PREFIX, NULL, CAP_DASHBOARD_READ, rh_wf_item_stop},
    {"GET", "/v1/workflow/items/", NULL, RM_PREFIX, NULL, CAP_DASHBOARD_READ, rh_wf_item},
    /* DELETE the bare /<id> — distinct from the GET row by verb; auto-stops an
     * active run then removes it. */
    {"DELETE", "/v1/workflow/items/", NULL, RM_PREFIX, NULL, CAP_DASHBOARD_READ, rh_wf_item_delete},
    /* Composer project-file browser (read-only, confined to the local checkout). */
    {"GET", "/v1/workflow/repo/tree", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_wf_repo_tree},
    {"GET", "/v1/workflow/repo/file", NULL, RM_EXACT, NULL, CAP_DASHBOARD_READ, rh_wf_repo_file},

    {"GET", "/v1/sessions", NULL, RM_EXACT, NULL, CAP_SESSION_READ, rh_sessions_list},
    {"POST", "/v1/sessions/", "/attach", RM_PREFIX, NULL, CAP_SESSION_READ, rh_session_attach},
    {"POST", "/v1/sessions/", "/detach", RM_PREFIX, NULL, CAP_SESSION_READ, rh_session_detach},
    {"GET", "/v1/sessions/", "/persona", RM_PREFIX, NULL, CAP_SESSION_READ, rh_session_persona_get},
    {"POST", "/v1/sessions/", "/persona", RM_PREFIX, NULL, CAP_SESSION_ADMIN,
     rh_session_persona_set},
    {"GET", "/v1/sessions/", "/events", RM_PREFIX, NULL, CAP_SESSION_READ, NULL},
    /* Per-session primary agent selection. NOTE: preserves the pre-registry
     * behavior of caps 0 at the route gate (the prior hand-written cap ladder
     * did not list /primary); tightening this is a follow-up for the
     * capability-matrix owner. */
    {"GET", "/v1/sessions/", "/primary", RM_PREFIX, NULL, 0, rh_session_primary_get},
    /* primary select/clear: match the NDJSON method cap (primary.* = CAP_SESSION_READ
     * in server_auth.c); previously hardcoded 0, leaving the route reachable by a
     * bearer with no capability at all. */
    {"POST", "/v1/sessions/", "/primary", RM_PREFIX, NULL, CAP_SESSION_READ,
     rh_session_primary_set},
    {"DELETE", "/v1/sessions/", "/primary", RM_PREFIX, NULL, CAP_SESSION_READ,
     rh_session_primary_clear},

    /* Workspace resource plane (workspace-resource-plane §1): instance-scoped
     * registry. list/get are index:read; register/remove are tool:execute
     * (write) — capability-gated but NOT in g_v1_write_ops, so a detached
     * client with a write bearer can register/remove over TCP. {id} is the
     * percent-encoded absolute workspace path. */
    {"GET", "/v1/workspaces", NULL, RM_EXACT, "workspace.list", 0, rh_dispatch_op},
    {"POST", "/v1/workspaces", NULL, RM_EXACT, "workspace.add", 0, rh_workspaces_register},
    {"POST", "/v1/workspace/clone", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_workspace_clone},
    {"POST", "/v1/workspace/git", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_workspace_git},
    /* The client of a REMOTE server ships its working-tree patch here, so the
     * mirror reconstructs the tree it actually has rather than a clean checkout
     * at head. The NDJSON method existed from the start but had no /v1 twin,
     * which made it reachable only over the local socket — i.e. never from the
     * remote clients the mirror tier exists for. */
    {"POST", "/v1/workspace/mirror-sync", NULL, RM_EXACT, "workspace.mirror-sync", 0,
     rh_dispatch_op},
    /* Local mechanical forge bridge for the Go-owned WFE. The handler additionally
     * requires a kernel-attested uid: principal, making this route UDS-only. */
    {"POST", "/v1/internal/forge/execute", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_internal_forge_execute},
    {"POST", "/v1/workspace/session-dir", NULL, RM_EXACT, NULL, CAP_INDEX_READ,
     rh_workspace_session_dir},
    {"GET", "/v1/workspace/projects", NULL, RM_EXACT, NULL, CAP_INDEX_READ, rh_workspace_projects},
    {"POST", "/v1/workspace/projects/delete", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_workspace_projects_delete},
    {"GET", "/v1/workspace/org-repos", NULL, RM_EXACT, NULL, CAP_INDEX_READ,
     rh_workspace_org_repos},
    {"POST", "/v1/workspace/clone-org", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_workspace_clone_org},
    {"POST", "/v1/workspace/editor", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_workspace_editor},
    {"GET", "/v1/git/credentials", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_git_credentials},
    {"POST", "/v1/git/credentials", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_git_credentials},
    {"DELETE", "/v1/git/credentials", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_git_credentials},
    {"POST", "/v1/git/sshkey", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_git_sshkey},
    {"DELETE", "/v1/git/sshkey", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_git_sshkey},
    {"POST", "/v1/git/oauth/github/start", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_git_oauth_github_start},
    {"POST", "/v1/git/oauth/github/poll", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_git_oauth_github_poll},
    {"GET", "/v1/git/oauth/github/config", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_git_oauth_github_config},
    {"POST", "/v1/git/oauth/github/config", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_git_oauth_github_config},
    {"POST", "/v1/git/oauth/github/web/start", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_git_oauth_github_web_start},
    {"POST", "/v1/git/oauth/github/web/callback", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_git_oauth_github_web_callback},
    {"POST", "/v1/git/oauth/device/start", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_git_oauth_device_start},
    {"POST", "/v1/git/oauth/device/poll", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_git_oauth_device_poll},
    {"GET", "/v1/git/oauth/device/config", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_git_oauth_device_config},
    {"POST", "/v1/git/oauth/device/config", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE,
     rh_git_oauth_device_config},
    {"GET", "/v1/clients", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_clients},
    {"POST", "/v1/clients", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_clients},
    {"POST", "/v1/clients/revoke", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_clients},
    {"POST", "/v1/deploy/apply", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_deploy_apply},
    {"GET", "/v1/deploy/status", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_deploy_status},
    {"GET", "/v1/server/forensics", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_server_forensics},
    {"GET", "/v1/workspaces/", NULL, RM_PREFIX, "workspace.get", 0, rh_workspace_get},
    {"DELETE", "/v1/workspaces/", NULL, RM_PREFIX, "workspace.remove", 0, rh_workspace_remove},

    /* Detached-runner reverse channel over /v1: the fs-authority client serving
     * a detached workspace polls/responds here. tool:execute (the caller is the
     * fs/exec authority); NOT local-only — a remote serving client drives them
     * over the authenticated TCP listener. */
    {"POST", "/v1/runner/poll", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_runner_poll},
    {"POST", "/v1/runner/respond", NULL, RM_EXACT, NULL, CAP_TOOL_EXECUTE, rh_runner_respond},

    {NULL, NULL, NULL, RM_EXACT, NULL, 0, NULL}};

/* Find the registry row for (method, path). On an RM_PREFIX match, the dynamic
 * <id> segment is copied into id_out[id_cap] (NUL-terminated, truncated to
 * fit). Returns NULL when no row matches. Pure: no sockets, no globals. */
static const http_route_t *route_match(const char *method, const char *path, char *id_out,
                                       size_t id_cap)
{
   if (id_out && id_cap)
      id_out[0] = '\0';
   for (int i = 0; g_v1_routes[i].verb; i++)
   {
      const http_route_t *e = &g_v1_routes[i];
      if (strcmp(method, e->verb) != 0)
         continue;
      if (e->kind == RM_EXACT)
      {
         if (strcmp(path, e->path) == 0)
            return e;
         continue;
      }
      size_t plen = strlen(e->path);
      if (strncmp(path, e->path, plen) != 0)
         continue;
      const char *rest = path + plen;
      const char *slash = strchr(rest, '/');
      const char *id_end;
      if (e->suffix)
      {
         if (!slash || strcmp(slash, e->suffix) != 0)
            continue;
         id_end = slash;
      }
      else
      {
         if (!rest[0] || slash)
            continue;
         id_end = rest + strlen(rest);
      }
      if (id_out && id_cap)
      {
         size_t idlen = (size_t)(id_end - rest);
         if (idlen >= id_cap)
            idlen = id_cap - 1;
         memcpy(id_out, rest, idlen);
         id_out[idlen] = '\0';
      }
      return e;
   }
   return NULL;
}

/* Backing implementation for server_http_route_caps (declared earlier). */
uint32_t v1_route_caps_lookup(const char *method, const char *path)
{
   if (!method || !path)
      return 0;
   const http_route_t *e = route_match(method, path, NULL, 0);
   if (!e)
      return 0;
   return e->op ? server_capability_for_method(e->op) : e->caps;
}

/* Data-plane mutating NDJSON method twins exposed as /v1 routes. At
 * remote_writes=off they are local-UDS-only; remote_writes=data/full exposes
 * them over TCP after capability checks. Keeping write-ness keyed on the op —
 * rather than a per-row struct field — avoids a missing-initializer churn across
 * every existing read row under -Wextra. Add a data-write route's op here when
 * you add the row. */
/* Data-plane writes. A route whose op is NOT here is invisible to the write-tier
 * gate, so a caller holding only the shared bearer reaches it with no grant.
 *
 * index.ingest was missing, and the asymmetry was visible from a plain client on a
 * clean install: POST /v1/memory/store -> 403 while POST /v1/index/ingest -> 200
 * for the same caller, with kb then queueing curator work for the new project.
 * Both the acceptance criteria and QUICKSTART call indexing a data-plane write
 * needing at least `data`, so the omission was an oversight rather than a
 * decision — the routes that ARE deliberately reachable without a tier live in
 * v1_route_tcp_exempt (the workspace resource plane), and this was not one.
 *
 * Consequence, and it matches the documented contract: a remote
 * `aimee workspace add` does registration (exempt) plus ingest, so the ingest half
 * now needs a `data` grant while registration keeps working with none. */
static const char *const g_v1_write_ops[] = {"memory.store",
                                             "memory.protected-intake",
                                             "memory.reject",
                                             "memory.restore",
                                             "index.ingest",
                                             "work.add",
                                             "work.claim",
                                             "work.complete",
                                             "work.fail",
                                             "wm.set",
                                             "attempt.record",
                                             "rules.delete",
                                             "facts.retract",
                                             "entities.merge",
                                             "entities.unmerge",
                                             "collab_rules.approve",
                                             "collab_rules.reject",
                                             "collab_rules.retire",
                                             "skill.create",
                                             "skill.edit",
                                             "skill.archive",
                                             "skill.pin",
                                             NULL};

/* Backing implementation for v1_route_is_local_only (declared earlier):
 * historical name; returns whether the route dispatches a data-write op in
 * g_v1_write_ops. */
int v1_route_is_local_only(const char *method, const char *path)
{
   if (!method || !path)
      return 0;
   const http_route_t *e = route_match(method, path, NULL, 0);
   if (e && e->handler == rh_module_console_admin)
      return 1;
   if (!e || !e->op)
      return 0;
   for (int i = 0; g_v1_write_ops[i]; i++)
      if (strcmp(e->op, g_v1_write_ops[i]) == 0)
         return 1;
   return 0;
}

/* Backing implementation for server_http_route (declared earlier). Streaming
 * routes carry handler == NULL and are dispatched by handle_conn before this is
 * reached, so an unhandled match here is a 404 like an unknown path. */
int v1_route_dispatch(const char *method, const char *path, const char *body, int body_len,
                      char *resp, int resp_cap)
{
   if (!method || !path || !resp || resp_cap <= 0)
      return err_json(resp, resp_cap, 400, "bad request");
   if ((strcmp(path, "/v1/workflow") == 0 || strncmp(path, "/v1/workflow/", 13) == 0) ||
       strcmp(path, "/v1/trigger/fire") == 0 || strcmp(path, "/v1/dev/submit") == 0)
   {
      if (!server_http_json_body_is_single_value(body, body_len))
         return err_json(resp, resp_cap, 400, "invalid JSON body");
      return workflow_control_request(method, path, server_http_identity_query(), body, body_len,
                                      server_http_identity_workflow_principal(),
                                      (g_rpc_conn_caps & CAP_WORKFLOW_ADMIN) != 0, resp, resp_cap);
   }
   char id[256];
   const http_route_t *e = route_match(method, path, id, sizeof(id));
   if (!e || !e->handler)
      return err_json(resp, resp_cap, 404, "not found");
   if (!server_http_json_body_is_single_value(body, body_len))
      return err_json(resp, resp_cap, 400, "invalid JSON body");
   route_req_t rq = {method, path, body, body_len, id, e->op};
   return e->handler(&rq, resp, resp_cap);
}
