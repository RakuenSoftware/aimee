/* test_server_http.c: unit tests for the aimee-server /v1 persona routes and
 * the per-session persona store (no socket I/O). */
#include "server_http.h"
#include "server/host_original_submission.h"
#include "agent_exec.h"
#include "server_session_control.h"
#include "primary_session_adapter.h"
#include "server/server_error_kind.h"
#include "server_http_authz.h"
#include "server_write_tier_db1.h"
#include "server_http_internal.h"
#include "server_http_identity.h"
#include "runtime_secret.h"
#include "request_context.h"
#include "presence.h"
#include "turn_registry.h"
#include "server_compute_impl.h"
#include "server_session_capture.h"
#include "http_content_encoding.h"
#include "server.h" /* CAP_* / CAPS_* bits, server_capability_for_method */
#include "kb_client_corpus.h"
#include "server/server_mgmt_endpoint.h"
#include "server/workflow_control_bus.h"
#include <aimee/audit/obs_bus.h>
#include "agent_config.h"
#include "config.h"
#include "command_registry.h"
#include "role_templates.h"
#include "delegate_permissions_stub.h"
#include "cJSON.h"
#include "db1_client/db1.h"
#include "db1_client/db1_module_api.h"
#include "openai_runs_store.h"
#include "platform_path.h"
#include "platform_test_util.h"
#include "util.h"
#include <netinet/in.h> /* INADDR_ANY / INADDR_LOOPBACK for the bind-policy test */
#include <assert.h>
#include <limits.h>
#include <pthread.h>
#include <pwd.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>

/* HTTP policy seam only. Private mint/constructor and callback activation are
 * tested in separate fixtures with explicit seams; this cannot mint a grant. */
static int fixture_native_service_admitted;
int server_native_runtime_forward_service_admitted(void)
{
   return fixture_native_service_admitted;
}

static int history_open_effects;

static int owned_action_route_probe, owned_action_route_calls;
int aimee_module_owned_user_action_v1(const char *headers, const char *body, size_t length,
                                      char **result, size_t *result_length, size_t *capacity)
{
   (void)headers;
   *result = NULL;
   *result_length = *capacity = 0;
   if (!owned_action_route_probe)
      return 0;
   assert(length == 2 && !memcmp(body, "{}", 2));
   assert(server_http_identity_principal()[0]);
   owned_action_route_calls++;
   *result = strdup("{\"status\":\"ok\",\"route\":\"owned-source-callback\"}");
   assert(*result);
   *result_length = strlen(*result);
   *capacity = *result_length + 1;
   return 1;
}
static void test_owned_user_source_route_reaches_installed_callback(void)
{
   int pair[2];
   assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
   const char *wire = "POST /v1/modules/user-source HTTP/1.1\r\nHost: localhost\r\n"
                      "Content-Type: application/json\r\nContent-Length: 2\r\n\r\n{}";
   assert(write(pair[1], wire, strlen(wire)) == (ssize_t)strlen(wire));
   owned_action_route_probe = 1;
   int history_before = history_open_effects;
   handle_conn_inline(pair[0], 0);
   owned_action_route_probe = 0;
   char response[2048];
   ssize_t size = read(pair[1], response, sizeof response - 1);
   assert(size > 0);
   response[size] = 0;
   assert(strstr(response, "200 OK") && strstr(response, "owned-source-callback"));
   assert(owned_action_route_calls == 1 && history_open_effects == history_before);
   close(pair[0]);
   close(pair[1]);
}

/* This is a route-only fixture, without a source/Vault/workspace owner. Never
 * invent delegated execution authority merely to satisfy the link. Actual
 * issuer success and refusal paths are covered by native-source-issuers and
 * the HMAC/TLS owner fixture, both using the same production issuer code. */

static char *kb_agent_surfaces_stub(void)
{
   return strdup("{\"cli_only\":[],\"mcp_only\":[\"kb_future\"]}");
}

extern int g_remote_writes;

int kb_client_mtls_management_jwks_fetch(void *ctx, char *out, size_t cap, size_t *len)
{
   (void)ctx;
   if (out && cap)
      out[0] = 0;
   if (len)
      *len = 0;
   return -1;
}

int kb_client_mtls_managed_metadata(char *server_id, size_t cap, long long *team_id)
{
   (void)server_id;
   (void)cap;
   (void)team_id;
   return 0;
}

int audit_worm_append(const char *role, const char *principal, const char *action,
                      const char *resource, const char *verdict, const char *detail)
{
   (void)role;
   (void)principal;
   (void)action;
   (void)resource;
   (void)verdict;
   (void)detail;
   return 0;
}

server_mgmt_checkpoint_result_t
server_mgmt_checkpoint_client_verify(const server_mgmt_endpoint_request_t *rq,
                                     const server_mgmt_token_claims_t *claims, uint64_t generation,
                                     const char *digest)
{
   (void)rq;
   (void)claims;
   (void)generation;
   (void)digest;
   return SERVER_MGMT_CHECKPOINT_UNAVAILABLE;
}

int server_mgmt_checkpoint_client_start(const server_http_management_config_t *config)
{
   (void)config;
   return 0;
}

void server_mgmt_checkpoint_client_stop(void)
{
}

/* The route-only fixture links server_dev_submit without the autonomy driver;
 * keep its shared intake cap at the production default. */
double wfe_autonomy_default_max_cost_usd(void)
{
   return 5.0;
}

int wfe_autonomy_killed(void)
{
   return 0;
}

/* Narrow response-writer seams not otherwise needed by this route-only unit. */
const char *ingress_preinject_turn_id(void)
{
   return "";
}
int anthropic_http_response_retry_after(void)
{
   return 0;
}
int server_conn_io_write_all(int fd, const void *buf, int n)
{
   const unsigned char *cursor = buf;
   int sent = 0;
   while (sent < n)
   {
      ssize_t rc = write(fd, cursor + sent, (size_t)(n - sent));
      if (rc <= 0)
         return -1;
      sent += (int)rc;
   }
   return 0;
}

/* Stub completion handler: proves the route dispatches to a registered handler
 * and passes the body through, without linking the real inference stack. */
static int stub_completion_handler(const char *body, char *resp, int cap)
{
   int has_msg = (body && strstr(body, "\"messages\"")) ? 1 : 0;
   snprintf(resp, (size_t)cap, "{\"object\":\"chat.completion\",\"stub\":true,\"saw_messages\":%s}",
            has_msg ? "true" : "false");
   return 200;
}

static char g_recall_session_id[80];
static int stub_recall_session_handler(const char *body, char *resp, int cap)
{
   (void)body;
   snprintf(g_recall_session_id, sizeof(g_recall_session_id), "%s", session_id());
   snprintf(resp, (size_t)cap, "{\"stub\":true}");
   return 200;
}
static int stub_native_primitive_handler(const char *body, char *resp, int cap)
{
   cJSON *request = cJSON_Parse(body);
   assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(request, "native_primitive")));
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "query")), "x") ==
          0);
   cJSON_Delete(request);
   snprintf(resp, (size_t)cap, "{\"stub\":true}");
   return 200;
}

/* Stub rules provider: returns a fixed heap JSON body (route frees it). */
static char *stub_rules_provider(void)
{
   return strdup("{\"epoch\":3,\"rules\":[{\"id\":\"r1\"}]}");
}

static char *stub_typed_not_found_provider(void)
{
   return strdup("{\"status\":\"error\",\"kind\":\"not_found\",\"http_status\":404}");
}

/* Stub models provider: appends two fixed agent names to /v1/models. */
static int stub_models_provider(char ids[][SERVER_HTTP_MODEL_ID_MAX], int max)
{
   if (max < 2)
      return 0;
   snprintf(ids[0], SERVER_HTTP_MODEL_ID_MAX, "claude");
   snprintf(ids[1], SERVER_HTTP_MODEL_ID_MAX, "gpt");
   return 2;
}

/* Stub readiness providers. These stand in for the real snapshot provider so
 * the route's own contract can be tested without a dependency closure:
 *   _failing  a sampled snapshot with one dependency down (503)
 *   _ok       everything sampled and healthy (200)
 *   _bogus    a misbehaving provider: writes nothing, returns a nonsense
 *             status. The route must fail closed rather than pass it through. */
static int stub_ready_failing(char *resp, int cap)
{
   snprintf(resp, (size_t)cap,
            "{\"ready\":false,\"status\":\"degraded\",\"service\":\"aimee-server\","
            "\"dependencies\":{\"db1\":\"ok\",\"kb\":\"fail\"}}");
   return 503;
}

static int stub_ready_ok(char *resp, int cap)
{
   snprintf(resp, (size_t)cap,
            "{\"ready\":true,\"status\":\"ok\",\"service\":\"aimee-server\","
            "\"dependencies\":{\"db1\":\"ok\",\"kb\":\"ok\"}}");
   return 200;
}

static int stub_ready_bogus(char *resp, int cap)
{
   (void)resp;
   (void)cap;
   return 0;
}

/* Providers whose status and body disagree. The route must not pass either
 * through: a provider samples, it does not get to define the contract. */
static int stub_ready_200_not_ready(char *resp, int cap)
{
   snprintf(resp, (size_t)cap, "{\"ready\":false,\"status\":\"degraded\",\"dependencies\":{}}");
   return 200;
}

static int stub_ready_503_ready(char *resp, int cap)
{
   snprintf(resp, (size_t)cap, "{\"ready\":true,\"status\":\"ok\",\"dependencies\":{}}");
   return 503;
}

static int stub_ready_odd_status(char *resp, int cap)
{
   snprintf(resp, (size_t)cap, "{\"ready\":true,\"status\":\"ok\",\"dependencies\":{}}");
   return 418;
}

/* Dispatch-backed first-class /v1 routes in server_http.o reference
 * server_dispatch() and server_active_ctx() (server.c / server_main.c, not
 * linked into this test). Stub them for linking. */
/* Last dispatch captured by the stub, so route→method tests can assert which
 * NDJSON method a first-class /v1 route actually dispatched, and that the body
 * survived the bridge. */
static _Thread_local char g_disp_method[96];
static _Thread_local char g_disp_body[24576];
static char g_agg_body[24576];
static atomic_int g_op_context_clean;
/* The socket handoff fixture exercises HTTP parsing and identity, without a
 * provider, egress broker or context-assembly service. */
int server_conn_io_read(int fd, void *buf, int n)
{
   return (int)read(fd, buf, (size_t)n);
}
int server_write_tier_verify_for_request(const char *token, size_t len, int64_t now,
                                         server_write_tier_outcome_t *outcome,
                                         server_identity_token_claims_t *claims)
{
   (void)token;
   (void)len;
   (void)now;
   (void)claims;
   *outcome = SERVER_WRITE_TIER_ABSENT;
   return SERVER_REMOTE_WRITES_OFF;
}
int server_write_tier_consume_for_request(const server_identity_token_claims_t *claims, int64_t now,
                                          server_write_tier_outcome_t *outcome)
{
   (void)claims;
   (void)now;
   *outcome = SERVER_WRITE_TIER_INVALID;
   return SERVER_REMOTE_WRITES_OFF;
}
const char *server_write_tier_outcome_str(server_write_tier_outcome_t outcome)
{
   (void)outcome;
   return "fixture_refused";
}
int server_tls_mtls_mode(void)
{
   return 0;
}
int delegate_egress_adapter_serve(int fd, int uds, const char *head, size_t len, const char *tag)
{
   (void)fd;
   (void)uds;
   (void)head;
   (void)len;
   (void)tag;
   assert(0);
   return -1;
}
void ingress_preinject_finish_sources(void)
{
}
void ingress_preinject_set_request_disabled(int disabled)
{
   (void)disabled;
}
void ingress_preinject_set_turn_id(const char *id)
{
   (void)id;
}
int ingress_preinject_mint_turn_id(char *out, size_t len)
{
   if (len)
      out[0] = '\0';
   return 0;
}
void anthropic_http_capture_request_headers(const char *headers)
{
   (void)headers;
}
int agent_http_post(const char *url, const char *auth, const char *body, char **response,
                    int timeout, const char *extra)
{
   (void)url;
   (void)auth;
   (void)body;
   (void)timeout;
   (void)extra;
   history_open_effects++;
   *response = NULL;
   return -1;
}
/* The HTTP surface fixture denies outbound network access for both byte and
 * text APIs. Sanitized builds retain the OSV gate's byte-oriented call path. */
int agent_http_post_bytes(const char *url, const char *auth, const void *body, size_t body_len,
                          char **response, int timeout, const char *extra)
{
   (void)body_len;
   return agent_http_post(url, auth, body, response, timeout, extra);
}
/* This surface fixture never opens a provider connection or acquires a send
 * guard. Actual guard/effect behavior is tested by test_http_send_guard.c. */
int agent_http_post_guarded_bytes(const char *url, const char *auth, const void *body,
                                  size_t body_len, char **response, int timeout, const char *extra,
                                  const agent_http_send_guard_t *guard)
{
   if (guard)
   {
      *response = NULL;
      return -1;
   }
   return agent_http_post_bytes(url, auth, body, body_len, response, timeout, extra);
}
static char g_stream_principal[128];
int handle_chat_send_stream(server_ctx_t *ctx, server_conn_t *conn, cJSON *request)
{
   history_open_effects++;
   (void)ctx;
   (void)request;
   snprintf(g_stream_principal, sizeof g_stream_principal, "%s", conn->vault_principal);
   assert(conn->attested_transport == ATTEST_UDS_PEERCRED);
   return 0;
}

static server_ctx_t g_test_server_ctx;
static int g_test_server_ctx_available = 1;

int server_dispatch(server_ctx_t *ctx, server_conn_t *conn, const char *msg, size_t msg_len)
{
   (void)ctx;
   /* Capture the dispatched method + body (msg is the NUL-terminated line the
    * loopback dispatch route built). */
   snprintf(g_disp_body, sizeof(g_disp_body), "%.*s", (int)msg_len, msg ? msg : "");
   if (strstr(g_disp_body, "\"method\":\"delegate.aggregate\""))
      snprintf(g_agg_body, sizeof(g_agg_body), "%s", g_disp_body);
   g_disp_method[0] = '\0';
   const char *p = strstr(g_disp_body, "\"method\":\"");
   if (p)
   {
      p += strlen("\"method\":\"");
      const char *q = strchr(p, '"');
      if (q && (size_t)(q - p) < sizeof(g_disp_method))
         snprintf(g_disp_method, sizeof(g_disp_method), "%.*s", (int)(q - p), p);
   }
   if (strcmp(g_disp_method, "test.poison_op_context") == 0)
   {
      run_cmd_set_cwd("/client-only/checkout");
      agent_set_request_session("stale-session");
      agent_set_request_codex_creds("stale-token", "stale-account");
      agent_set_request_vault_principal("stale-principal");
   }
   else if (strcmp(g_disp_method, "test.inspect_op_context") == 0)
   {
      agent_request_creds_t creds;
      agent_request_creds_snapshot(&creds);
      atomic_store(&g_op_context_clean,
                   run_cmd_get_cwd() == NULL && creds.session_id[0] == '\0' &&
                       creds.codex_token[0] == '\0' && creds.codex_account_id[0] == '\0' &&
                       !strcmp(creds.vault_principal, "webuser:fresh-op") &&
                       request_context_get() && !request_context_get()->caller_authorization[0] &&
                       !request_context_get()->request_budget_present &&
                       conn->attested_transport == ATTEST_WEBCHAT_TRUSTED &&
                       !strcmp(conn->vault_principal, "webuser:fresh-op"));
   }
   else if (!strcmp(g_disp_method, "test.inspect_owned_op_context"))
   {
      const request_context_t *owner = request_context_get();
      assert(owner && owner->capabilities == CAP_DELEGATE);
      assert(conn->capabilities == CAP_DELEGATE);
      assert(conn->attested_transport == ATTEST_WEBCHAT_TRUSTED);
      assert(!strcmp(conn->vault_principal, "webuser:op-owner"));
      assert(!strcmp(agent_get_request_vault_principal(), "webuser:op-owner"));
      assert(!strcmp(owner->caller_authorization, "test-only-op-owner-proof"));
      assert(owner->request_budget_present == 1);
      assert(!strcmp(owner->request_budget_limits, "{\"max_tokens\":1234}"));
   }
   else if (!strcmp(g_disp_method, "test.inspect_connection_op_context"))
   {
      const request_context_t *owner = request_context_get();
      assert(owner && !strcmp(owner->vault_principal, "cert:pipeline-owner"));
      assert(conn->attested_transport == ATTEST_MTLS_CLIENT);
      assert(!strcmp(conn->vault_principal, "cert:pipeline-owner"));
      assert(conn->capabilities == CAP_DELEGATE);
      assert(!owner->caller_authorization[0] && !owner->request_budget_present);
   }
   if (!strcmp(g_disp_method, "delegate.reply"))
   {
      cJSON *request = cJSON_Parse(g_disp_body);
      int rc = handle_delegate_reply(ctx, conn, request);
      cJSON_Delete(request);
      return rc;
   }
   /* Mimic a real method handler: write an NDJSON response to the loopback fd
    * the first-class /v1 route handed us, so the capture path is exercised end to
    * end. */
   const char *r = strstr(g_disp_body, "\"test_http_status\":true")
                       ? "{\"status\":\"error\",\"kind\":\"invalid_argument\","
                         "\"http_status\":400}\n"
                       : "{\"status\":\"ok\",\"result\":42}\n";
   ssize_t w = write(conn->fd, r, strlen(r));
   (void)w;
   return 0;
}
server_ctx_t *server_active_ctx(void)
{
   return g_test_server_ctx_available ? &g_test_server_ctx : NULL;
}

/* DB-boundary surrogate: deliberately independent of connection RAM. Actual
 * PostgreSQL tests cover transactions, row ownership and restart persistence. */
static char primary_rows[2][64];
static int primary_store_unavailable;
static int primary_store_fixture;
static int cancel_store_calls, cancel_store_status;
static int attach_store_fixture, attach_store_calls, attach_store_creates;
static char attach_store_actor[160], attach_store_owner[160];
/* A pre-upgrade browser row: present, but stored with an empty principal. */
static int attach_store_legacy;
static ouro_module_call_result_t attach_store_reply(const uint8_t *wire, uint32_t request_len,
                                                    void *body, uint32_t cap, uint32_t *length)
{
   uint32_t op = aimee_db1_get_u32(wire), count = aimee_db1_get_u32(wire + 4), at = 8;
   char fields[3][160] = {{0}};
   assert(count <= 3);
   for (uint32_t i = 0; i < count; i++)
   {
      assert(at + 4 <= request_len);
      uint32_t n = aimee_db1_get_u32(wire + at);
      at += 4;
      assert(n < sizeof fields[i] && at + n <= request_len);
      memcpy(fields[i], wire + at, n);
      at += n;
   }
   attach_store_calls++;
   if (attach_store_fixture == 2)
      return OURO_MODULE_CALL_TRANSPORT;
   uint32_t status = AIMEE_DB1_STATUS_OK, values = 0;
   if (op == AIMEE_DB1_OP_SERVER_SESSION_CREATE)
   {
      assert(count == 3 && !strcmp(fields[1], "webchat") && !strcmp(fields[2], attach_store_actor));
      attach_store_creates++;
      assert(!attach_store_owner[0]); /* CREATE never rewrites an owner. */
      snprintf(attach_store_owner, sizeof attach_store_owner, "%s",
               attach_store_fixture == 3 ? "webuser:foreign" : attach_store_actor);
      attach_store_legacy = 0;
      if (attach_store_fixture == 4)
         status = AIMEE_DB1_STATUS_INVALID; /* Same-actor concurrent INSERT. */
      if (attach_store_fixture == 5)
         return OURO_MODULE_CALL_TRANSPORT; /* CREATE committed, ACK lost. */
   }
   else
   {
      assert(op == AIMEE_DB1_OP_SERVER_SESSION_GET && count == 1);
      if (attach_store_fixture == 6 && attach_store_owner[0])
         return OURO_MODULE_CALL_TRANSPORT;
      if (!attach_store_owner[0] && !attach_store_legacy)
         status = AIMEE_DB1_STATUS_MISSING;
      else
         values = 10;
   }
   const char *cells[] = {fields[0], "webchat", attach_store_owner, "", "", "", "", "", "", ""};
   uint8_t *out = body;
   assert(cap >= 8);
   aimee_db1_put_u32(out, status);
   aimee_db1_put_u32(out + 4, values);
   *length = 8;
   for (uint32_t i = 0; i < values; i++)
   {
      uint32_t n = (uint32_t)strlen(cells[i]);
      assert(*length + 4 + n <= cap);
      aimee_db1_put_u32(out + *length, n);
      memcpy(out + *length + 4, cells[i], n);
      *length += 4 + n;
   }
   return OURO_MODULE_CALL_OK;
}

static int primary_fixture_get(const char *actor, const char *sid, char *out, size_t cap)
{
   if (out && cap)
      out[0] = 0;
   if (primary_store_unavailable || strcmp(actor, "webuser:primary-owner") || !cap)
      return -1;
   int i = !strcmp(sid, "psess-A") ? 0 : !strcmp(sid, "psess-B") ? 1 : -1;
   if (i < 0 && strcmp(sid, "psess-none"))
      return -1;
   const char *value = i < 0 ? "" : primary_rows[i];
   if (strlen(value) >= cap)
      return -1;
   snprintf(out, cap, "%s", value);
   return 0;
}
static int primary_fixture_set(const char *actor, const char *sid, const char *agent)
{
   if (primary_store_unavailable || strcmp(actor, "webuser:primary-owner"))
      return -1;
   int i = !strcmp(sid, "psess-A") ? 0 : !strcmp(sid, "psess-B") ? 1 : -1;
   if (i < 0 || strlen(agent) >= sizeof primary_rows[i])
      return -1;
   snprintf(primary_rows[i], sizeof primary_rows[i], "%s", agent);
   return 0;
}

static void submit_and_wait_op_owned(const char *method, const server_conn_t *conn)
{
   char response[8192];
   if (!conn && !request_context_get())
   {
      request_context_t fresh = {0};
      fresh.vault_transport = ATTEST_WEBCHAT_TRUSTED;
      fresh.capabilities = CAPS_ALL;
      snprintf(fresh.vault_principal, sizeof fresh.vault_principal, "webuser:fresh-op");
      request_context_set(&fresh);
   }
   int rc = conn ? server_http_submit_op_run_owned(method, "{}", conn, response, sizeof(response))
                 : server_http_submit_op_run(method, "{}", CAPS_ALL, response, sizeof(response));
   assert(rc == 200);
   /* The submitting HTTP request can end before its queued worker starts. */
   request_context_clear();
   server_http_identity_clear();
   cJSON *queued = cJSON_Parse(response);
   assert(queued);
   const char *run_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(queued, "id"));
   assert(run_id && run_id[0]);
   char saved_id[128];
   snprintf(saved_id, sizeof(saved_id), "%s", run_id);
   cJSON_Delete(queued);
   openai_run_status_t status = OPENAI_RUN_QUEUED;
   for (int i = 0; i < 100; i++)
   {
      assert(openai_runs_store_status(saved_id, &status));
      if (openai_run_status_terminal(status))
         break;
      usleep(10000);
   }
   assert(status == OPENAI_RUN_COMPLETED);
}

static void submit_and_wait_op(const char *method)
{
   submit_and_wait_op_owned(method, NULL);
}

/* The HTTP fixture replaces only the import owner. The primary adapter fixture
 * links the real implementation; this seam asserts route ordering and custody. */
static int history_open_fixture, history_open_calls, history_open_pages, history_open_gets;
static int history_open_peer = -1;
int primary_session_history_open(const char *session, const char *actor)
{
   assert(history_open_fixture && !strcmp(session, "legacy") && !strcmp(actor, "webuser:alice"));
   assert(!strcmp(agent_get_request_vault_principal(), actor));
   char byte;
   errno = 0;
   assert(recv(history_open_peer, &byte, 1, MSG_PEEK | MSG_DONTWAIT) == -1 &&
          (errno == EAGAIN || errno == EWOULDBLOCK)); /* No successful SSE headers yet. */
   history_open_calls++;
   return history_open_fixture == 3 ? -1 : 0;
}
static ouro_module_call_result_t history_open_store_reply(uint32_t op, const uint8_t *wire,
                                                          uint32_t request_len, void *body,
                                                          uint32_t capacity, uint32_t *length)
{
   uint32_t count = aimee_db1_get_u32(wire + 4), at = 8;
   char fields[4][128] = {{0}};
   assert(count <= 4);
   for (uint32_t i = 0; i < count; i++)
   {
      assert(at + 4 <= request_len);
      uint32_t size = aimee_db1_get_u32(wire + at);
      at += 4;
      assert(size < sizeof fields[i] && at + size <= request_len);
      memcpy(fields[i], wire + at, size);
      at += size;
   }
   if (op == AIMEE_DB1_OP_SERVER_SESSION_GET && ++history_open_gets == 1 &&
       history_open_fixture == 4)
      return OURO_MODULE_CALL_DEADLINE_EXCEEDED;
   const char *values[10] = {
       "legacy", "primary", history_open_fixture == 2 ? "webuser:other" : "webuser:alice",
       "",       "",        "",
       "",       "",        "",
       ""};
   uint32_t size = 10;
   assert(!strcmp(fields[0], "legacy"));
   if (op == AIMEE_DB1_OP_SESSION_IR_PAGE)
   {
      assert(count == 4 && history_open_calls == 1 && !strcmp(fields[3], "webuser:alice"));
      if (history_open_pages++)
         return OURO_MODULE_CALL_TRANSPORT;
      values[0] =
          "[{\"version\":1,\"session_id\":\"legacy\",\"sequence\":\"1\",\"event_id\":\"import-"
          "base\","
          "\"turn_id\":\"import\",\"actor\":\"webuser:alice\",\"event\":{\"kind\":\"history\","
          "\"payloa"
          "d\":{\"scope\":\"primary\",\"phase\":\"import_report\",\"import_report\":{\"version\":1,"
          "\""
          "source_format\":\"unknown\",\"outcome\":\"refused\",\"source_sha256\":\"aaaaaaaaaaaaaa"
          "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\",\"source_session\":\"legacy"
          "\",\"source_agent\":\"\",\"source_provider\":\"\",\"source_messages\":0,\"imported_messa"
          "ges\":0,\"removed_thinking_bindings\":0,\"tool_structure\":\"unrecoverable\",\"archi"
          "ve_chunks\":0}}}}]";
      size = 1;
   }
   else
      assert(op == AIMEE_DB1_OP_SERVER_SESSION_GET && count == 1);
   uint8_t *response = body;
   assert(capacity >= 8);
   aimee_db1_put_u32(response, AIMEE_DB1_STATUS_OK);
   aimee_db1_put_u32(response + 4, size);
   *length = 8;
   for (uint32_t i = 0; i < size; i++)
   {
      uint32_t bytes = (uint32_t)strlen(values[i]);
      assert(*length + 4 + bytes <= capacity);
      aimee_db1_put_u32(response + *length, bytes);
      memcpy(response + *length + 4, values[i], bytes);
      *length += 4 + bytes;
   }
   return OURO_MODULE_CALL_OK;
}

/* The bus is not started in a unit test, so the module surface is stubbed to
 * report exactly that. obs_bus_module_call must still resolve for the link even
 * though an unattached module is answered before it is reached. */
int obs_bus_module_available(uint32_t event_kind)
{
   return (primary_store_fixture || history_open_fixture || attach_store_fixture) &&
          event_kind == AIMEE_DB1_EVENT_SESSIONS;
}

ouro_module_call_result_t
obs_bus_module_call(uint32_t event_kind, uint32_t stage_id, uint64_t trace_id, uint64_t deadline_ns,
                    const void *request_body, uint32_t request_len, void *response_body,
                    uint32_t response_capacity, uint32_t *response_len,
                    ouro_module_cancelled_fn cancelled, void *cancel_context)
{
   if (attach_store_fixture && event_kind == AIMEE_DB1_EVENT_SESSIONS && request_len >= 8 &&
       aimee_db1_get_u32(request_body) == AIMEE_DB1_OP_SESSION_IR_CANCEL)
   {
      const uint8_t *wire = request_body;
      assert(aimee_db1_get_u32(wire + 4) == 3);
      uint32_t at = 8;
      const char *expected[] = {"webuser:alice", "cancel-session", "cancel-turn"};
      for (int i = 0; i < 3; i++)
      {
         uint32_t n = aimee_db1_get_u32(wire + at);
         at += 4;
         assert(n == strlen(expected[i]) && !memcmp(wire + at, expected[i], n));
         at += n;
      }
      assert(at == request_len);
      turn_entry_t *active = turn_registry_find("cancel-session");
      assert(!active || !turn_entry_cancelled(active)); /* Commit before signalling. */
      cancel_store_calls++;
      if (cancel_store_status < 0)
         return OURO_MODULE_CALL_TRANSPORT;
      uint8_t *out = response_body;
      aimee_db1_put_u32(out, cancel_store_status ? AIMEE_DB1_STATUS_INVALID : AIMEE_DB1_STATUS_OK);
      aimee_db1_put_u32(out + 4, cancel_store_status == 1 ? 0 : 1);
      *response_len = 8;
      if (cancel_store_status != 1)
      {
         const char *cell = cancel_store_status == 2 ? "native-active" : "71";
         size_t n = strlen(cell);
         assert(response_capacity >= 12 + n);
         aimee_db1_put_u32(out + 8, (uint32_t)n);
         memcpy(out + 12, cell, n);
         *response_len = 12 + n;
      }
      return OURO_MODULE_CALL_OK;
   }
   if (attach_store_fixture && event_kind == AIMEE_DB1_EVENT_SESSIONS && request_len >= 8)
      return attach_store_reply(request_body, request_len, response_body, response_capacity,
                                response_len);
   if (history_open_fixture && event_kind == AIMEE_DB1_EVENT_SESSIONS && request_len >= 8)
      return history_open_store_reply(aimee_db1_get_u32(request_body), request_body, request_len,
                                      response_body, response_capacity, response_len);
   if (primary_store_fixture && event_kind == AIMEE_DB1_EVENT_SESSIONS && request_len >= 8)
   {
      const uint8_t *wire = request_body;
      uint32_t op = aimee_db1_get_u32(wire), count = aimee_db1_get_u32(wire + 4), at = 8;
      if ((op != AIMEE_DB1_OP_SERVER_SESSION_PRIMARY_GET &&
           op != AIMEE_DB1_OP_SERVER_SESSION_PRIMARY_SET) ||
          count > 3)
         return OURO_MODULE_CALL_TRANSPORT;
      char fields[3][128] = {{0}};
      for (uint32_t i = 0; i < count; ++i)
      {
         assert(at + 4 <= request_len);
         uint32_t n = aimee_db1_get_u32(wire + at);
         at += 4;
         assert(n < sizeof fields[i] && at + n <= request_len);
         memcpy(fields[i], wire + at, n);
         at += n;
      }
      char selected[64] = "";
      int rc = op == AIMEE_DB1_OP_SERVER_SESSION_PRIMARY_GET
                   ? primary_fixture_get(fields[0], fields[1], selected, sizeof selected)
                   : primary_fixture_set(fields[0], fields[1], fields[2]);
      uint8_t *response = response_body;
      uint32_t values = rc == 0 && op == AIMEE_DB1_OP_SERVER_SESSION_PRIMARY_GET ? 1 : 0;
      assert(response_capacity >= (values ? 12 + strlen(selected) : 8));
      aimee_db1_put_u32(response, rc == 0 ? AIMEE_DB1_STATUS_OK : AIMEE_DB1_STATUS_INVALID);
      aimee_db1_put_u32(response + 4, values);
      *response_len = 8;
      if (values)
      {
         aimee_db1_put_u32(response + 8, (uint32_t)strlen(selected));
         memcpy(response + 12, selected, strlen(selected));
         *response_len = 12 + (uint32_t)strlen(selected);
      }
      return OURO_MODULE_CALL_OK;
   }
   (void)stage_id;
   (void)trace_id;
   (void)deadline_ns;
   (void)cancelled;
   (void)cancel_context;
   return OURO_MODULE_CALL_TRANSPORT;
}

/* The private workflow proxy is gone: the control plane is reached over the
 * event bus. Its round-trip test went with the transport it exercised -- the
 * request shaping it covered is now tested in Go against the same mux
 * (server-go/modules/workflows/control_test.go).
 *
 * What is still C's to answer is the unattached case. A control call with no
 * module serving the stage must say so, not hang or claim success. */
static void test_browser_attach_admits_exact_durable_owner(void)
{
   char response[1024];
   request_context_t owner = {.vault_transport = ATTEST_WEBCHAT_TRUSTED};
   snprintf(owner.vault_principal, sizeof owner.vault_principal, "webuser:alice");
   for (int mode = 1; mode <= 6; mode++)
   {
      presence_init();
      attach_store_fixture = mode;
      attach_store_calls = attach_store_creates = 0;
      attach_store_owner[0] = 0;
      snprintf(attach_store_actor, sizeof attach_store_actor, "%s", owner.vault_principal);
      request_context_set(&owner);
      int status = route_session_attach("browser-admission", "{\"surface\":\"webchat\"}", response,
                                        sizeof response);
      int admitted = mode == 1 || mode == 4 || mode == 5;
      assert(status == (admitted ? 200 : mode == 3 ? 403 : 503));
      assert(presence_attachment_count("browser-admission") == admitted);
      assert(!admitted || !strcmp(attach_store_owner, owner.vault_principal));
      if (admitted)
      {
         assert(attach_store_creates == 1);
         assert(route_session_attach("browser-admission", "{\"surface\":\"webchat\"}", response,
                                     sizeof response) == 200);
         assert(attach_store_creates == 1); /* Exact retry reads the existing owner. */
      }
      presence_shutdown();
   }
   /* A tab created before sessions carried an owner exists with an empty
    * principal. It used to be refused as an owner mismatch forever, which left
    * every pre-upgrade browser tab unable to pick an agent or start a turn; the
    * attested browser actor now claims it, exactly once. */
   presence_init();
   attach_store_fixture = 1;
   attach_store_calls = attach_store_creates = 0;
   attach_store_owner[0] = 0;
   attach_store_legacy = 1;
   assert(route_session_attach("legacy-admission", "{\"surface\":\"webchat\"}", response,
                               sizeof response) == 200);
   assert(attach_store_creates == 1 && !attach_store_legacy);
   assert(!strcmp(attach_store_owner, owner.vault_principal));
   assert(presence_attachment_count("legacy-admission") == 1);
   presence_shutdown();
   presence_init();
   attach_store_fixture = 1;
   attach_store_calls = attach_store_creates = 0;
   snprintf(attach_store_owner, sizeof attach_store_owner, "webuser:foreign");
   assert(route_session_attach("foreign-admission", "{\"surface\":\"webchat\"}", response,
                               sizeof response) == 403);
   assert(!attach_store_creates && !presence_attachment_count("foreign-admission"));
   attach_store_owner[0] = 0;
   int before = attach_store_calls;
   assert(route_session_attach("spoofed-admission",
                               "{\"surface\":\"webchat\",\"owner\":\"webuser:foreign\"}", response,
                               sizeof response) == 403);
   assert(attach_store_calls == before && !presence_attachment_count("spoofed-admission"));
   request_context_t empty_owner = {.vault_transport = ATTEST_WEBCHAT_TRUSTED};
   request_context_set(&empty_owner);
   assert(route_session_attach("missing-owner", "{\"surface\":\"webchat\"}", response,
                               sizeof response) == 400);
   assert(attach_store_calls == before && !presence_attachment_count("missing-owner"));
   request_context_set(&owner);
   char long_session[PRESENCE_SESSION_ID_MAX + 1];
   memset(long_session, 's', sizeof long_session - 1);
   long_session[sizeof long_session - 1] = 0;
   assert(route_session_attach(long_session, "{\"surface\":\"webchat\"}", response,
                               sizeof response) == 400);
   assert(attach_store_calls == before);
   /* The complete host principal remains usable on an idempotent reattach. */
   memcpy(owner.vault_principal, "webuser:", 8);
   memset(owner.vault_principal + 8, 'a', sizeof owner.vault_principal - 9);
   owner.vault_principal[sizeof owner.vault_principal - 1] = 0;
   snprintf(attach_store_actor, sizeof attach_store_actor, "%s", owner.vault_principal);
   request_context_set(&owner);
   assert(route_session_attach("long-owner", "{\"surface\":\"webchat\"}", response,
                               sizeof response) == 200);
   assert(route_session_attach("long-owner", "{\"surface\":\"webchat\"}", response,
                               sizeof response) == 200);
   assert(!strcmp(attach_store_owner, owner.vault_principal));
   attach_store_fixture = 0;
   request_context_clear();
   before = attach_store_calls;
   assert(route_session_attach("ordinary-no-store", "{\"surface\":\"tui\",\"owner\":\"local\"}",
                               response, sizeof response) == 200);
   assert(presence_attachment_count("ordinary-no-store") == 1 && attach_store_calls == before);
   presence_shutdown();
   presence_init();
}

static void test_workflow_control_reports_an_unattached_module(void)
{
   char response[256];
   const char *body = "{\"proposal_md\":\"test\",\"repo\":\"/route-fixture-unowned\","
                      "\"execution_scope\":\"caller-cannot-supply-authority\"}";
   int status = workflow_control_request("POST", "/v1/dev/submit", "source=release-test", body,
                                         (int)strlen(body), "webuser:release-test", 1, response,
                                         sizeof(response));
   assert(status == 503);
   assert(strstr(response, "not attached to the event bus") != NULL);
}

/* `aimee roles show` has to answer the question a log line was answering: what
 * did this role actually come to?
 *
 * A permission nothing enforces and a tool the set withholds are both invisible
 * in the frontmatter an operator wrote, and both change what the delegate can
 * do. The route carries them structurally so the CLI can print them and the
 * Personas tab can render them.
 *
 * WHAT the resolved set is belongs to the delegates module and is proved there.
 * What is proved HERE is that the route asks and reports faithfully, including
 * the case where resolution fails: a role that holds nothing is not the same as
 * a role that grants nothing, and the response says which. */
static void test_role_template_show_reports_what_the_role_came_to(void)
{
   delegate_permissions_stub_install();
   assert(role_template_write("gatekeeper",
                              "---\npermissions:\n  - tools\n  - name: deploy\n"
                              "    enforced_at: deploy-gate\n---\n\nYou gate deploys.\n") == 0);

   /* The route writes the JSON body and returns the status; the envelope is the
      caller's job. */
   char resp[8192];
   assert(route_role_template_show("gatekeeper", resp, (int)sizeof(resp)) == 200);
   cJSON *o = cJSON_Parse(resp);
   assert(o != NULL);

   cJSON *perms = cJSON_GetObjectItemCaseSensitive(o, "permissions");
   assert(cJSON_IsObject(perms));
   assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(perms, "resolved")));

   /* Held, with the point each is bound to. */
   cJSON *held = cJSON_GetObjectItemCaseSensitive(perms, "held");
   assert(cJSON_GetArraySize(held) == 2);
   int saw_deploy_gate = 0;
   cJSON *g = NULL;
   cJSON_ArrayForEach(g, held)
   {
      const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(g, "name"));
      const char *at = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(g, "enforced_at"));
      if (name && strcmp(name, "deploy") == 0 && at && strcmp(at, "deploy-gate") == 0)
         saw_deploy_gate = 1;
   }
   assert(saw_deploy_gate);

   /* This role holds no shell and no repo_write, so those tools are withheld
      whatever toolset it runs with -- the thing an operator cannot see. */
   cJSON *denied = cJSON_GetObjectItemCaseSensitive(perms, "denied_tools");
   assert(cJSON_GetArraySize(denied) > 0);
   int saw_bash = 0, saw_write = 0;
   cJSON *d = NULL;
   cJSON_ArrayForEach(d, denied)
   {
      const char *tool = cJSON_GetStringValue(d);
      saw_bash |= (tool && strcmp(tool, "bash") == 0);
      saw_write |= (tool && strcmp(tool, "write_file") == 0);
   }
   assert(saw_bash && saw_write);

   cJSON_Delete(o);
   (void)role_template_delete("gatekeeper");
   printf("  PASS: test_role_template_show_reports_what_the_role_came_to\n");
}

/* TLS seams the identity capture reaches through. This suite drives capture
 * with fd = -1 on a TCP-shaped request, so no connection is ever TLS and these
 * only need to answer "not TLS" -- linking the real TLS stack here would pull in
 * the whole connection layer to test header parsing. */
#include "server_conn_io.h"
#include "server_tls.h"
#include "support/config_test_setters.h"

int server_conn_io_has_ssl(int fd)
{
   (void)fd;
   return 0;
}

SSL *server_conn_io_get_ssl(int fd)
{
   (void)fd;
   return NULL;
}

int server_tls_peer_identity(SSL *ssl, char *cn_out, size_t cn_len, char *serial_out,
                             size_t serial_len)
{
   (void)ssl;
   if (cn_out && cn_len)
      cn_out[0] = 0;
   if (serial_out && serial_len)
      serial_out[0] = 0;
   return 0;
}

/* This route-gate harness does not run the PKI service. Refuse mutations. */
int server_revoke_client_certificate(const char *serial)
{
   (void)serial;
   return -1;
}

int server_tls_peer_cert(SSL *ssl, server_tls_peer_cert_t *out)
{
   (void)ssl;
   if (out)
      memset(out, 0, sizeof(*out));
   return 0;
}

int server_tls_local_cert(SSL *ssl, server_tls_peer_cert_t *out)
{
   (void)ssl;
   if (out)
      memset(out, 0, sizeof(*out));
   return 0;
}

static int slow_stream_handler(const char *body, server_http_sse_event_emit emit, void *ctx)
{
   (void)body;
   struct timespec ts;
   ts.tv_sec = 17;
   ts.tv_nsec = 0;
   nanosleep(&ts, NULL);
   emit(ctx, "done", "{}");
   return 0;
}

static void test_sse_keepalive_slow_generation(void)
{
   int fds[2];
   if (pipe(fds) != 0)
      return;
   server_http_sse_live_run(fds[1], "{}", slow_stream_handler);
   close(fds[1]);
   char buf[8192];
   ssize_t n = read(fds[0], buf, 8191);
   if (n < 1)
      n = 0;
   buf[n] = 0;
   close(fds[0]);
   assert(n != 0);
   assert(strstr(buf, "keep-alive") != NULL);
}

static void test_json_number_serialization_is_exact(void)
{
   const char *cases[] = {"9007199254740991", "9007199254740992", "9007199254740993"};
   for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      cJSON *before = cJSON_Parse(cases[i]);
      assert(cJSON_IsNumber(before));
      char *encoded = cJSON_PrintUnformatted(before);
      assert(encoded != NULL);
      cJSON *after = cJSON_Parse(encoded);
      assert(cJSON_IsNumber(after));
      assert(after->valuedouble == before->valuedouble);
      cJSON_Delete(after);
      free(encoded);
      cJSON_Delete(before);
   }
}

static int recall_fault_status(const char *kind, uint32_t *status)
{
   if (!kind || strcmp(kind, "protected_context_overflow") != 0)
      return -1;
   *status = 413;
   return 0;
}

static void test_stream_handoff_retains_attested_owner(void)
{
   int pair[2];
   assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
   const char *wire = "POST /v1/chat/stream HTTP/1.1\r\nHost: localhost\r\nContent-Type: "
                      "application/json\r\nContent-Length: 2\r\n\r\n{}";
   assert(write(pair[1], wire, strlen(wire)) == (ssize_t)strlen(wire));
   g_stream_principal[0] = '\0';
   handle_conn_inline(pair[0], 0);
   char expected[64];
   snprintf(expected, sizeof expected, "uid:%lu", (unsigned long)getuid());
   assert(!strcmp(g_stream_principal, expected));
   assert(!server_http_identity_principal()[0]);
   close(pair[0]);
   close(pair[1]);
}

/* Transport-only error serializer; the compatibility decision is production code. */
int server_send_error(server_conn_t *conn, const char *message, const char *request_id)
{
   (void)request_id;
   cJSON *error = cJSON_CreateObject();
   cJSON_AddStringToObject(error, "status", "error");
   cJSON_AddStringToObject(error, "message", message);
   char *encoded = cJSON_PrintUnformatted(error);
   cJSON_Delete(error);
   assert(encoded);
   int result = dprintf(conn->fd, "%s\n", encoded);
   free(encoded);
   return result < 0 ? -1 : 0;
}

static void test_retired_delegate_reply_route(void)
{
   const char *body = "{\"delegation_id\":\"active\",\"content\":\"answer\"}";
   char response[2048];
   server_http_identity_clear();
   int status = server_http_route("POST", "/v1/delegate/reply", body, (int)strlen(body), response,
                                  sizeof response);
   assert(status >= 400 && strstr(response, "delegate.reply is unavailable"));
   assert(!strstr(response, "\"status\":\"ok\""));
}

static void test_operator_control_reply_route(void)
{
   server_control_scope_t *scope =
       server_control_scope_open("control-session", "control-turn", "webuser:alice");
   assert(scope);
   cJSON *request = cJSON_Parse("{\"title\":\"Run a command?\"}");
   assert(server_control_register(scope, "71", "permission", request) == 0);
   cJSON_Delete(request);
   const char *body = "{\"session_id\":\"control-session\",\"request_id\":\"control-turn:71\","
                      "\"reply\":{\"decision\":\"deny\"}}";
   char response[1024];
   server_http_identity_clear();
   assert(server_http_route("POST", "/v1/chat/control-reply", body, (int)strlen(body), response,
                            sizeof response) == 403);
   // A model's bearer and a forged browser assertion cannot approve via TCP.
   server_http_identity_capture(-1, 1,
                                "POST /v1/chat/control-reply HTTP/1.1\r\nAuthorization: Bearer "
                                "model-token\r\nX-Aimee-Webuser: alice\r\n\r\n");
   assert(server_http_route("POST", "/v1/chat/control-reply", body, (int)strlen(body), response,
                            sizeof response) == 403);
   request_context_t model_owner = {0};
   model_owner.vault_transport = ATTEST_WEBCHAT_TRUSTED;
   model_owner.peer_uid = 0;
   snprintf(model_owner.vault_principal, sizeof model_owner.vault_principal, "webuser:alice");
   server_http_identity_bind_request_owner(&model_owner);
   assert(!server_http_identity_browser_operator());
   assert(server_http_route("POST", "/v1/chat/control-reply", body, (int)strlen(body), response,
                            sizeof response) == 403);
   int pair[2];
   assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
   server_http_identity_capture(
       pair[0], 0, "POST /v1/chat/control-reply HTTP/1.1\r\nX-Aimee-Webuser: alice\r\n\r\n");
   /* Exact framing precedes field selection: neither duplicate outer routing
    * fields nor trailing documents can choose a different pending request. */
   const char *invalid[] = {
       "{\"session_id\":\"control-session\",\"session_id\":\"other\","
       "\"request_id\":\"control-turn:71\",\"reply\":{\"decision\":\"deny\"}}",
       "{\"session_id\":\"control-session\",\"request_id\":\"control-turn:71\","
       "\"request_id\":\"other:71\",\"reply\":{\"decision\":\"deny\"}}",
       "{\"session_id\":\"control-session\",\"request_id\":\"control-turn:71\","
       "\"reply\":{\"decision\":\"allow\"},\"reply\":{\"decision\":\"deny\"}}",
       "{\"session_id\":\"control-session\",\"request_id\":\"control-turn:71\","
       "\"reply\":{\"decision\":\"deny\"}} {}",
   };
   for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; i++)
      assert(server_http_route("POST", "/v1/chat/control-reply", invalid[i],
                               (int)strlen(invalid[i]), response, sizeof response) ==
             (getuid() == 0 || i == sizeof invalid / sizeof invalid[0] - 1 ? 400 : 403));
   char embedded[512];
   size_t length = strlen(body);
   assert(length + 4 < sizeof embedded);
   memcpy(embedded, body, length + 1);
   memcpy(embedded + length + 1, "{}", 2);
   assert(server_http_route("POST", "/v1/chat/control-reply", embedded, (int)length + 3, response,
                            sizeof response) == 400);
   int expected = getuid() == 0 ? 200 : 403;
   assert(server_http_route("POST", "/v1/chat/control-reply", body, (int)strlen(body), response,
                            sizeof response) == expected);
   if (expected == 200)
      assert(server_http_route("POST", "/v1/chat/control-reply", body, (int)strlen(body), response,
                               sizeof response) == 409);
   server_http_identity_clear();
   close(pair[0]);
   close(pair[1]);
   server_control_scope_close(scope);
}

static int cancel_owner_callbacks;
static void cancelled_owner_callback(int success, void *resource)
{
   server_session_capture_t *capture = resource;
   assert(!success && !cancel_owner_callbacks++);
   char sequence[32];
   assert(!server_session_capture_cursor(capture, sequence) && !strcmp(sequence, "71"));
   assert(!server_session_capture_accepting(capture));
}
static void test_operator_exact_cancel_route(void)
{
   char response[1024];
   const char *body = "{\"session_id\":\"cancel-session\",\"turn_id\":\"cancel-turn\"}";
   server_http_identity_clear();
   assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                            sizeof response) == 403);
   request_context_t inherited = {0};
   inherited.vault_transport = ATTEST_WEBCHAT_TRUSTED;
   inherited.peer_uid = 0;
   strcpy(inherited.vault_principal, "webuser:alice");
   server_http_identity_bind_request_owner(&inherited);
   assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                            sizeof response) == 403);
   int pair[2];
   assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
   server_http_identity_capture(
       pair[0], 0, "POST /v1/chat/graceful_cancel HTTP/1.1\r\nX-Aimee-Webuser: alice\r\n\r\n");
   if (getuid() == 0)
   {
      attach_store_fixture = 1;
      strcpy(attach_store_actor, "webuser:alice");
      strcpy(attach_store_owner, "webuser:foreign");
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 403);
      strcpy(attach_store_owner, "webuser:alice");
      turn_registry_init();
      turn_entry_t *turn = turn_registry_publish("cancel-session", "different-turn");
      assert(turn);
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 409);
      assert(!turn_entry_cancelled(turn) && !cancel_store_calls);
      turn_registry_clear(turn);
      turn = turn_registry_publish("cancel-session", "cancel-turn");
      server_session_capture_t *capture = server_session_capture_open(
          "cancel-session", "cancel-turn", "webuser:alice", "cancel-session");
      assert(capture &&
             !server_session_capture_after_terminal(capture, cancelled_owner_callback, capture));
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 200);
      assert(turn_entry_cancelled(turn) && strstr(response, "stopping") && cancel_store_calls == 1);
      assert(cancel_owner_callbacks == 1 && server_session_capture_operator_cancelled(capture));
      server_session_capture_close(capture);
      assert(cancel_owner_callbacks == 1);
      turn_registry_clear(turn);
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 200);
      assert(strstr(response, "cancelled") && strstr(response, "71") && cancel_store_calls == 2);
      turn = turn_registry_publish("cancel-session", "cancel-turn");
      cancel_store_status = 1;
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 409);
      assert(!turn_entry_cancelled(turn));
      cancel_store_status = -1;
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 503);
      assert(!turn_entry_cancelled(turn));
      cancel_store_status = 2;
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 200);
      assert(turn_entry_cancelled(turn) && strstr(response, "stopping"));
      assert(!strstr(response, "terminal_sequence")); /* Native stop is not a durable receipt. */
      turn_registry_clear(turn);
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 409); /* No local native owner. */
      cancel_store_status = 1;
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 409);
      cancel_store_status = -1;
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 503);
      cancel_store_status = 0;
      const char *bad =
          "{\"session_id\":\"cancel-session\",\"turn_id\":\"cancel-turn\",\"message\":\"no\"}";
      int calls = cancel_store_calls;
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", bad, strlen(bad), response,
                               sizeof response) == 400 &&
             cancel_store_calls == calls);
      attach_store_fixture = 0;
   }
   else
      assert(server_http_route("POST", "/v1/chat/graceful_cancel", body, strlen(body), response,
                               sizeof response) == 403);
   server_http_identity_clear();
   close(pair[0]);
   close(pair[1]);
}

static int native_owner_probe(const char *body, char *response, int capacity)
{
   assert(!strcmp(body, "{}"));
   assert(!strcmp(server_http_identity_principal(), "webuser:native-owner"));
   assert(!strcmp(server_http_identity_session_hdr(), "native-session"));
   assert(server_http_identity_transport() == ATTEST_WEBCHAT_TRUSTED);
   assert(!server_http_identity_browser_operator());
   assert(request_context_get()->capabilities == CAP_CHAT);
   snprintf(response, (size_t)capacity, "{\"native_owner\":true}");
   return 200;
}

static void test_native_http_handoff_preserves_owner_and_caps(void)
{
   request_context_t owner = {.vault_transport = ATTEST_WEBCHAT_TRUSTED, .capabilities = CAP_CHAT};
   strcpy(owner.vault_principal, "webuser:native-owner");
   strcpy(owner.session_key, "native-session");
   request_context_t long_owner = owner;
   memset(long_owner.session_key, 's', sizeof long_owner.session_key - 1);
   server_http_identity_bind_request_owner(&long_owner);
   assert(!strcmp(server_http_identity_session_hdr(), long_owner.session_key));
   assert(strlen(server_http_identity_session_hdr()) == SERVER_SESSION_ID_MAX - 1);
   server_http_identity_clear();
   server_http_set_chat_handler(native_owner_probe);
   for (int mode = 0; mode < 4; mode++)
   {
      int pair[2];
      assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
      owner.capabilities = mode == 1 ? CAP_MEMORY_READ : CAP_CHAT;
      request_context_set(mode == 0 ? NULL : &owner);
      server_http_identity_bind_request_owner(request_context_get());
      const char *body = mode == 2 ? "{} trailing" : "{}";
      int rc = server_http_native_forward(pair[0], "POST", "/v1/chat/completions", body,
                                          (int)strlen(body));
      assert((rc == 0) == (mode == 3));
      shutdown(pair[0], SHUT_WR);
      char response[2048];
      ssize_t n = read(pair[1], response, sizeof response - 1);
      assert(n > 0);
      response[n] = 0;
      assert(strstr(response, mode < 2 ? "403" : mode == 2 ? "400" : "200"));
      if (mode == 3)
         assert(strstr(response, "\"native_owner\":true"));
      close(pair[0]);
      close(pair[1]);
      request_context_clear();
      server_http_identity_clear();
   }
   server_http_set_chat_handler(NULL);
}

static int service_forward_calls;
static int native_service_probe(const char *body, char *response, int capacity)
{
   assert(!strcmp(body, "{}"));
   const request_context_t *owner = request_context_get();
   assert(owner && owner->vault_transport == ATTEST_NONE && !owner->trusted &&
          owner->model_execution == 1 && !owner->operator_script_origin);
   assert(!strcmp(owner->principal, "server") && !strcmp(owner->vault_principal, "server"));
   assert(server_http_identity_transport() == ATTEST_NONE && !server_http_identity_principal()[0] &&
          !server_http_identity_browser_operator());
   service_forward_calls++;
   snprintf(response, (size_t)capacity, "{\"private_service_forward\":true}");
   return 200;
}
static void test_private_service_native_http_forward(void)
{
   request_context_t owner = {
       .vault_transport = ATTEST_NONE, .model_execution = 1, .capabilities = CAP_CHAT};
   strcpy(owner.principal, "server");
   strcpy(owner.vault_principal, "server");
   strcpy(owner.session_key, "private-service-session");
   server_http_set_chat_handler(native_service_probe);
   service_forward_calls = 0;
   for (int mode = 0; mode < 8; mode++)
   {
      request_context_t current = owner;
      fixture_native_service_admitted = mode != 0 && mode != 7;
      if (mode == 3)
         current.vault_transport = ATTEST_TCP_BEARER;
      if (mode == 4)
         current.capabilities = CAP_MEMORY_READ;
      request_context_set(mode == 6 ? NULL : &current);
      server_http_identity_clear();
      if (mode == 2)
      {
         request_context_t foreign = owner;
         foreign.vault_transport = ATTEST_WEBCHAT_TRUSTED;
         strcpy(foreign.vault_principal, "webuser:foreign");
         server_http_identity_bind_request_owner(&foreign);
      }
      int pair[2];
      assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
      const char *body = mode == 5 ? "{} trailing" : "{}";
      int rc = server_http_native_forward(pair[0], "POST", "/v1/chat/completions", body,
                                          (int)strlen(body));
      shutdown(pair[0], SHUT_WR);
      char response[2048];
      ssize_t n = read(pair[1], response, sizeof response - 1);
      assert(n > 0);
      response[n] = 0;
      assert((rc == 0) == (mode == 1));
      assert(strstr(response, mode == 1 ? "200" : mode == 5 ? "400" : "403"));
      assert(service_forward_calls == (mode >= 1));
      if (mode == 1)
      {
         assert(strstr(response, "private_service_forward"));
         assert(request_context_get()->vault_transport == ATTEST_NONE &&
                !request_context_get()->trusted);
      }
      close(pair[0]);
      close(pair[1]);
      request_context_clear();
      server_http_identity_clear();
   }
   fixture_native_service_admitted = 0;
   server_http_set_chat_handler(NULL);
}

static int private_typed_stream_calls[2];
static void assert_private_stream_owner(const char *body)
{
   assert(!strcmp(body, "{\"stream\":true}"));
   const request_context_t *owner = request_context_get();
   assert(owner && owner->vault_transport == ATTEST_NONE && !owner->trusted &&
          owner->model_execution == 1 && !owner->operator_script_origin);
   assert(!strcmp(owner->principal, "server") && !strcmp(owner->vault_principal, "server") &&
          !strcmp(owner->session_key, "native-service-stream") &&
          !strcmp(owner->request_id, "private-stream-request") && owner->capabilities == CAP_CHAT);
   assert(server_http_identity_transport() == ATTEST_NONE && !server_http_identity_principal()[0] &&
          !server_http_identity_browser_operator());
}
static int private_responses_stream(const char *body, server_http_sse_event_emit emit, void *ctx)
{
   assert_private_stream_owner(body);
   private_typed_stream_calls[0]++;
   emit(ctx, "response.created", "{\"type\":\"response.created\"}");
   emit(ctx, "response.completed", "{\"type\":\"response.completed\"}");
   return 0;
}
static int private_messages_stream(const char *body, server_http_sse_event_emit emit, void *ctx)
{
   assert_private_stream_owner(body);
   private_typed_stream_calls[1]++;
   emit(ctx, "message_start", "{\"type\":\"message_start\"}");
   emit(ctx, "message_stop", "{\"type\":\"message_stop\"}");
   return 0;
}
static void test_private_service_typed_stream_routes(void)
{
   server_http_set_responses_stream_handler(private_responses_stream);
   server_http_set_messages_stream_handler(private_messages_stream);
   fixture_native_service_admitted = 1;
   for (int mode = 0; mode < 2; mode++)
   {
      private_typed_stream_calls[0] = private_typed_stream_calls[1] = 0;
      request_context_t owner = {
          .vault_transport = ATTEST_NONE, .model_execution = 1, .capabilities = CAP_CHAT};
      strcpy(owner.principal, "server");
      strcpy(owner.vault_principal, "server");
      strcpy(owner.session_key, "native-service-stream");
      strcpy(owner.request_id, "private-stream-request");
      request_context_set(&owner);
      server_http_identity_clear();
      int pair[2];
      assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
      const char *body = "{\"stream\":true}";
      assert(!server_http_native_forward(pair[0], "POST", mode ? "/v1/messages" : "/v1/responses",
                                         body, (int)strlen(body)));
      shutdown(pair[0], SHUT_WR);
      char wire[4096];
      size_t used = 0;
      ssize_t bytes;
      while ((bytes = read(pair[1], wire + used, sizeof wire - used - 1)) > 0)
         used += (size_t)bytes;
      wire[used] = 0;
      assert(used && strstr(wire, "200 OK") && strstr(wire, "text/event-stream"));
      assert(strstr(wire,
                    mode ? "event: message_stop\ndata: {\"type\":\"message_stop\"}"
                         : "event: response.completed\ndata: {\"type\":\"response.completed\"}"));
      assert(!strstr(wire, mode ? "response.completed" : "message_stop"));
      assert(!strstr(wire, "[DONE]"));
      assert(private_typed_stream_calls[mode] == 1 && !private_typed_stream_calls[!mode]);
      assert_private_stream_owner(body); /* Synchronous dispatch retains the exact owner. */
      close(pair[0]);
      close(pair[1]);
      request_context_clear();
      server_http_identity_clear();
   }
   fixture_native_service_admitted = 0;
   server_http_set_responses_stream_handler(NULL);
   server_http_set_messages_stream_handler(NULL);
}

static void test_history_open_precedes_sse_headers(void)
{
   for (int mode = 1; mode <= 4; mode++)
   {
      int pair[2];
      assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
      history_open_fixture = mode;
      history_open_calls = 0;
      history_open_pages = 0;
      history_open_gets = 0;
      history_open_peer = pair[1];
      int effects = history_open_effects;
      agent_set_request_vault_principal("webuser:alice");
      handle_session_events(pair[0], "legacy?format=ir&cursor=0", "history-open-test");
      agent_set_request_vault_principal(NULL);
      shutdown(pair[0], SHUT_WR);
      char response[8192];
      ssize_t bytes = read(pair[1], response, sizeof response - 1);
      assert(bytes > 0);
      response[bytes] = 0;
      if (mode == 1)
      {
         assert(strstr(response, "200") && strstr(response, "text/event-stream") &&
                strstr(response, "import_report"));
         assert(history_open_calls == 1 && history_open_pages == 2);
      }
      else
      {
         assert(strstr(response, mode == 2 ? "403" : "503"));
         assert(!strstr(response, "text/event-stream") && !strstr(response, "event: ir"));
         assert(history_open_calls == (mode == 3 ? 1 : 0) && history_open_pages == 0);
         if (mode == 4)
            assert(history_open_gets == 1); /* A later hit must not bypass history opening. */
      }
      assert(history_open_effects == effects);
      close(pair[0]);
      close(pair[1]);
      history_open_fixture = 0;
      history_open_peer = -1;
   }
}

static host_text_status capture_failure_status;
static int capture_failure_calls;
static host_text_status http_capture_failure(const char *headers, const cJSON *request,
                                             void **owned, void *state)
{
   (void)headers;
   (void)request;
   (void)state;
   *owned = NULL;
   capture_failure_calls++;
   return capture_failure_status;
}
static host_text_status http_capture_unused_consume(void *owner, const cJSON *request,
                                                    host_original_submission_result *result,
                                                    void *state)
{
   (void)owner;
   (void)request;
   (void)result;
   (void)state;
   abort();
}
static void http_capture_unused_finish(void *owner, int admitted, void *state)
{
   (void)owner;
   (void)admitted;
   (void)state;
   abort();
}
static void http_capture_unused_destroy(void *owner, void *state)
{
   (void)owner;
   (void)state;
   abort();
}
static void test_original_http_capture_failure_status(void)
{
   for (int mode = 0; mode < 2; mode++)
   {
      pid_t child = fork();
      assert(child >= 0);
      if (!child)
      {
         alarm(10);
         capture_failure_status = mode ? HOST_TEXT_REFUSED : HOST_TEXT_UNAVAILABLE;
         host_original_submission_owner owner = {http_capture_failure, http_capture_unused_consume,
                                                 http_capture_unused_finish,
                                                 http_capture_unused_destroy};
         assert(!host_original_submission_install(&owner, NULL));
         int pair[2];
         assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
         const char *wire = "POST /v1/chat/stream HTTP/1.1\r\nHost: localhost\r\n"
                            "Content-Type: application/json\r\nContent-Length: 2\r\n\r\n{}";
         assert(write(pair[1], wire, strlen(wire)) == (ssize_t)strlen(wire));
         int effects = history_open_effects;
         handle_conn_inline(pair[0], 0);
         char response[2048];
         ssize_t size = read(pair[1], response, sizeof response - 1);
         assert(size > 0);
         response[size] = 0;
         assert(strstr(response, mode ? "400 Bad Request" : "503 Service Unavailable"));
         assert(capture_failure_calls == 1 && history_open_effects == effects);
         close(pair[0]);
         close(pair[1]);
         _exit(0);
      }
      int status;
      assert(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
   }
}

int main(void)
{
   test_owned_user_source_route_reaches_installed_callback();
   test_original_http_capture_failure_status();
   test_history_open_precedes_sse_headers();
   test_stream_handoff_retains_attested_owner();
   test_retired_delegate_reply_route();
   test_operator_control_reply_route();
   test_operator_exact_cancel_route();
   extern int server_http_declared_status(const char *json);
   assert(server_http_declared_status("{\"status\":\"error\",\"kind\":\"not_found\"}") == 502);
   assert(server_http_declared_status("{\"status\":\"error\",\"http_status\":404}") == 404);
   assert(server_http_declared_status("{\"status\":\"ok\"}") == 200);

   extern int server_http_private_content_route(const char *path);
   assert(!server_http_private_content_route("/v1/messages"));
   assert(!server_http_private_content_route("/v1/chat/completions"));
   assert(!server_http_private_content_route("/v1/responses"));
   assert(!server_http_private_content_route("/v1/completions"));
   assert(server_http_private_content_route("/v1/memory/store"));
   assert(server_http_private_content_route("/v1/runs"));
   assert(server_http_private_content_route("/v1/chat/stream"));

   server_error_kind_register_http_status_provider(recall_fault_status);
   assert(server_http_declared_status(
              "{\"status\":\"error\",\"kind\":\"protected_context_overflow\"}") == 413);
   assert(server_http_declared_status("{\"status\":\"error\",\"kind\":\"unrecognized\"}") == 502);
   server_error_kind_register_http_status_provider(NULL);

   test_json_number_serialization_is_exact();
   test_native_http_handoff_preserves_owner_and_caps();
   test_private_service_native_http_forward();
   test_private_service_typed_stream_routes();
   test_role_template_show_reports_what_the_role_came_to();
   printf("server_http: ");

   test_workflow_control_reports_an_unattached_module();
   test_browser_attach_admits_exact_durable_owner();

   char home[PATH_MAX];
   snprintf(home, sizeof(home), "%s/aimee-shttp-XXXXXX", platform_tmpdir());
   assert(platform_mkdtemp(home) != NULL);
   platform_setenv("AIMEE_HOME", home);
   assert(compute_pool_init(&g_test_server_ctx.orchestration_pool, 4) == 0);
   g_test_server_ctx.orchestration_pool_initialized = 1;

   char resp[8192];

   /* --- GET /v1/health is a liveness probe --- */
   {
      int st = server_http_route("GET", "/v1/health", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"status\":\"ok\""));
      assert(strstr(resp, "\"service\":\"aimee-server\""));
   }

   /* --- /v1/health stays LIVENESS: unconditionally 200, never dependency-aware.
    * Readiness lives at /v1/ready. Pinning the exact body here keeps the
    * liveness contract — and the aimee-kb probe symmetry it mirrors — from
    * drifting into a readiness answer, which would make an orchestrator restart
    * a healthy process during a transient dependency outage. --- */
   {
      int st = server_http_route("GET", "/v1/health", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strcmp(resp, "{\"status\":\"ok\",\"service\":\"aimee-server\"}") == 0);
   }

   /* --- GET /v1/ready is readiness, and fails closed ---
    * Unregistered means "not sampled yet", which must never read as ready. The
    * body keeps one shape in every case so a client parsing .ready/.dependencies
    * never special-cases an unsampled server. */
   {
      /* No provider: unknown ⇒ 503, not 200 and not a bare error shape. */
      int st = server_http_route("GET", "/v1/ready", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      assert(strstr(resp, "\"ready\":false"));
      assert(strstr(resp, "\"status\":\"unknown\""));
      assert(strstr(resp, "\"dependencies\":"));

      /* A sampled snapshot with a dependency down reports 503 and names it.
       * This is the assertion that would fail against a blind endpoint: swap in
       * stub_ready_ok below and it breaks, which is what proves the test
       * detects blindness rather than observing a constant. */
      server_http_set_ready_provider(stub_ready_failing);
      st = server_http_route("GET", "/v1/ready", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      assert(strstr(resp, "\"ready\":false"));
      assert(strstr(resp, "\"kb\":\"fail\""));

      /* Everything healthy ⇒ 200. */
      server_http_set_ready_provider(stub_ready_ok);
      st = server_http_route("GET", "/v1/ready", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"ready\":true"));

      /* A misbehaving provider must not be able to advertise readiness. */
      server_http_set_ready_provider(stub_ready_bogus);
      st = server_http_route("GET", "/v1/ready", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      assert(strstr(resp, "\"ready\":false"));

      /* Status and body must agree. A 200 that does not say ready:true, a 503
       * that does, and any status outside {200,503} are all provider bugs — the
       * route replaces them with the fail-closed answer rather than forwarding a
       * contradiction a caller would have to reconcile. */
      server_http_set_ready_provider(stub_ready_200_not_ready);
      st = server_http_route("GET", "/v1/ready", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      assert(strstr(resp, "\"ready\":false"));

      server_http_set_ready_provider(stub_ready_503_ready);
      st = server_http_route("GET", "/v1/ready", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      assert(strstr(resp, "\"ready\":false"));
      assert(!strstr(resp, "\"ready\":true"));

      server_http_set_ready_provider(stub_ready_odd_status);
      st = server_http_route("GET", "/v1/ready", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      assert(strstr(resp, "\"ready\":false"));

      server_http_set_ready_provider(NULL);
   }

   /* Legacy management environment cannot bypass the composed action packet. */
   {
      platform_setenv("AIMEE_MGMT_JWKS", "{\"keys\":[]}");
      platform_setenv("AIMEE_MGMT_ISSUER", "legacy-issuer");
      platform_setenv("AIMEE_MGMT_AUDIENCE", "legacy-audience");
      platform_setenv("AIMEE_MGMT_PEER_CN", "legacy-peer");
      int st = server_http_route("POST", "/v1/management/action",
                                 "{\"token\":\"legacy\",\"target\":\"x\"}", 31, resp, sizeof(resp));
      assert(st == 403);
      assert(!strcmp(resp, "{\"result\":\"denied\",\"effect\":\"none\"}"));
   }

   /* Shutdown closes the full-action gate before dependency teardown. An
    * already-admitted request remains accounted for until its final response. */
   {
      server_http_management_actions_start();
      assert(server_http_management_action_begin() == 0);
      server_http_management_actions_shutdown_begin();
      assert(!server_http_management_action_allowed());
      assert(server_http_management_action_begin() != 0);
      server_http_management_action_end();
      server_http_management_actions_stop_and_wait();
      server_http_management_actions_start();
   }

   /* --- GET /v1/version reports the build version --- */
   {
      int st = server_http_route("GET", "/v1/version", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"version\":\""));
      assert(strstr(resp, "\"service\":\"aimee-server\""));
   }

   /* --- GET /v1/capabilities advertises the served resources --- */
   {
      int st = server_http_route("GET", "/v1/capabilities", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"personas\"") && strstr(resp, "\"sessions\""));
      assert(strstr(resp, "\"models\""));
      assert(strstr(resp, "\"version\":\""));
      cJSON *caps = cJSON_Parse(resp);
      cJSON *surfaces = cJSON_GetObjectItemCaseSensitive(caps, "agent_surfaces");
      assert(cJSON_IsObject(surfaces));
      assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(surfaces, "cli_only")));
      assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(surfaces, "mcp_only")));
      cJSON_Delete(caps);

      aimee_command_registry_reset();
      assert(aimee_agent_surface_register("runtime_future", AIMEE_SURFACE_MCP, "runtime-future") ==
             0);
      server_http_set_kb_agent_surfaces_provider(kb_agent_surfaces_stub);
      st = server_http_route("GET", "/v1/capabilities", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      caps = cJSON_Parse(resp);
      surfaces = cJSON_GetObjectItemCaseSensitive(caps, "agent_surfaces");
      cJSON *mcp_only = cJSON_GetObjectItemCaseSensitive(surfaces, "mcp_only");
      assert(cJSON_GetArraySize(mcp_only) == 2);
      assert(strcmp(cJSON_GetArrayItem(mcp_only, 0)->valuestring, "runtime_future") == 0);
      assert(strcmp(cJSON_GetArrayItem(mcp_only, 1)->valuestring, "kb_future") == 0);
      cJSON_Delete(caps);
      server_http_set_kb_agent_surfaces_provider(NULL);
      aimee_command_registry_reset();
   }

   /* --- GET /v1/models is an OpenAI-shaped model list with the aimee model --- */
   {
      int st = server_http_route("GET", "/v1/models", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"object\":\"list\""));
      assert(strstr(resp, "\"id\":\"aimee\""));
      assert(strstr(resp, "\"object\":\"model\""));
      /* No provider registered -> aimee only */
      assert(!strstr(resp, "\"id\":\"claude\""));
   }

   /* --- a registered models provider appends agent names --- */
   {
      server_http_set_models_provider(stub_models_provider);
      int st = server_http_route("GET", "/v1/models", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"id\":\"aimee\""));
      assert(strstr(resp, "\"id\":\"claude\"") && strstr(resp, "\"id\":\"gpt\""));
      server_http_set_models_provider(NULL);
   }

   /* --- /v1/capabilities now advertises chat --- */
   {
      int st = server_http_route("GET", "/v1/capabilities", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"chat\"") && strstr(resp, "\"embeddings\""));
   }

   /* --- POST /v1/chat/completions returns 503 until a handler is wired in --- */
   {
      int st = server_http_route("POST", "/v1/chat/completions", "{}", 2, resp, sizeof(resp));
      assert(st == 503);
      assert(strstr(resp, "\"error\"") && strstr(resp, "\"type\""));
   }

   /* --- with a handler registered, the route dispatches and passes the body --- */
   {
      server_http_set_chat_handler(stub_completion_handler);
      const char *body = "{\"messages\":[{\"role\":\"user\",\"content\":\"hi\"}]}";
      int st = server_http_route("POST", "/v1/chat/completions", body, (int)strlen(body), resp,
                                 sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"stub\":true"));
      assert(strstr(resp, "\"saw_messages\":true"));
      server_http_set_chat_handler(NULL);
   }

   /* --- /v1/completions shares the same seam --- */
   {
      int st = server_http_route("POST", "/v1/completions", "{}", 2, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_completion_handler(stub_completion_handler);
      st = server_http_route("POST", "/v1/completions", "{}", 2, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"stub\":true"));
      server_http_set_completion_handler(NULL);
   }

   /* --- /v1/embeddings shares the same seam --- */
   {
      int st = server_http_route("POST", "/v1/embeddings", "{}", 2, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_embeddings_handler(stub_completion_handler);
      st = server_http_route("POST", "/v1/embeddings", "{}", 2, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"stub\":true"));
      server_http_set_embeddings_handler(NULL);
   }

   /* --- /v1/responses shares the same seam --- */
   {
      int st = server_http_route("POST", "/v1/responses", "{}", 2, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_responses_handler(stub_completion_handler);
      st = server_http_route("POST", "/v1/responses", "{}", 2, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"stub\":true"));
      server_http_set_responses_handler(NULL);
   }

   /* --- POST /v1/runs: 503 until wired; GET /v1/runs/{id} from the store --- */
   {
      int st = server_http_route("POST", "/v1/runs", "{\"input\":\"x\"}", 13, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_runs_handler(stub_completion_handler);
      st = server_http_route("POST", "/v1/runs", "{\"input\":\"x\"}", 13, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"stub\":true"));
      server_http_set_runs_handler(NULL);

      openai_runs_store_reset();
      st = server_http_route("GET", "/v1/runs/run_xyz", NULL, 0, resp, sizeof(resp));
      assert(st == 404); /* unknown run */
      st = server_http_route("GET", "/v1/runs/oprun_gprior_1700000000_1", NULL, 0, resp,
                             sizeof(resp));
      assert(st == 410);
      assert(strstr(resp, "\"status\":\"interrupted\""));
      char evicted_id[160];
      snprintf(evicted_id, sizeof(evicted_id), "/v1/runs/oprun_%s_1700000000_1",
               openai_runs_store_generation());
      st = server_http_route("GET", evicted_id, NULL, 0, resp, sizeof(resp));
      assert(st == 410);
      assert(strstr(resp, "\"status\":\"evicted\""));
      openai_runs_store_create("run_xyz", "{\"id\":\"run_xyz\",\"object\":\"run\"}");
      st = server_http_route("GET", "/v1/runs/run_xyz", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"object\":\"run\""));

      /* POST /v1/runs/{id}/stop requests cancel and returns the run, 404 when unknown */
      st = server_http_route("POST", "/v1/runs/run_xyz/stop", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"object\":\"run\""));
      st = server_http_route("POST", "/v1/runs/nope/stop", NULL, 0, resp, sizeof(resp));
      assert(st == 404);

      assert(
          openai_runs_store_create_owned("run_owned", "{\"id\":\"run_owned\"}", "webuser:owner"));
      request_context_t owner = {.vault_transport = ATTEST_WEBCHAT_TRUSTED,
                                 .vault_principal = "webuser:other"};
      server_http_identity_bind_request_owner(&owner);
      assert(server_http_route("GET", "/v1/runs/run_owned", NULL, 0, resp, sizeof resp) == 404);
      assert(server_http_route("POST", "/v1/runs/run_owned/stop", NULL, 0, resp, sizeof resp) ==
             404);
      assert(!openai_runs_store_cancel_requested("run_owned"));
      snprintf(owner.vault_principal, sizeof owner.vault_principal, "%s", "webuser:owner");
      server_http_identity_bind_request_owner(&owner);
      assert(server_http_route("GET", "/v1/runs/run_owned", NULL, 0, resp, sizeof resp) == 200);
      assert(server_http_route("POST", "/v1/runs/run_owned/stop", NULL, 0, resp, sizeof resp) ==
             200);
      assert(openai_runs_store_cancel_requested("run_owned"));
      server_http_identity_clear();

      /* /events is served by the SSE path in handle_conn, not this buffered
       * router, so server_http_route does not match it (404 here). */
      st = server_http_route("GET", "/v1/runs/run_xyz/events", NULL, 0, resp, sizeof(resp));
      assert(st == 404);
      openai_runs_store_reset();
   }

   /* --- service routes are GET-only --- */
   {
      int st = server_http_route("POST", "/v1/health", NULL, 0, resp, sizeof(resp));
      assert(st == 404);
   }

   /* Go owns workflow state, but the public C resource plane must forward to it.
    * A control plane that is not serving the stage is a service outage, not a
    * retired 410 endpoint. The stub above reports the module as unattached. */
   {
      int st = server_http_route("POST", "/v1/dev/submit", "{}", 2, resp, sizeof(resp));
      assert(st == 503);
      assert(strstr(resp, "not attached to the event bus"));
      st = server_http_route("GET", "/v1/workflow/items/wi_test", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
   }

   /* --- GET /v1/personas lists built-ins --- */
   {
      int st = server_http_route("GET", "/v1/personas", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"engineer\"") && strstr(resp, "\"novel\"") &&
             strstr(resp, "\"songwriter\""));
   }

   /* --- GET /v1/personas/<name> resolves metadata --- */
   {
      int st = server_http_route("GET", "/v1/personas/novel", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"check_role\":\"continuity\""));
      assert(strstr(resp, "\"check_marker\":\"CONTINUITY\""));
      assert(strstr(resp, "\"continuity\"")); /* in roles array */
   }

   /* --- unknown persona -> 404 --- */
   {
      int st = server_http_route("GET", "/v1/personas/does-not-exist", NULL, 0, resp, sizeof(resp));
      assert(st == 404);
   }

   /* --- users can add, edit, and remove a persona through the server API --- */
   {
      const char *created =
          "{\"name\":\"ignored-body-name\",\"description\":\"First version\","
          "\"delegates\":\"full\",\"roles\":[\"code\"],"
          "\"persona\":\"You are a staff engineer in %s.\","
          "\"principles\":\"# Principles\\n- Prefer evidence.\",\"brief\":\"Initial brief\"}";
      int st = server_http_route("PUT", "/v1/personas/staff-engineer", created,
                                 (int)strlen(created), resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"name\":\"staff-engineer\""));
      assert(strstr(resp, "First version"));

      st = server_http_route("GET", "/v1/personas/staff-engineer", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "Prefer evidence"));

      const char *edited =
          "{\"description\":\"Edited version\",\"delegates\":\"readonly\","
          "\"roles\":[\"review\"],\"persona\":\"Edited identity.\","
          "\"principles\":\"# Principles\\n- Review carefully.\",\"brief\":\"Edited brief\"}";
      st = server_http_route("PUT", "/v1/personas/staff-engineer", edited, (int)strlen(edited),
                             resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "Edited version"));
      assert(strstr(resp, "Edited identity"));

      st = server_http_route("DELETE", "/v1/personas/staff-engineer", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      st = server_http_route("GET", "/v1/personas/staff-engineer", NULL, 0, resp, sizeof(resp));
      assert(st == 404);

      st = server_http_route("PUT", "/v1/personas/bad%2Fname", created, (int)strlen(created), resp,
                             sizeof(resp));
      assert(st == 400 || st == 404);
   }

   /* --- session persona store: set/get + isolation --- */
   {
      char got[64];
      assert(session_persona_get("sess-A", got, sizeof(got)) == 0);

      int st = server_http_route("POST", "/v1/sessions/sess-A/persona", "{\"name\":\"novel\"}", 16,
                                 resp, sizeof(resp));
      assert(st == 200);
      assert(session_persona_get("sess-A", got, sizeof(got)) == 1);
      assert(strcmp(got, "novel") == 0);

      /* a different session is independent */
      server_http_route("POST", "/v1/sessions/sess-B/persona", "{\"name\":\"songwriter\"}", 21,
                        resp, sizeof(resp));
      assert(session_persona_get("sess-B", got, sizeof(got)) == 1 &&
             strcmp(got, "songwriter") == 0);
      assert(session_persona_get("sess-A", got, sizeof(got)) == 1 && strcmp(got, "novel") == 0);

      /* GET reads the session's persona back */
      int st2 =
          server_http_route("GET", "/v1/sessions/sess-A/persona", NULL, 0, resp, sizeof(resp));
      assert(st2 == 200 && strstr(resp, "\"name\":\"novel\""));

      /* GET for an unset session still resolves (falls back to durable default) */
      st2 = server_http_route("GET", "/v1/sessions/sess-none/persona", NULL, 0, resp, sizeof(resp));
      assert(st2 == 200 && strstr(resp, "\"name\":\""));
   }

   /* --- session primary-agent store: set/get + isolation + GET route --- */
   {
      char got[64];
      primary_store_fixture = 1;
      request_context_t primary_owner = {.vault_transport = ATTEST_WEBCHAT_TRUSTED,
                                         .vault_principal = "webuser:primary-owner"};
      request_context_clear();
      assert(session_primary_get("psess-A", got, sizeof(got)) == -1);
      assert(session_primary_set("psess-A", "minimax") == -1);
      request_context_set(&primary_owner);
      assert(session_primary_get("psess-A", got, sizeof(got)) == 0);

      session_primary_set("psess-A", "minimax");
      assert(session_primary_get("psess-A", got, sizeof(got)) == 1);
      assert(strcmp(got, "minimax") == 0);

      /* a different session is independent */
      session_primary_set("psess-B", "mistral");
      assert(session_primary_get("psess-B", got, sizeof(got)) == 1 && strcmp(got, "mistral") == 0);
      assert(session_primary_get("psess-A", got, sizeof(got)) == 1 && strcmp(got, "minimax") == 0);

      /* GET route reads the pinned primary back as JSON */
      int st =
          server_http_route("GET", "/v1/sessions/psess-A/primary", NULL, 0, resp, sizeof(resp));
      assert(st == 200 && strstr(resp, "\"agent\":\"minimax\""));

      /* GET for an unset session returns an empty agent */
      st = server_http_route("GET", "/v1/sessions/psess-none/primary", NULL, 0, resp, sizeof(resp));
      assert(st == 200 && strstr(resp, "\"agent\":\"\""));

      /* DELETE clears the pin; GET then reports empty and get returns 0 */
      st = server_http_route("DELETE", "/v1/sessions/psess-A/primary", NULL, 0, resp, sizeof(resp));
      assert(st == 200 && strstr(resp, "\"agent\":\"\""));
      assert(session_primary_get("psess-A", got, sizeof(got)) == 0);
      assert(session_primary_clear("psess-B") == 0);
      assert(session_primary_get("psess-B", got, sizeof(got)) == 0);
      assert(session_primary_set("psess-A", "codex") == 0);
      /* Reconstructed request state reads the same durable selection. */
      request_context_clear();
      request_context_set(&primary_owner);
      assert(session_primary_get("psess-A", got, sizeof(got)) == 1 && !strcmp(got, "codex"));
      primary_store_unavailable = 1;
      assert(session_primary_get("psess-A", got, sizeof(got)) == -1 && !got[0]);
      assert(session_primary_set("psess-A", "claude") == -1);
      assert(session_primary_clear("psess-A") == -1);
      assert(route_session_primary_get("psess-A", resp, sizeof(resp)) == 503);
      primary_store_unavailable = 0;
      snprintf(primary_owner.vault_principal, sizeof primary_owner.vault_principal,
               "webuser:foreign");
      request_context_set(&primary_owner);
      assert(session_primary_get("psess-A", got, sizeof(got)) == -1 && !got[0]);
      assert(session_primary_clear("psess-A") == -1);
      request_context_clear();
      primary_store_fixture = 0;
   }

   /* --- POST unknown persona -> 404, session unchanged --- */
   {
      int st = server_http_route("POST", "/v1/sessions/sess-C/persona", "{\"name\":\"nope\"}", 15,
                                 resp, sizeof(resp));
      assert(st == 404);
      char got[64];
      assert(session_persona_get("sess-C", got, sizeof(got)) == 0);
   }

   /* --- GET /v1/persona resolves the durable default (env-driven here) --- */
   {
      char *old = getenv("AIMEE_MODE");
      char *saved = old ? strdup(old) : NULL;

      platform_unsetenv("AIMEE_MODE");
      int st = server_http_route("GET", "/v1/persona", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"name\":\"engineer\"")); /* default */

      platform_setenv("AIMEE_MODE", "novel");
      st = server_http_route("GET", "/v1/persona", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"name\":\"novel\""));
      assert(strstr(resp, "\"check_role\":\"continuity\""));

      if (saved)
      {
         platform_setenv("AIMEE_MODE", saved);
         free(saved);
      }
      else
         platform_unsetenv("AIMEE_MODE");
   }

   /* --- unknown route -> 404 --- */
   {
      int st = server_http_route("GET", "/v1/nope", NULL, 0, resp, sizeof(resp));
      assert(st == 404);
   }

   /* --- GET /v1/openapi.json|.yaml serve the embedded spec --- */
   {
      int st = server_http_route("GET", "/v1/openapi.json", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "openapi:") != NULL || strstr(resp, "aimee-server") != NULL);

      st = server_http_route("GET", "/v1/openapi.yaml", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "openapi:") != NULL || strstr(resp, "aimee-server") != NULL);
   }

   /* --- the openapi route only matches GET; other methods fall through to 404 --- */
   {
      int st = server_http_route("POST", "/v1/openapi.json", "{}", 2, resp, sizeof(resp));
      assert(st == 404);
   }

   /* --- capabilities advertises openapi + responses --- */
   {
      int st = server_http_route("GET", "/v1/capabilities", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"openapi\"") != NULL);
      assert(strstr(resp, "\"responses\"") != NULL);
   }

   /* --- GET /v1/rules: 503 until a provider is wired, then emits its JSON --- */
   {
      int st = server_http_route("GET", "/v1/rules", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_rules_provider(stub_rules_provider);
      st = server_http_route("GET", "/v1/rules", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"epoch\":3"));
      assert(strstr(resp, "\"id\":\"r1\""));
      /* Overflowing the caller's response buffer must fail closed with 502
       * rather than silently returning truncated JSON under HTTP 200. */
      char tiny[12];
      st = server_http_route("GET", "/v1/rules", NULL, 0, tiny, sizeof(tiny));
      assert(st == 502);
      server_http_set_rules_provider(NULL);
   }

   /* --- /v1/capabilities now advertises rules + kb + memory + dashboard --- */
   {
      int st = server_http_route("GET", "/v1/capabilities", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"rules\""));
      assert(strstr(resp, "\"kb\""));
      assert(strstr(resp, "\"memory\""));
      assert(strstr(resp, "\"dashboard\""));
   }

   /* --- GET /v1/dashboard/memory: 503 until a provider is wired, then emits --- */
   {
      int st = server_http_route("GET", "/v1/dashboard/memory", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_dashboard_memory_provider(stub_rules_provider);
      st = server_http_route("GET", "/v1/dashboard/memory", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"epoch\":3")); /* stub body */
      server_http_set_dashboard_memory_provider(NULL);
   }

   /* --- GET /v1/kb/status: 503 until a provider is wired, then emits --- */
   {
      int st = server_http_route("GET", "/v1/kb/status", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_kb_status_provider(stub_rules_provider);
      st = server_http_route("GET", "/v1/kb/status", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"epoch\":3")); /* stub body */
      st = server_http_route("GET", "/v1/kb/status", "{\"project\":\"release-e2e\"}", 25, resp,
                             sizeof(resp));
      assert(st == 200 && strstr(resp, "release-e2e"));
      server_http_set_kb_status_provider(NULL);
      st = server_http_route("GET", "/v1/kb/ingest/status", NULL, 0, resp, sizeof(resp));
      assert(st == 200 && strstr(resp, "\"pending\":0"));
   }

   /* --- GET /v1/agents: 503 until a provider is wired, then emits --- */
   {
      int st = server_http_route("GET", "/v1/agents", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_agents_provider(stub_rules_provider);
      st = server_http_route("GET", "/v1/agents", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"epoch\":3")); /* stub body */
      server_http_set_agents_provider(stub_typed_not_found_provider);
      st = server_http_route("GET", "/v1/agents", NULL, 0, resp, sizeof(resp));
      assert(st == 404);
      assert(strstr(resp, "\"kind\":\"not_found\""));
      server_http_set_agents_provider(NULL);
   }

   /* --- GET /v1/roadmap: 503 until a provider is wired, then emits --- */
   {
      int st = server_http_route("GET", "/v1/roadmap", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_roadmap_provider(stub_rules_provider);
      st = server_http_route("GET", "/v1/roadmap", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"epoch\":3")); /* stub body */
      server_http_set_roadmap_provider(NULL);
   }

   /* --- GET /v1/curiosity: 503 until a provider is wired, then emits --- */
   {
      int st = server_http_route("GET", "/v1/curiosity", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_curiosity_provider(stub_rules_provider);
      st = server_http_route("GET", "/v1/curiosity", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"epoch\":3")); /* stub body */
      server_http_set_curiosity_provider(NULL);
   }

   /* --- GET /v1/notes: 503 until a provider is wired, then emits --- */
   {
      int st = server_http_route("GET", "/v1/notes", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_notes_list_provider(stub_rules_provider);
      st = server_http_route("GET", "/v1/notes", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"epoch\":3")); /* stub body */
      server_http_set_notes_list_provider(NULL);
   }

   /* --- GET /v1/dashboard/reminders: 503 until a provider is wired, then emits --- */
   {
      int st = server_http_route("GET", "/v1/dashboard/reminders", NULL, 0, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_dashboard_reminders_provider(stub_rules_provider);
      st = server_http_route("GET", "/v1/dashboard/reminders", NULL, 0, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"epoch\":3")); /* stub body */
      server_http_set_dashboard_reminders_provider(NULL);
   }

   /* --- POST /v1/kb/search: 503 until a handler is wired, then dispatches --- */
   {
      int st =
          server_http_route("POST", "/v1/kb/search", "{\"query\":\"x\"}", 13, resp, sizeof(resp));
      assert(st == 503);
      server_http_set_kb_search_handler(stub_completion_handler);
      st = server_http_route("POST", "/v1/kb/search", "{\"query\":\"x\"}", 13, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"stub\":true"));
      server_http_set_kb_search_handler(NULL);
   }

   /* --- POST /v1/memory/recall: 503 until a handler is wired, then dispatches --- */
   {
      int st = server_http_route("POST", "/v1/memory/recall", "{\"task_hint\":\"x\"}", 17, resp,
                                 sizeof(resp));
      assert(st == 503);
      server_http_set_memory_recall_handler(stub_completion_handler);
      st = server_http_route("POST", "/v1/memory/recall", "{\"task_hint\":\"x\"}", 17, resp,
                             sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"stub\":true"));

      /* The production activation seam must see the request's conversation id,
       * and the override must not leak into a later request on this worker. */
      server_http_set_memory_recall_handler(stub_recall_session_handler);
      server_http_identity_capture(-1, 1,
                                   "POST /v1/memory/recall HTTP/1.1\r\nHost: h\r\n"
                                   "aimee-session-id: activation-route-session\r\n\r\n");
      g_recall_session_id[0] = '\0';
      st = server_http_route("POST", "/v1/memory/recall", "{\"task_hint\":\"x\"}", 17, resp,
                             sizeof(resp));
      assert(st == 200);
      assert(strcmp(g_recall_session_id, "activation-route-session") == 0);
      assert(session_id_override_active() == 0);
      server_http_identity_clear();

      server_http_identity_capture(-1, 1,
                                   "POST /v1/memory/recall HTTP/1.1\r\nHost: h\r\n"
                                   "aimee-session-id: invalid/session\r\n\r\n");
      g_recall_session_id[0] = '\0';
      st = server_http_route("POST", "/v1/memory/recall", "{\"task_hint\":\"x\"}", 17, resp,
                             sizeof(resp));
      assert(st == 400);
      assert(g_recall_session_id[0] == '\0');
      assert(session_id_override_active() == 0);
      server_http_identity_clear();

      server_http_set_memory_recall_handler(NULL);
   }

   /* Native clients receive a model-neutral primitive through the same
    * authorized recall owner, with the primitive mode set by the route. */
   {
      server_http_set_memory_recall_handler(stub_native_primitive_handler);
      int st = server_http_route("POST", "/v1/native/primitive", "{\"query\":\"x\"}", 13, resp,
                                 sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"stub\":true"));
      st = server_http_route("POST", "/v1/native/primitive", "[]", 2, resp, sizeof(resp));
      assert(st == 400);
      server_http_set_memory_recall_handler(NULL);
   }

   /* Native CLI tool bank route: 5-family condensed floor, grammar, and 400 on non-object. */
   {
      int st = server_http_route("POST", "/v1/native/tools", "{}", 2, resp, sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"surface\":\"cli\"") != NULL);
      assert(strstr(resp, "\"profile\":\"agent\"") != NULL);
      assert(strstr(resp, "\"grammar_ebnf\"") != NULL);
      st = server_http_route("POST", "/v1/native/tools", "[]", 2, resp, sizeof(resp));
      assert(st == 400);
   }

   /* --- POST /v1/notes/search: 503 until a handler is wired, then dispatches --- */
   {
      int st = server_http_route("POST", "/v1/notes/search", "{\"query\":\"x\"}", 13, resp,
                                 sizeof(resp));
      assert(st == 503);
      server_http_set_notes_search_handler(stub_completion_handler);
      st = server_http_route("POST", "/v1/notes/search", "{\"query\":\"x\"}", 13, resp,
                             sizeof(resp));
      assert(st == 200);
      assert(strstr(resp, "\"stub\":true"));
      server_http_set_notes_search_handler(NULL);
   }

   /* --- server_http_authorize_multi: pairing a client must not evict one ---
    *
    * Enrolling a client used to be implemented AS rotating the single global
    * bearer, so the second client to pair silently invalidated the first and
    * every already-paired client started failing at the same instant. The whole
    * point of the extra set is that both credentials keep working. */
   {
      const char *primary = "primary-token-aaaaaaaaaaaaaaaaaaaaaaaa";
      const char *e1 = "enrolled-one-bbbbbbbbbbbbbbbbbbbbbbbbbb";
      const char *e2 = "enrolled-two-cccccccccccccccccccccccccc";
      const char *extra[] = {e1, e2};

      char hdr[384];
      snprintf(hdr, sizeof(hdr), "Bearer %s", primary);
      assert(server_http_authorize_multi(1, primary, extra, 2, hdr, NULL, 0) == 0);

      /* ...and BOTH enrolled clients still work — the property that was missing */
      snprintf(hdr, sizeof(hdr), "Bearer %s", e1);
      assert(server_http_authorize_multi(1, primary, extra, 2, hdr, NULL, 0) == 0);
      snprintf(hdr, sizeof(hdr), "Bearer %s", e2);
      assert(server_http_authorize_multi(1, primary, extra, 2, hdr, NULL, 0) == 0);

      /* An unrelated token is still refused: the set is additive, not permissive. */
      assert(server_http_authorize_multi(1, primary, extra, 2, "Bearer nope", NULL, 0) == 401);
      assert(server_http_authorize_multi(1, primary, extra, 2, NULL, NULL, 0) == 401);

      /* x-api-key honours the extra set exactly as Authorization does. */
      assert(server_http_authorize_multi(1, primary, extra, 2, NULL, e2, 0) == 0);
      assert(server_http_authorize_multi(1, primary, extra, 2, NULL, "nope", 0) == 401);

      /* A near-miss must not pass: no prefix/substring acceptance. */
      snprintf(hdr, sizeof(hdr), "Bearer %.*s", 10, e1);
      assert(server_http_authorize_multi(1, primary, extra, 2, hdr, NULL, 0) == 401);

      /* With no extras it must behave exactly like the single-token function. */
      assert(server_http_authorize_multi(1, primary, NULL, 0, "Bearer nope", NULL, 0) ==
             server_http_authorize(1, primary, "Bearer nope", NULL, 0));
      snprintf(hdr, sizeof(hdr), "Bearer %s", primary);
      assert(server_http_authorize_multi(1, primary, NULL, 0, hdr, NULL, 0) == 0);

      /* UDS stays unauthenticated regardless of the extra set. */
      assert(server_http_authorize_multi(0, primary, extra, 2, "Bearer nope", NULL, 0) == 0);

      /* A 503 (no bearer configured on TCP) is a server misconfiguration that
       * extra tokens must not paper over. */
      assert(server_http_authorize_multi(1, "", extra, 2, "Bearer nope", NULL, 0) == 503);

      /* Empty slots in the set are skipped, not treated as a wildcard match on
       * an empty presented token. */
      const char *sparse[] = {"", e1, ""};
      assert(server_http_authorize_multi(1, primary, sparse, 3, "Bearer ", NULL, 0) == 401);
      snprintf(hdr, sizeof(hdr), "Bearer %s", e1);
      assert(server_http_authorize_multi(1, primary, sparse, 3, hdr, NULL, 0) == 0);

      /* Live publication preserves enrolled clients at startup, while explicit
       * rotation revokes the entire old set atomically. */
      char live[256] = "";
      server_http_set_bearer_extra(extra, 2);
      server_http_update_primary_bearer(live, sizeof(live), primary, 0);
      assert(server_http_enrolled_bearer_count() == 2);
      snprintf(hdr, sizeof(hdr), "Bearer %s", e1);
      assert(server_http_authorize_enrolled(1, live, hdr, NULL, 0) == 0);
      server_http_update_primary_bearer(live, sizeof(live), "rotated-primary", 1);
      assert(server_http_enrolled_bearer_count() == 0);
      assert(server_http_authorize_enrolled(1, live, hdr, NULL, 0) == 401);
      assert(server_http_authorize_enrolled(1, live, "Bearer rotated-primary", NULL, 0) == 0);

      /* bearer_tokens_extra predates wizard enrollment and permits existing
       * operator-supplied values longer than the new 64-hex minted token. An
       * upgrade must not truncate and silently revoke those clients. */
      char long_token[192];
      memset(long_token, 'L', sizeof(long_token) - 1);
      long_token[sizeof(long_token) - 1] = '\0';
      const char *long_extra[] = {long_token};
      server_http_set_bearer_extra(long_extra, 1);
      snprintf(hdr, sizeof(hdr), "Bearer %s", long_token);
      assert(server_http_authorize_enrolled(1, live, hdr, NULL, 0) == 0);
      server_http_set_bearer_extra(NULL, 0);

      printf("  PASS: authorize_multi accepts every enrolled client, rejects the rest\n");
   }

   /* --- server_http_auth_error_body: the 401 must carry a way out ---
    *
    * A bearer rotation invalidates every already-paired client at once, and the
    * old body said only "missing or invalid bearer token" — indistinguishable
    * from a typo, with no recovery path. Recovery must use the trusted local
    * socket; the message must never direct an operator to a plaintext config
    * credential because API bearers are Vault-only. */
   {
      const char *b401 = server_http_auth_error_body(401);
      assert(b401 != NULL);
      /* still identifies the failure */
      assert(strstr(b401, "missing or invalid bearer token") != NULL);
      assert(strstr(b401, "\"type\":\"authentication_error\"") != NULL);
      /* ...and now says how to recover through the kernel-attested local path. */
      assert(strstr(b401, "rotation") != NULL);
      assert(strstr(b401, "aimee api enable") != NULL);
      assert(strstr(b401, "aimee remote set") != NULL);
      assert(strstr(b401, "Vault-only") != NULL);
      assert(strstr(b401, "aimee.api.bearer_token") == NULL);

      /* The 503 case is a server misconfiguration, not a client credential
       * problem — it must NOT tell the caller to go re-pair. */
      const char *b503 = server_http_auth_error_body(503);
      assert(b503 != NULL);
      assert(strstr(b503, "requires a configured bearer token") != NULL);
      assert(strstr(b503, "aimee remote set") == NULL);
      assert(strcmp(b401, b503) != 0);

      /* Both must be parseable JSON objects, since clients decode before display. */
      cJSON *j401 = cJSON_Parse(b401);
      assert(j401 != NULL);
      cJSON_Delete(j401);
      cJSON *j503 = cJSON_Parse(b503);
      assert(j503 != NULL);
      cJSON_Delete(j503);
      printf("  PASS: auth_error_body carries rotation recovery path\n");
   }

   /* --- server_http_authorize: UDS vs TCP + bearer + session-key rule --- */
   {
      char unbound[128], bound_sid[80];
      assert(server_http_session_bearer_unbind(
                 "secret.aimee-session.0123456789abcdef0123456789abcdef", unbound, sizeof(unbound),
                 bound_sid, sizeof(bound_sid)) == 1);
      assert(strcmp(unbound, "secret") == 0);
      assert(strcmp(bound_sid, "0123456789abcdef0123456789abcdef") == 0);
      /* The binding is a strict terminal suffix. Invalid forms remain ordinary
       * bearer text and never acquire a session identity. */
      assert(server_http_session_bearer_unbind(
                 "secret.aimee-session.0123456789abcdef0123456789abcde", unbound, sizeof(unbound),
                 bound_sid, sizeof(bound_sid)) == 0);
      assert(strcmp(unbound, "secret.aimee-session.0123456789abcdef0123456789abcde") == 0);
      assert(bound_sid[0] == '\0');
      assert(server_http_session_bearer_unbind(
                 "secret.aimee-session.0123456789abcdef0123456789abcdef0", unbound, sizeof(unbound),
                 bound_sid, sizeof(bound_sid)) == 0);
      assert(server_http_session_bearer_unbind(
                 "secret.aimee-session.0123456789abcdef0123456789abcdeg", unbound, sizeof(unbound),
                 bound_sid, sizeof(bound_sid)) == 0);
      assert(server_http_session_bearer_unbind(".aimee-session.0123456789abcdef0123456789abcdef",
                                               unbound, sizeof(unbound), bound_sid,
                                               sizeof(bound_sid)) == 0);
      assert(server_http_session_bearer_unbind(
                 "secret.aimee-session.0123456789abcdef0123456789abcdef.trailing", unbound,
                 sizeof(unbound), bound_sid, sizeof(bound_sid)) == 0);
      assert(
          server_http_session_bearer_unbind("secret.aimee-session.0123456789abcdef0123456789abcdef",
                                            unbound, 6, bound_sid, sizeof(bound_sid)) == 0);
      assert(
          server_http_session_bearer_unbind("secret.aimee-session.0123456789abcdef0123456789abcdef",
                                            unbound, sizeof(unbound), bound_sid, 32) == 0);

      /* The connection bearer may ride in x-api-key while Authorization carries a
       * caller identity JWT. The session binding has to be recovered from either
       * header, or a client that scopes itself through x-api-key authenticates
       * while presenting no session at all -- and everything keyed on the session
       * (persona delivery, economizer session keys) then treats every request as
       * a brand new session. */
      {
         const char *only_api_key =
             "GET /v1/health HTTP/1.1\r\nHost: h\r\n"
             "x-api-key: secret.aimee-session.fedcba9876543210fedcba9876543210\r\n\r\n";
         server_http_identity_capture(-1, 1, only_api_key);
         assert(strcmp(server_http_identity_session_hdr(), "fedcba9876543210fedcba9876543210") ==
                0);

         /* An explicit session header still wins over the bearer suffix. */
         const char *explicit_hdr =
             "GET /v1/health HTTP/1.1\r\nHost: h\r\naimee-session-id: explicit-sid\r\n"
             "x-api-key: secret.aimee-session.fedcba9876543210fedcba9876543210\r\n\r\n";
         server_http_identity_capture(-1, 1, explicit_hdr);
         assert(strcmp(server_http_identity_session_hdr(), "explicit-sid") == 0);

         /* An unsuffixed key leaves no session behind. */
         const char *plain = "GET /v1/health HTTP/1.1\r\nHost: h\r\nx-api-key: secret\r\n\r\n";
         server_http_identity_capture(-1, 1, plain);
         assert(server_http_identity_session_hdr()[0] == 0);
         printf("server_http:   PASS: x-api-key carries the session binding too\n");
      }

      /* UDS is always authorized regardless of token, when no session key. */
      assert(server_http_authorize(0, "", NULL, NULL, 0) == 0);
      assert(server_http_authorize(0, "secret", NULL, NULL, 0) == 0);
      assert(server_http_authorize(0, "secret", "Bearer wrong", NULL, 0) == 0);

      /* TCP with no bearer configured => 503 (TCP shouldn't be serving). */
      assert(server_http_authorize(1, "", "Bearer x", NULL, 0) == 503);
      assert(server_http_authorize(1, NULL, NULL, NULL, 0) == 503);

      /* TCP with a bearer configured: Authorization or x-api-key exact match passes. */
      assert(server_http_authorize(1, "secret", "Bearer secret", NULL, 0) == 0);
      assert(server_http_authorize(1, "secret", NULL, "secret", 0) == 0);
      assert(server_http_authorize(1, "secret",
                                   "Bearer secret.aimee-session.0123456789abcdef0123456789abcdef",
                                   NULL, 0) == 0);
      assert(server_http_authorize(1, "secret", NULL,
                                   "secret.aimee-session.fedcba9876543210fedcba9876543210",
                                   0) == 0);
      assert(server_http_authorize(1, "secret", "Bearer nope", "secret", 0) == 0);
      /* The caller identity JWT may occupy Authorization while the independent
       * rotating connection bearer occupies x-api-key. A valid identity-shaped
       * Authorization value does not replace the connection bearer. */
      assert(server_http_authorize(1, "secret", "Bearer header.payload.signature", "secret", 0) ==
             0);
      assert(server_http_authorize(1, "secret", "Bearer header.payload.signature", NULL, 0) == 401);
      assert(server_http_authorize(1, "secret", NULL, "nope", 0) == 401);
      assert(server_http_authorize(1, "secret", NULL, NULL, 0) == 401);
      assert(server_http_authorize(1, "secret", "secret", NULL, 0) == 401);
      assert(server_http_authorize(1, "secret", "Bearer ", NULL, 0) == 401);

      /* Session-scoping key without a bearer configured => 503 on any transport. */
      assert(server_http_authorize(0, "", NULL, NULL, 1) == 503);
      assert(server_http_authorize(0, NULL, NULL, NULL, 1) == 503);
      assert(server_http_authorize(1, "", NULL, NULL, 1) == 503);
      /* With a bearer configured, the session key alone doesn't block UDS. */
      assert(server_http_authorize(0, "secret", NULL, NULL, 1) == 0);
   }

   /* --- An enrolled device token is looked up by digest. `aimee launch
    *     --gateway` sends it session-bound, and the lookup must see the token
    *     itself: the live 1.1.4 Server refused every gateway request from an
    *     enrolled client with 401 because the bound form is not 64 chars. --- */
   {
      const char *dev = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
      char got[65];
      assert(server_http_presented_device_token(dev, got, sizeof(got)) == 1);
      assert(strcmp(got, dev) == 0);
      char bound[160];
      snprintf(bound, sizeof(bound), "%s.aimee-session.fedcba9876543210fedcba9876543210", dev);
      assert(server_http_presented_device_token(bound, got, sizeof(got)) == 1);
      assert(strcmp(got, dev) == 0);
      /* Not a device token: wrong length, malformed binding, absent. */
      assert(server_http_presented_device_token("short", got, sizeof(got)) == 0 && !got[0]);
      snprintf(bound, sizeof(bound), "%s.aimee-session.NOTHEX", dev);
      assert(server_http_presented_device_token(bound, got, sizeof(got)) == 0 && !got[0]);
      assert(server_http_presented_device_token(NULL, got, sizeof(got)) == 0 && !got[0]);
      /* A longer credential is not cut down to a device-token length. */
      snprintf(bound, sizeof(bound), "%sXYZ", dev);
      assert(server_http_presented_device_token(bound, got, sizeof(got)) == 0 && !got[0]);
   }

   /* --- API primaries are operator/random Vault credentials, never a published
    *     value with hidden special capabilities. Enrollment remains additive. --- */
   {
      const char *PRIMARY = "unit-test-random-primary";
      const char *enrolled[] = {"wizard-user-token"};
      server_http_set_bearer_extra(enrolled, 1);
      int bootstrap_only = -1;
      assert(server_http_authorize_enrolled_request(1, PRIMARY, "Bearer unit-test-random-primary",
                                                    NULL, 0, &bootstrap_only) == 0);
      assert(bootstrap_only == 0);
      assert(server_http_authorize_enrolled_request(1, PRIMARY, "Bearer wizard-user-token", NULL, 0,
                                                    &bootstrap_only) == 0);
      assert(bootstrap_only == 0);
      server_http_set_bearer_extra(NULL, 0);

      uint32_t primary_caps =
          server_http_effective_conn_caps(1, PRIMARY, SERVER_REMOTE_WRITES_OFF, 1, 0);
      assert((primary_caps & CAP_SESSION_ADMIN) == 0);
      assert((primary_caps & CAP_DELEGATE) == 0);
      assert(server_http_route_allowed_caps(1, CAPS_AUTHENTICATED, "POST", "/v1/api/enroll_bearer",
                                            SERVER_REMOTE_WRITES_OFF) == 1);
      assert(server_http_route_allowed_caps(1, CAPS_READ_ONLY | CAP_DELEGATE, "POST",
                                            "/v1/cert/sign", SERVER_REMOTE_WRITES_OFF) == 1);
      assert((server_http_enrollment_caps(CAPS_READ_ONLY, 1, 0, 1, "deployment-token", "POST",
                                          "/v1/cert/sign") &
              CAP_DELEGATE) != 0);
      assert(server_http_enrollment_caps(CAPS_READ_ONLY, 1, 0, 0, "deployment-token", "POST",
                                         "/v1/cert/sign") == CAPS_READ_ONLY);
      assert(server_http_enrollment_caps(CAPS_READ_ONLY, 1, 0, 1, "scope:read", "POST",
                                         "/v1/cert/sign") == CAPS_READ_ONLY);
      assert((server_http_enrollment_caps(CAPS_READ_ONLY, 1, 0, 1, "deployment-token", "POST",
                                          "/v1/api/enroll_bearer") &
              CAP_SESSION_ADMIN) != 0);
   }

   /* --- P5-B3b dedicated management transport classification. The two
    *     nonce/status routes have no generic cert/bearer fallback, while a
    *     management-profile leaf cannot escape onto any other route. --- */
   {
      assert(server_http_management_auth("POST", "/v1/management/challenge", 1, 1, 1,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_ALLOW);
      assert(server_http_management_auth("GET", "/v1/management/health", 1, 1, 1,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_ALLOW);
      assert(server_http_management_auth("GET", "/v1/management/health", 1, 0, 0, NULL) ==
             SERVER_HTTP_MANAGEMENT_DENY);
      assert(server_http_management_auth("GET", "/v1/management/health", 1, 1, 0,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_DENY);
      assert(server_http_management_auth("GET", "/v1/management/health", 1, 1, 1,
                                         "generic-client") == SERVER_HTTP_MANAGEMENT_DENY);
      assert(server_http_management_auth("GET", "/v1/health", 1, 1, 1, "p5-kb-management") ==
             SERVER_HTTP_MANAGEMENT_DENY);
      assert(server_http_management_auth("POST", "/v1/management/action", 1, 1, 1,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_ALLOW);
      assert(server_http_management_auth("POST", "/v1/management/action/challenge", 1, 1, 1,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_ALLOW);
      assert(server_http_management_auth("POST", "/v1/management/read/challenge", 1, 1, 1,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_ALLOW);
      assert(server_http_management_auth("GET", "/v1/management/read/agents", 1, 1, 1,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_ALLOW);
      assert(server_http_management_auth("POST", "/v1/management/read/config/challenge", 1, 1, 1,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_ALLOW);
      assert(server_http_management_auth("GET", "/v1/management/read/config", 1, 1, 1,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_ALLOW);
      assert(server_http_management_auth("GET", "/v1/health", 0, 1, 0, "generic-client") ==
             SERVER_HTTP_MANAGEMENT_NOT_APPLICABLE);
      assert(server_http_management_auth("POST", "/v1/management/health", 1, 1, 1,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_DENY);
      /* Cross-lane denial is unconditional: neither the exact management leaf
       * on data TLS nor a bearer/UDS request can reach these handlers. */
      assert(server_http_management_auth("POST", "/v1/management/challenge", 0, 1, 1,
                                         "p5-kb-management") == SERVER_HTTP_MANAGEMENT_DENY);
      assert(server_http_management_auth("GET", "/v1/management/health", 0, 0, 0, NULL) ==
             SERVER_HTTP_MANAGEMENT_DENY);
      assert(server_http_management_auth("GET", "/v1/health", 0, 1, 1, "p5-kb-management") ==
             SERVER_HTTP_MANAGEMENT_DENY);
   }

   /* --- Dedicated management environment packet and bind policy. --- */
   {
      static const char *const vars[] = {
          "AIMEE_SERVER_MGMT_BIND",
          "AIMEE_SERVER_MGMT_PORT",
          "AIMEE_SERVER_MGMT_TLS_CERT",
          "AIMEE_SERVER_MGMT_TLS_KEY", /* forbidden legacy path input */
          "AIMEE_SERVER_MGMT_CLIENT_CA",
          "AIMEE_SERVER_ID",
          "AIMEE_MGMT_STATUS_KEY_ID",
          "AIMEE_MGMT_STATUS_PUBLIC_KEY",
          "AIMEE_SERVER_MGMT_STATUS_ENDPOINT",
          "AIMEE_SERVER_MGMT_STATUS_CA_FILE",
          "AIMEE_SERVER_MGMT_STATUS_LEAF_PIN",
          "AIMEE_SERVER_MGMT_STATUS_SECONDARY_LEAF_PIN",
          "AIMEE_SERVER_MGMT_STATUS_CLIENT_CERT",
          "AIMEE_SERVER_MGMT_STATUS_CLIENT_KEY", /* forbidden legacy path input */
          "AIMEE_SERVER_MGMT_ISSUER",
          "AIMEE_SERVER_MGMT_JWKS_TRUST_BUNDLE",
      };
      for (size_t i = 0; i < sizeof(vars) / sizeof(vars[0]); i++)
         unsetenv(vars[i]);
      runtime_secret_remove("AIMEE_SERVER_MGMT_TLS_PRIVATE_KEY");
      runtime_secret_remove("AIMEE_SERVER_MGMT_STATUS_CLIENT_PRIVATE_KEY");
      server_http_management_config_t mc;
      assert(server_http_management_config_from_env(&mc) == 0 && !mc.enabled);
      uint32_t bind_addr = 0;
      assert(server_http_management_bind_addr("127.0.0.1", &bind_addr) == 0);
      assert(bind_addr == htonl(INADDR_LOOPBACK));
      assert(server_http_management_bind_addr("0.0.0.0", &bind_addr) == -1);
      assert(server_http_management_bind_addr("255.255.255.255", &bind_addr) == -1);
      assert(server_http_management_bind_addr("169.254.1.1", &bind_addr) == -1);
      assert(server_http_management_bind_addr("224.0.0.1", &bind_addr) == -1);
      assert(server_http_management_bind_addr("127.000.0.1", &bind_addr) == -1);
      assert(server_http_management_bind_addr("localhost", &bind_addr) == -1);
      assert(server_http_management_bind_addr("::1", &bind_addr) == -1);
      assert(server_http_management_bind_addr(NULL, &bind_addr) == -1);
      assert(server_http_management_bind_addr("127.0.0.1", NULL) == -1);

      setenv("AIMEE_SERVER_MGMT_BIND", "127.0.0.1", 1);
      assert(server_http_management_config_from_env(&mc) == -1); /* partial */
      setenv("AIMEE_SERVER_MGMT_PORT", "9443", 1);
      setenv("AIMEE_SERVER_MGMT_TLS_CERT", "/etc/aimee/management/server.pem", 1);
      setenv("AIMEE_SERVER_MGMT_CLIENT_CA", "/etc/aimee/management/client-ca.pem", 1);
      assert(runtime_secret_store("AIMEE_SERVER_MGMT_TLS_PRIVATE_KEY", "server-key-pem") == 0);
      setenv("AIMEE_SERVER_ID", "p5b3c-server", 1);
      setenv("AIMEE_MGMT_STATUS_KEY_ID", "status-v1", 1);
      setenv("AIMEE_MGMT_STATUS_PUBLIC_KEY",
             "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", 1);
      setenv("AIMEE_SERVER_MGMT_STATUS_ENDPOINT", "https://kb.test", 1);
      setenv("AIMEE_SERVER_MGMT_STATUS_CA_FILE", "/etc/aimee/management/kb-ca.pem", 1);
      setenv("AIMEE_SERVER_MGMT_STATUS_LEAF_PIN",
             "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", 1);
      setenv("AIMEE_SERVER_MGMT_STATUS_CLIENT_CERT", "/etc/aimee/management/client.pem", 1);
      assert(runtime_secret_store("AIMEE_SERVER_MGMT_STATUS_CLIENT_PRIVATE_KEY",
                                  "status-client-key-pem") == 0);
      setenv("AIMEE_SERVER_MGMT_ISSUER", "https://kb.test", 1);
      setenv("AIMEE_SERVER_MGMT_JWKS_TRUST_BUNDLE", "/etc/aimee/management/jwks-roots.pem", 1);
      assert(server_http_management_config_from_env(&mc) == 0 && mc.enabled && mc.port == 9443);
      assert(strcmp(mc.bind, "127.0.0.1") == 0);
      assert(strcmp(mc.cert, "/etc/aimee/management/server.pem") == 0);
      assert(strcmp(mc.status_endpoint, "https://kb.test") == 0);
      unsetenv("AIMEE_SERVER_MGMT_BIND");
      assert(server_http_management_config_from_env(&mc) == 0 && mc.enabled);
      assert(strcmp(mc.bind, "127.0.0.1") == 0);
      setenv("AIMEE_SERVER_MGMT_BIND", "127.0.0.1", 1);

      const char *bad_ports[] = {"", "0", "09443", "+9443", "65536", "9443x"};
      for (size_t i = 0; i < sizeof(bad_ports) / sizeof(bad_ports[0]); i++)
      {
         setenv("AIMEE_SERVER_MGMT_PORT", bad_ports[i], 1);
         assert(server_http_management_config_from_env(&mc) == -1);
      }
      setenv("AIMEE_SERVER_MGMT_PORT", "9443", 1);
      setenv("AIMEE_SERVER_MGMT_TLS_KEY", "/etc/aimee/management/server.key", 1);
      assert(server_http_management_config_from_env(&mc) == -1);
      unsetenv("AIMEE_SERVER_MGMT_TLS_KEY");
      setenv("AIMEE_SERVER_MGMT_STATUS_CLIENT_KEY", "/etc/aimee/management/client.key", 1);
      assert(server_http_management_config_from_env(&mc) == -1);
      unsetenv("AIMEE_SERVER_MGMT_STATUS_CLIENT_KEY");
      setenv("AIMEE_SERVER_MGMT_STATUS_ENDPOINT", "https://kb.test/v1/management/status", 1);
      assert(server_http_management_config_from_env(&mc) == -1);
      setenv("AIMEE_SERVER_MGMT_STATUS_ENDPOINT", "https://kb.test", 1);
      setenv("AIMEE_SERVER_ID", "bad/server", 1);
      assert(server_http_management_config_from_env(&mc) == -1);
      setenv("AIMEE_SERVER_ID", "p5b3c-server", 1);
      setenv("AIMEE_MGMT_STATUS_PUBLIC_KEY",
             "A123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef", 1);
      assert(server_http_management_config_from_env(&mc) == -1);
      for (size_t i = 0; i < sizeof(vars) / sizeof(vars[0]); i++)
         unsetenv(vars[i]);
      runtime_secret_remove("AIMEE_SERVER_MGMT_TLS_PRIVATE_KEY");
      runtime_secret_remove("AIMEE_SERVER_MGMT_STATUS_CLIENT_PRIVATE_KEY");
   }

   /* --- Management requests use one exact, bodyless HTTP/1.1 frame. --- */
   {
      const char challenge[] = "POST /v1/management/challenge HTTP/1.1\r\nHost: server.test\r\n"
                               "Content-Type: application/json\r\nContent-Length: 0\r\n"
                               "Connection: keep-alive\r\n\r\n";
      const char health[] = "GET /v1/management/health HTTP/1.1\r\nHost: server.test\r\n"
                            "X-Aimee-Management-Status: staple\r\n"
                            "Content-Type: application/json\r\nContent-Length: 0\r\n"
                            "Connection: keep-alive\r\n\r\n";
      const char action_challenge[] =
          "POST /v1/management/action/challenge HTTP/1.1\r\nHost: server.test\r\n"
          "Content-Type: application/json\r\nContent-Length: 0\r\nConnection: keep-alive\r\n\r\n";
      const char action[] =
          "POST /v1/management/action HTTP/1.1\r\nHost: server.test\r\n"
          "Content-Type: application/json\r\nContent-Length: 42\r\nConnection: close\r\n"
          "Authorization: Bearer token\r\nX-Aimee-Management-Status: staple\r\n\r\n";
      const char read_challenge[] =
          "POST /v1/management/read/challenge HTTP/1.1\r\nHost: server.test\r\n"
          "Content-Type: application/json\r\nContent-Length: 0\r\nConnection: keep-alive\r\n\r\n";
      const char read_agents[] =
          "GET /v1/management/read/agents HTTP/1.1\r\nHost: server.test\r\n"
          "Content-Length: 0\r\nConnection: close\r\nAuthorization: Bearer token\r\n"
          "X-Aimee-Management-Status: staple\r\n\r\n";
      assert(server_http_management_framing_valid("POST", "/v1/management/challenge", challenge,
                                                  strlen(challenge)) == 1);
      assert(server_http_management_framing_valid("GET", "/v1/management/health", health,
                                                  strlen(health)) == 1);
      assert(server_http_management_action_framing_valid("POST", "/v1/management/action/challenge",
                                                         action_challenge,
                                                         strlen(action_challenge)) == 1);
      assert(server_http_management_action_framing_valid("POST", "/v1/management/action", action,
                                                         strlen(action)) == 1);
      assert(server_http_management_read_framing_valid("POST", "/v1/management/read/challenge",
                                                       read_challenge,
                                                       strlen(read_challenge)) == 1);
      assert(server_http_management_read_framing_valid("GET", "/v1/management/read/agents",
                                                       read_agents, strlen(read_agents)) == 1);
      const char read_config_challenge[] =
          "POST /v1/management/read/config/challenge HTTP/1.1\r\nHost: server.test\r\n"
          "Content-Type: application/json\r\nContent-Length: 0\r\nConnection: keep-alive\r\n\r\n";
      const char read_config[] = "GET /v1/management/read/config HTTP/1.1\r\nHost: server.test\r\n"
                                 "Authorization: Bearer token\r\nX-Aimee-Management-Status: {}\r\n"
                                 "Content-Length: 0\r\nConnection: close\r\n\r\n";
      assert(server_http_management_read_framing_valid(
                 "POST", "/v1/management/read/config/challenge", read_config_challenge,
                 strlen(read_config_challenge)) == 1);
      assert(server_http_management_read_framing_valid("GET", "/v1/management/read/config",
                                                       read_config, strlen(read_config)) == 1);
      char read_with_type[1024];
      snprintf(read_with_type, sizeof(read_with_type), "%.*sContent-Type: application/json\r\n\r\n",
               (int)(strlen(read_agents) - 2), read_agents);
      assert(!server_http_management_read_framing_valid("GET", "/v1/management/read/agents",
                                                        read_with_type, strlen(read_with_type)));
      const char read_empty_length[] =
          "POST /v1/management/read/challenge HTTP/1.1\r\nHost: server.test\r\n"
          "Content-Type: application/json\r\nContent-Length: \r\n"
          "Connection: keep-alive\r\n\r\n";
      const char read_bad_length[] =
          "POST /v1/management/read/challenge HTTP/1.1\r\nHost: server.test\r\n"
          "Content-Type: application/json\r\nContent-Length: +0\r\n"
          "Connection: keep-alive\r\n\r\n";
      const char read_overflow_length[] =
          "POST /v1/management/read/challenge HTTP/1.1\r\nHost: server.test\r\n"
          "Content-Type: application/json\r\nContent-Length: 184467440737095516160\r\n"
          "Connection: keep-alive\r\n\r\n";
      assert(!server_http_management_read_framing_valid(
          "POST", "/v1/management/read/challenge", read_empty_length, strlen(read_empty_length)));
      assert(!server_http_management_read_framing_valid("POST", "/v1/management/read/challenge",
                                                        read_bad_length, strlen(read_bad_length)));
      assert(!server_http_management_read_framing_valid("POST", "/v1/management/read/challenge",
                                                        read_overflow_length,
                                                        strlen(read_overflow_length)));
      const char closing_challenge[] =
          "POST /v1/management/action/challenge HTTP/1.1\r\nHost: server.test\r\n"
          "Content-Type: application/json\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
      assert(!server_http_management_action_framing_valid(
          "POST", "/v1/management/action/challenge", closing_challenge, strlen(closing_challenge)));
      char duplicate_auth[1024];
      snprintf(duplicate_auth, sizeof(duplicate_auth), "%.*sAuthorization: Bearer second\r\n\r\n",
               (int)(strlen(action) - 2), action);
      assert(!server_http_management_action_framing_valid("POST", "/v1/management/action",
                                                          duplicate_auth, strlen(duplicate_auth)));
      const char duplicate[] = "GET /v1/management/health HTTP/1.1\r\nContent-Length: 0\r\n"
                               "Content-Length: 0\r\n\r\n";
      const char duplicate_status[] =
          "GET /v1/management/health HTTP/1.1\r\nHost: x\r\n"
          "X-Aimee-Management-Status: one\r\nX-Aimee-Management-Status: two\r\n"
          "Content-Type: application/json\r\nContent-Length: 0\r\nConnection: keep-alive\r\n\r\n";
      const char transfer[] = "GET /v1/management/health HTTP/1.1\r\nTransfer-Encoding: chunked\r\n"
                              "Content-Length: 0\r\n\r\n";
      const char expect[] = "GET /v1/management/health HTTP/1.1\r\nExpect: 100-continue\r\n"
                            "Content-Length: 0\r\n\r\n";
      const char upgrade[] = "GET /v1/management/health HTTP/1.1\r\nUpgrade: websocket\r\n"
                             "Content-Length: 0\r\n\r\n";
      const char connection_upgrade[] =
          "GET /v1/management/health HTTP/1.1\r\nHost: x\r\n"
          "X-Aimee-Management-Status: staple\r\nContent-Type: application/json\r\n"
          "Content-Length: 0\r\nConnection: Upgrade\r\n\r\n";
      const char body[] = "POST /v1/management/challenge HTTP/1.1\r\nContent-Length: 1\r\n\r\nx";
      const char no_length[] = "GET /v1/management/health HTTP/1.1\r\nHost: x\r\n\r\n";
      const char query[] = "GET /v1/management/health?x=1 HTTP/1.1\r\nContent-Length: 0\r\n\r\n";
      const char lf[] = "GET /v1/management/health HTTP/1.1\nContent-Length: 0\n\n";
      assert(!server_http_management_framing_valid("GET", "/v1/management/health", duplicate,
                                                   strlen(duplicate)));
      assert(!server_http_management_framing_valid("GET", "/v1/management/health", duplicate_status,
                                                   strlen(duplicate_status)));
      assert(!server_http_management_framing_valid("GET", "/v1/management/health", transfer,
                                                   strlen(transfer)));
      assert(!server_http_management_framing_valid("GET", "/v1/management/health", expect,
                                                   strlen(expect)));
      assert(!server_http_management_framing_valid("GET", "/v1/management/health", upgrade,
                                                   strlen(upgrade)));
      assert(!server_http_management_framing_valid("GET", "/v1/management/health",
                                                   connection_upgrade, strlen(connection_upgrade)));
      assert(!server_http_management_framing_valid("POST", "/v1/management/challenge", body,
                                                   strlen(body)));
      assert(!server_http_management_framing_valid("GET", "/v1/management/health", no_length,
                                                   strlen(no_length)));
      assert(!server_http_management_framing_valid("GET", "/v1/management/health", query,
                                                   strlen(query)));
      assert(!server_http_management_framing_valid("GET", "/v1/management/health", lf, strlen(lf)));
      assert(!server_http_management_framing_valid("GET", "/v1/management/health", health,
                                                   strlen(health) - 1));
   }

   /* --- typed SSE framing: embedded newlines become repeated data: lines --- */
   {
      char frame[256];
      int n = server_http_sse_event_format("delta", "{\"a\":1}\n{\"b\":2}", frame, sizeof(frame));
      assert(n == (int)strlen("event: delta\ndata: {\"a\":1}\ndata: {\"b\":2}\n\n"));
      assert(strcmp(frame, "event: delta\ndata: {\"a\":1}\ndata: {\"b\":2}\n\n") == 0);
   }

   /* --- per-route capability matrix (pure helpers) --- */
   {
      const uint32_t scoped = CAPS_READ_ONLY & ~(uint32_t)CAP_CHAT;

      /* Public routes require no capabilities. */
      assert(server_http_route_caps("GET", "/v1/health") == 0);
      assert(server_http_route_caps("GET", "/v1/ready") == 0);
      assert(server_http_route_caps("GET", "/v1/version") == 0);
      assert(server_http_route_caps("GET", "/v1/capabilities") == 0);
      assert(server_http_route_caps("GET", "/v1/models") == 0);
      assert(server_http_route_caps("GET", "/v1/openapi.json") == 0);

      /* Each route's caps equal its NDJSON method twin. */
      assert(server_http_route_caps("GET", "/v1/rules") ==
             server_capability_for_method("rules.list"));
      assert(server_http_route_caps("POST", "/v1/memory/recall") ==
             server_capability_for_method("memory.recall"));
      assert(server_http_route_caps("POST", "/v1/chat/completions") ==
             server_capability_for_method("chat.send_stream"));
      /* Help is a narrow read endpoint. Keep generic MCP execution privileged:
       * the help handler force-selects get_help before dispatch. */
      assert(server_http_route_caps("POST", "/v1/help") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/help") ==
             server_capability_for_method("help.get"));
      assert(server_http_route_caps("POST", "/v1/mcp/call") == CAP_TOOL_EXECUTE);

      /* Destroying a memory is graded apart from writing one, the way
       * rules.delete is graded apart from rules.*: a grant that lets an agent
       * remember must not, by itself, let it forget. */
      assert(server_capability_for_method("memory.store") == CAP_MEMORY_WRITE);
      assert(server_capability_for_method("memory.delete") == CAP_MEMORY_ADMIN);
      assert(server_capability_for_method("memory.delete") !=
             server_capability_for_method("memory.store"));
      assert(server_http_route_caps("POST", "/v1/memory/delete") == CAP_MEMORY_ADMIN);
      assert(server_http_route_caps("POST", "/v1/console/memory") == CAP_MEMORY_ADMIN);
      assert(server_http_route_caps("POST", "/v1/console/memory/") == CAP_MEMORY_ADMIN);
      /* update overwrites content, so it must be a write — not the memory.*
       * read-prefix default it used to fall through to. */
      assert(server_capability_for_method("memory.update") == CAP_MEMORY_WRITE);
      assert(server_capability_for_method("memory.update") != CAP_MEMORY_READ);
      assert(server_capability_for_method("memory.correction_proposals") == CAP_MEMORY_READ);
      assert(server_capability_for_method("memory.review_correction") == CAP_MEMORY_WRITE);
      /* Mirrors the rules split this is modelled on. */
      assert(server_capability_for_method("rules.delete") == CAP_RULES_ADMIN);
      /* memory:admin must not leak into the read-only set, and must stay inside
       * the authenticated set (the operator can still administer their store). */
      assert((CAPS_READ_ONLY & CAP_MEMORY_ADMIN) == 0);
      assert((CAPS_READ_ONLY & CAP_DASHBOARD_READ) == 0);
      assert((CAPS_AUTHENTICATED & CAP_DASHBOARD_READ) == 0);
      assert((CAPS_AUTHENTICATED & CAP_MEMORY_ADMIN) == CAP_MEMORY_ADMIN);
      assert((CAPS_ALL & CAP_MEMORY_ADMIN) == CAP_MEMORY_ADMIN);

      /* Reads sit within the read-only set; compute requires CAP_CHAT. */
      assert((server_http_route_caps("GET", "/v1/rules") & ~CAPS_READ_ONLY) == 0);
      assert((server_http_route_caps("POST", "/v1/kb/search") & ~CAPS_READ_ONLY) == 0);
      assert(server_http_route_caps("POST", "/v1/embeddings") == CAP_CHAT);
      assert(server_http_route_caps("POST", "/v1/runs") == CAP_CHAT);
      assert(server_http_route_caps("POST", "/v1/runs/abc/stop") == CAP_CHAT);

      /* Session-persona: GET reads, POST mutates. */
      assert(server_http_route_caps("GET", "/v1/sessions/s1/persona") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/sessions/s1/persona") == CAP_SESSION_ADMIN);
      /* Run status / event reads are read-only. */
      assert(server_http_route_caps("GET", "/v1/runs/abc") == CAP_SESSION_READ);
      assert(server_http_route_caps("GET", "/v1/runs/abc/events") == CAP_SESSION_READ);
      /* Unrecognized routes require nothing (404 in the router, as before). */
      assert(server_http_route_caps("GET", "/v1/nope") == 0);

      /* Workspace resource plane: list/get are index:read; register/remove are
       * tool:execute. (workspace-resource-plane AC #4 — capability-gated routes.) */
      assert(server_http_route_caps("GET", "/v1/workspaces") == CAP_INDEX_READ);
      assert(server_http_route_caps("GET", "/v1/workspaces/%2Fhome%2Fme%2Fp") == CAP_INDEX_READ);
      assert(server_http_route_caps("POST", "/v1/workspaces") == CAP_TOOL_EXECUTE);
      assert(server_http_route_caps("DELETE", "/v1/workspaces/%2Fhome%2Fme%2Fp") ==
             CAP_TOOL_EXECUTE);

      /* A `mirror` registration is seeded by fetching the client's head from its
       * remote, so BOTH must survive the REST hop. This route forwarded only
       * --provider, so a mirror registration over REST was refused for a missing
       * --remote — and the reverse channel, which registers this way, had no
       * route to the sandboxed tier at all. */
      {
         const char *args[WS_ADD_FLAG_ARGS_MAX];
         int n = workspace_add_flag_args("mirror", "git@github.com:o/r.git", "abc123", args,
                                         WS_ADD_FLAG_ARGS_MAX);
         assert(n == 6);
         assert(strcmp(args[0], "--provider") == 0 && strcmp(args[1], "mirror") == 0);
         assert(strcmp(args[2], "--remote") == 0 && strcmp(args[3], "git@github.com:o/r.git") == 0);
         assert(strcmp(args[4], "--head") == 0 && strcmp(args[5], "abc123") == 0);

         /* Absent coordinates stay absent — `detached`/`shared` take neither, and
          * an empty --remote would be a worse error than no flag. */
         n = workspace_add_flag_args("detached", "", "", args, WS_ADD_FLAG_ARGS_MAX);
         assert(n == 2);
         assert(strcmp(args[0], "--provider") == 0 && strcmp(args[1], "detached") == 0);

         /* No provider, nothing to say. */
         assert(workspace_add_flag_args("", "r", "h", args, WS_ADD_FLAG_ARGS_MAX) == 0);
      }
      /* A read-scoped bearer (index:read only) satisfies the GETs but is denied
       * the writes; a write bearer (tool:execute) is allowed. The route gate is
       * (route_caps & conn_caps) == route_caps. */
      {
         uint32_t read_caps = CAP_INDEX_READ;
         uint32_t write_caps = CAP_TOOL_EXECUTE;
         uint32_t get_need = server_http_route_caps("GET", "/v1/workspaces");
         uint32_t post_need = server_http_route_caps("POST", "/v1/workspaces");
         uint32_t del_need = server_http_route_caps("DELETE", "/v1/workspaces/%2Fp");
         assert((get_need & read_caps) == get_need);    /* read bearer: GET allowed */
         assert((post_need & read_caps) != post_need);  /* read bearer: POST denied */
         assert((del_need & read_caps) != del_need);    /* read bearer: DELETE denied */
         assert((post_need & write_caps) == post_need); /* write bearer: POST allowed */
         assert((del_need & write_caps) == del_need);   /* write bearer: DELETE allowed */
      }
      /* The mutating workspace routes are NOT local-UDS-only — a detached client
       * registers/removes over TCP (gated by the write capability above). */
      assert(server_http_route_is_local_only("POST", "/v1/workspaces") == 0);
      assert(server_http_route_is_local_only("DELETE", "/v1/workspaces/%2Fp") == 0);

      /* INDEXING IS A DATA-PLANE WRITE. It was absent from g_v1_write_ops, so the
       * write-tier gate never saw it: on a clean install the same bearer got 403
       * on /v1/memory/store and 200 on /v1/index/ingest, and kb queued curator
       * work for the new project. Registration staying exempt while its ingest is
       * gated is exactly what §1.4 and Parts 2-4 of QUICKSTART promise, so the
       * pair is asserted together — they are easy to conflate, and conflating
       * them is how the gap got in. */
      assert(server_http_route_is_local_only("POST", "/v1/index/ingest") == 1);
      assert(server_http_route_is_local_only("POST", "/v1/console/memory") == 1);
      assert(server_http_route_is_local_only("POST", "/v1/console/memory/") == 1);
      /* The index READ family must stay ungated, or every query needs a grant. */
      assert(server_http_route_is_local_only("POST", "/v1/index/find") == 0);
      assert(server_http_route_is_local_only("POST", "/v1/index/deps") == 0);
      assert(server_http_route_is_local_only("POST", "/v1/memory/search") == 0);

      /* Detached-runner reverse channel: tool:execute, TCP-reachable (the
       * serving client drives it remotely). An unscoped TCP bearer holds
       * CAP_TOOL_EXECUTE (CAPS_AUTHENTICATED) so it is allowed; a scoped
       * read-only bearer is not. */
      assert(server_http_route_caps("POST", "/v1/runner/poll") == CAP_TOOL_EXECUTE);
      assert(server_http_route_caps("POST", "/v1/runner/respond") == CAP_TOOL_EXECUTE);
      assert(server_http_route_is_local_only("POST", "/v1/runner/poll") == 0);
      assert(server_http_route_is_local_only("POST", "/v1/runner/respond") == 0);
      assert(server_http_route_allowed(1, "unscoped-bearer", "POST", "/v1/runner/poll", 0) == 1);
      assert(server_http_route_allowed(1, "scope:project:a:secret", "POST", "/v1/runner/poll", 0) ==
             0);

      /* Connection effective caps by transport + bearer. */
      assert(server_http_conn_caps(0, NULL, 0) == CAPS_ALL);                /* UDS */
      assert(server_http_conn_caps(0, "scope:project:a:s", 0) == CAPS_ALL); /* UDS exempt */
      assert(server_http_conn_caps(1, NULL, 0) == CAPS_AUTHENTICATED);      /* unscoped */
      assert(server_http_conn_caps(1, "plain-token", 0) == CAPS_AUTHENTICATED);
      assert(server_http_conn_caps(1, "scope:project:alpha:s3cr3t", 0) == scoped);

      /* Scoped bearer: denied compute/write, allowed reads/queries. */
      const char *sb = "scope:project:alpha:s3cr3t";
      assert(server_http_route_allowed(1, sb, "POST", "/v1/chat/completions", 0) == 0);
      assert(server_http_route_allowed(1, sb, "POST", "/v1/embeddings", 0) == 0);
      assert(server_http_route_allowed(1, sb, "POST", "/v1/runs", 0) == 0);
      assert(server_http_route_allowed(1, sb, "POST", "/v1/runs/abc/stop", 0) == 0);
      assert(server_http_route_allowed(1, sb, "POST", "/v1/sessions/s1/persona", 0) == 0);
      assert(server_http_route_allowed(1, sb, "GET", "/v1/rules", 0) == 1);
      assert(server_http_route_allowed(1, sb, "POST", "/v1/memory/recall", 0) == 1);
      assert(server_http_route_allowed(1, sb, "GET", "/v1/runs/abc", 0) == 1);
      assert(server_http_route_allowed(1, sb, "GET", "/v1/runs/abc/events", 0) == 1);
      assert(server_http_route_allowed(1, sb, "GET", "/v1/health", 0) == 1);

      /* Unscoped bearer: read-capability routes (chat/runs are CAP_CHAT) are
       * reachable; privileged routes are gated by remote_writes (see below). */
      assert(server_http_route_allowed(1, NULL, "POST", "/v1/chat/completions", 0) == 1);
      assert(server_http_route_allowed(1, "plain-token", "POST", "/v1/runs", 0) == 1);
      /* persona set is CAP_SESSION_ADMIN (privileged) -> local-only at remote_writes=off. */
      assert(server_http_route_allowed(1, "plain-token", "POST", "/v1/sessions/s1/persona", 0) ==
             0);
      assert(server_http_route_allowed(1, "plain-token", "POST", "/v1/sessions/s1/persona",
                                       SERVER_REMOTE_WRITES_FULL) == 1);

      /* UDS is allowed everything. */
      assert(server_http_route_allowed(0, NULL, "POST", "/v1/chat/completions", 0) == 1);
      assert(server_http_route_allowed(0, sb, "POST", "/v1/sessions/s1/persona", 0) == 1);

      /* Privileged exec/control routes (delegate/cron/agent/provider/worktree/...)
       * are local-only over TCP unless remote_writes==full; data-plane writes need
       * only remote_writes>=data. Fail-closed at the default. */
      const char *exec_paths[] = {"/v1/delegate/launch",   "/v1/delegate/backend_exec",
                                  "/v1/roundtable/review", "/v1/cron/add",
                                  "/v1/model/add",         "/v1/worktree/gc",
                                  "/v1/catalog/refresh",   "/v1/api/disable"};
      for (size_t i = 0; i < sizeof(exec_paths) / sizeof(exec_paths[0]); i++)
      {
         assert(server_http_route_allowed(1, "plain", "POST", exec_paths[i],
                                          SERVER_REMOTE_WRITES_OFF) == 0);
         assert(server_http_route_allowed(1, "plain", "POST", exec_paths[i],
                                          SERVER_REMOTE_WRITES_DATA) == 0); /* data != full */
         assert(server_http_route_allowed(1, "plain", "POST", exec_paths[i],
                                          SERVER_REMOTE_WRITES_FULL) == 1);
         assert(server_http_route_allowed(0, NULL, "POST", exec_paths[i],
                                          SERVER_REMOTE_WRITES_OFF) == 1); /* UDS always */
      }
      /* The mirror tier's client-diff upload is the workspace resource plane,
       * driven by a remote fs authority exactly like workspace.add and the
       * runner channel, so it is TCP-exempt. It needs tool:execute, so WITHOUT
       * the exemption the gate would demand remote_writes=full: at the default a
       * thin client could never upload, and the server would reconstruct a clean
       * checkout at head with the client's uncommitted work silently missing.
       *
       * The cap is derived from the row's op (the row passes 0, and
       * v1_route_caps_lookup prefers the op), which is why it reads as
       * tool:execute here despite the literal 0 in the table. */
      assert(server_http_route_caps("POST", "/v1/workspace/mirror-sync") == CAP_TOOL_EXECUTE);
      assert(server_http_route_allowed(1, "plain", "POST", "/v1/workspace/mirror-sync",
                                       SERVER_REMOTE_WRITES_OFF) == 1);
      /* The sibling it shares a plane with, for contrast. */
      assert(server_http_route_allowed(1, "plain", "POST", "/v1/workspaces",
                                       SERVER_REMOTE_WRITES_OFF) == 1);

      assert(server_http_route_caps("POST", "/v1/roundtable/review") == CAP_DELEGATE);
      assert(server_http_route_allowed(1, "scope:project:alpha:s3cr3t", "POST",
                                       "/v1/roundtable/review", SERVER_REMOTE_WRITES_FULL) == 0);
      /* The detached-workspace plane is exempt: reachable over TCP at remote_writes=off
       * (still cap-gated -> a scoped query-only bearer is still denied). */
      assert(server_http_route_allowed(1, "plain", "POST", "/v1/runner/poll", 0) == 1);
      /* primary select/clear inherit their method cap (CAP_SESSION_READ), not 0. */
      assert(server_http_route_caps("POST", "/v1/sessions/s1/primary") == CAP_SESSION_READ);
      assert(server_http_route_caps("DELETE", "/v1/sessions/s1/primary") == CAP_SESSION_READ);
      assert(server_http_route_allowed(1, "plain", "POST", "/v1/runner/respond", 0) == 1);
      assert(server_http_route_allowed(1, "plain", "POST", "/v1/workspaces", 0) == 1); /* add */
      assert(server_http_route_allowed(1, "plain", "DELETE", "/v1/workspaces/%2Ftmp", 0) == 1);
      assert(server_http_route_allowed(1, sb, "POST", "/v1/runner/poll", 0) ==
             0); /* scoped denied */
      assert(server_http_route_allowed(1, sb, "POST", "/v1/workspaces", 0) == 0);
      assert(server_http_route_allowed(1, sb, "DELETE", "/v1/workspaces/%2Ftmp", 0) == 0);
   }

   /* --- declarative route registry: capability rows --- */
   {
      /* Dashboard reads share one cap; persona/role-template mutations are admin. */
      assert(server_http_route_caps("GET", "/v1/agents") == CAP_DASHBOARD_READ);
      assert(server_http_route_caps("GET", "/v1/dashboard/memory") == CAP_DASHBOARD_READ);
      assert(server_http_route_caps("GET", "/v1/notes") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/kb/search") == CAP_INDEX_READ);
      assert(server_http_route_caps("GET", "/v1/personas/alice") == CAP_SESSION_READ);
      assert(server_http_route_caps("PUT", "/v1/personas/alice") == CAP_SESSION_ADMIN);
      assert(server_http_route_caps("DELETE", "/v1/personas/alice") == CAP_SESSION_ADMIN);
      assert(server_http_route_caps("POST", "/v1/personas") == CAP_SESSION_ADMIN);
      assert(server_http_route_caps("GET", "/v1/role_templates") == CAP_SESSION_READ);
      /* MCP startup is catalog introspection, not tool execution. Query-only
       * remote clients must be able to complete tools/list; mcp.call remains
       * separately gated by CAP_TOOL_EXECUTE. */
      assert(server_capability_for_method("mcp.tools_list") == CAP_SESSION_READ);
      assert(server_http_route_caps("GET", "/v1/mcp/tools_list") == CAP_SESSION_READ);
      assert(server_http_route_allowed_caps(1, CAPS_READ_ONLY, "GET", "/v1/mcp/tools_list",
                                            SERVER_REMOTE_WRITES_OFF) == 1);
      assert(server_capability_for_method("mcp.call") == CAP_TOOL_EXECUTE);
      assert(server_http_route_allowed_caps(1, CAPS_READ_ONLY, "POST", "/v1/mcp/call",
                                            SERVER_REMOTE_WRITES_OFF) == 0);
      assert(server_http_route_caps("DELETE", "/v1/role_templates/qa") == CAP_SESSION_ADMIN);
      assert(server_http_route_caps("GET", "/v1/roundtables") == CAP_SESSION_READ);
      assert(server_http_route_caps("PUT", "/v1/roundtables/default") == CAP_SESSION_ADMIN);
      assert(server_http_route_caps("DELETE", "/v1/roundtables/default") == CAP_SESSION_ADMIN);
      assert(server_http_route_caps("POST", "/v1/roundtables/active") == CAP_SESSION_ADMIN);
      /* With no bootstrap record at all, the gate keeps its historical shape. */
      assert(route_roundtable_mutation_authorized("webuser:admin") == 1);
      assert(route_roundtable_mutation_authorized("webuser:") == 0);
      assert(route_roundtable_mutation_authorized("webuser:alice") == 0);
      assert(route_roundtable_mutation_authorized("uid:1000") == 0);
      assert(route_roundtable_mutation_authorized("cert:operator") == 0);
      assert(route_roundtable_mutation_authorized(NULL) == 0);

      /* Once setup replaces the generated bootstrap login, THAT account is the
       * appliance administrator. Hardcoding "admin" locked the real operator out
       * of every roundtable policy mutation on their own appliance — creating a
       * preset, and "save as default" (POST /v1/roundtables/active) — while the
       * browser only reported "administrator access required". */
      {
         char wc[512];
         snprintf(wc, sizeof(wc), "%s/webchat", config_default_dir());
         assert(mkdir(wc, 0700) == 0 || errno == EEXIST);
         char marker[600];
         snprintf(marker, sizeof(marker), "%s/bootstrap-replaced", wc);
         FILE *mf = fopen(marker, "w");
         assert(mf);
         fputs("virant\n", mf);
         fclose(mf);

         assert(route_roundtable_mutation_authorized("webuser:virant") == 1);
         /* and the pre-replacement name is no longer privileged */
         assert(route_roundtable_mutation_authorized("webuser:admin") == 0);
         assert(route_roundtable_mutation_authorized("webuser:alice") == 0);
         assert(route_roundtable_mutation_authorized("uid:0") == 0);
         unlink(marker);

         /* Before replacement, the recorded bootstrap account governs. The file
          * is "<explicit|generated>:<name>". */
         char bu[600];
         snprintf(bu, sizeof(bu), "%s/bootstrap-user", wc);
         FILE *bf = fopen(bu, "w");
         assert(bf);
         fputs("generated:aimee-0123456789ab\n", bf);
         fclose(bf);
         assert(route_roundtable_mutation_authorized("webuser:aimee-0123456789ab") == 1);
         assert(route_roundtable_mutation_authorized("webuser:admin") == 0);
         unlink(bu);
      }
      /* An unset roundtable.default does not mean "no active panel": resolution
       * falls back to the preset literally named "default", which is the one the
       * image seeds. The list used to report active:"" for every entry, so the
       * Roundtable tab showed nothing selected while reviews were in fact
       * resolving through that preset — and "save as default" appeared to do
       * nothing even when it succeeded. */
      {
         char rtdir[512];
         snprintf(rtdir, sizeof(rtdir), "%s/roundtables", config_default_dir());
         assert(mkdir(rtdir, 0700) == 0 || errno == EEXIST);
         char seeded[600];
         snprintf(seeded, sizeof(seeded), "%s/default.json", rtdir);
         FILE *sf = fopen(seeded, "w");
         assert(sf);
         fputs(
             "{\"name\":\"default\",\"seats\":[{\"model\":\"$random\",\"persona\":\"reviewer\"}]}",
             sf);
         fclose(sf);

         char list_resp[4096];
         int list_st = route_roundtables_list(list_resp, sizeof(list_resp));
         assert(list_st == 200);
         assert(strstr(list_resp, "\"active\":\"default\"") != NULL);
         unlink(seeded);
      }
      assert(roundtable_policy_config_key("roundtable.default") == 1);
      assert(roundtable_policy_config_key("roundtable.require_evidence") == 1);
      assert(roundtable_policy_config_key("autonomy.concurrency") == 0);
      assert(roundtable_policy_config_key(NULL) == 0);
      char roundtable_resp[512];
      const char *agent_attempt = "{\"seats\":[{\"model\":\"codex\"}]}";
      int roundtable_st =
          server_http_route("PUT", "/v1/roundtables/agent-attempt", agent_attempt,
                            (int)strlen(agent_attempt), roundtable_resp, sizeof(roundtable_resp));
      assert(roundtable_st == 403);
      assert(strstr(roundtable_resp, "authenticated appliance administrator") != NULL);
      const char *config_attempt = "{\"key\":\"roundtable.default\",\"value\":\"agent-choice\"}";
      roundtable_st =
          server_http_route("POST", "/v1/config/set", config_attempt, (int)strlen(config_attempt),
                            roundtable_resp, sizeof(roundtable_resp));
      assert(roundtable_st == 403);
      assert(strstr(roundtable_resp, "authenticated appliance administrator") != NULL);
      /* Proposals read surfaces: the timeline + proposal-markdown reads share the
       * dashboard-read cap (ownership is enforced in-handler, not by the route cap),
       * while the operator "list all items" view requires CAP_WORKFLOW_ADMIN. The
       * /all exact row must win over the /<id> prefix row (else "all" is parsed as a
       * work-item id under CAP_DASHBOARD_READ). */
      assert(server_http_route_caps("GET", "/v1/workflow/items/wi_x/events") == CAP_DASHBOARD_READ);
      assert(server_http_route_caps("GET", "/v1/workflow/items/wi_x/proposal") ==
             CAP_DASHBOARD_READ);
      assert(server_http_route_caps("GET", "/v1/workflow/items/all") == CAP_WORKFLOW_ADMIN);
      assert(server_http_route_caps("GET", "/v1/workflow/items/wi_x") == CAP_DASHBOARD_READ);
      /* Lifecycle mutations: route cap admits owners (CAP_DASHBOARD_READ); the
       * handler re-checks owner-or-operator. The suffix rows must win over the bare
       * /<id> row, and DELETE /<id> is distinct from GET /<id> by verb. */
      assert(server_http_route_caps("POST", "/v1/workflow/items/wi_x/pause") == CAP_DASHBOARD_READ);
      assert(server_http_route_caps("POST", "/v1/workflow/items/wi_x/resume") ==
             CAP_DASHBOARD_READ);
      assert(server_http_route_caps("POST", "/v1/workflow/items/wi_x/stop") == CAP_DASHBOARD_READ);
      assert(server_http_route_caps("DELETE", "/v1/workflow/items/wi_x") == CAP_DASHBOARD_READ);
      /* Composer project-file browser (read-only). */
      assert(server_http_route_caps("GET", "/v1/workflow/repo/tree") == CAP_DASHBOARD_READ);
      assert(server_http_route_caps("GET", "/v1/workflow/repo/file") == CAP_DASHBOARD_READ);
      /* Presence is session-scoped; the streaming routes carry caps too. */
      assert(server_http_route_caps("GET", "/v1/sessions") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/sessions/list") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/sessions/s1/attach") == CAP_SESSION_READ);
      assert(server_http_route_caps("GET", "/v1/sessions/s1/events") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/chat/stream") ==
             server_capability_for_method("chat.send_stream"));
      /* Verb is part of the match: a wrong-verb path is unrecognized. */
      assert(server_http_route_caps("PUT", "/v1/health") == 0);
      assert(server_http_route_caps("POST", "/v1/agents") == 0);
      /* The dynamic <id> is exactly one segment: a deeper path with no known
       * suffix matches nothing. */
      assert(server_http_route_caps("GET", "/v1/runs/a/b") == 0);

      /* Code-index read family (P1): each route inherits its NDJSON twin's cap
       * (index.* -> CAP_INDEX_READ) and stays within the read-only set. */
      assert(server_http_route_caps("POST", "/v1/index/find") ==
             server_capability_for_method("index.find"));
      assert(server_http_route_caps("POST", "/v1/index/find") == CAP_INDEX_READ);
      assert(server_http_route_caps("POST", "/v1/index/list") == CAP_INDEX_READ);
      assert(server_http_route_caps("POST", "/v1/index/structure") == CAP_INDEX_READ);
      assert(server_http_route_caps("POST", "/v1/index/find_callers") == CAP_INDEX_READ);
      assert(server_http_route_caps("POST", "/v1/index/blast_radius") == CAP_INDEX_READ);
      assert((server_http_route_caps("POST", "/v1/index/find") & ~CAPS_READ_ONLY) == 0);
      /* Wrong verb / unknown index sub-resource does not match. */
      assert(server_http_route_caps("GET", "/v1/index/find") == 0);
      assert(server_http_route_caps("POST", "/v1/index/nonesuch") == 0);
      /* index.scan is now first-class but async (rh_dispatch_op_async); it still
       * inherits its op twin's capability via the route gate. */
      assert(server_http_route_caps("POST", "/v1/index/scan") ==
             server_capability_for_method("index.scan"));
      /* Other long-running methods routed async are likewise op-cap-gated. */
      assert(server_http_route_caps("POST", "/v1/kb/build") ==
             server_capability_for_method("kb.build"));
      assert(server_http_route_caps("POST", "/v1/eval/run") ==
             server_capability_for_method("eval.run"));
      assert(server_http_route_caps("POST", "/v1/graph/sync_code") ==
             server_capability_for_method("graph.sync_code"));

      /* Skill + work read families (P1): session-read, from their op twins. */
      assert(server_http_route_caps("GET", "/v1/skills") ==
             server_capability_for_method("skill.list"));
      assert(server_http_route_caps("GET", "/v1/skills") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/skills/show") == CAP_SESSION_READ);
      assert(server_http_route_caps("GET", "/v1/skills/show") == 0);

      /* HUD + trajectory read families (P1): session-read, from their op twins. */
      assert(server_http_route_caps("GET", "/v1/hud") ==
             server_capability_for_method("hud.status"));
      assert(server_http_route_caps("GET", "/v1/hud") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/trajectory/export") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/hud") == 0);

      /* Toolset / collab-rule / wm / attempt / aux read families (P1). */
      assert(server_http_route_caps("GET", "/v1/toolsets") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/toolsets/show") == CAP_SESSION_READ);
      assert(server_http_route_caps("GET", "/v1/collab_rules") ==
             server_capability_for_method("collab_rules.list"));
      assert(server_http_route_caps("GET", "/v1/collab_rules") == CAP_RULES_READ);
      assert(server_http_route_caps("GET", "/v1/collab_rules/active") == CAP_RULES_READ);
      assert(server_http_route_caps("POST", "/v1/wm/list") == CAP_SESSION_READ);
      assert(server_http_route_caps("POST", "/v1/attempts/list") == CAP_SESSION_READ);
      assert(server_http_route_caps("GET", "/v1/aux/config") == CAP_SESSION_READ);
      /* Wrong verb does not match. */
      assert(server_http_route_caps("POST", "/v1/toolsets") == 0);
      assert(server_http_route_caps("GET", "/v1/wm/list") == 0);

      /* Memory read family (P1): memory.* reads -> CAP_MEMORY_READ. */
      assert(server_http_route_caps("POST", "/v1/memory/search") ==
             server_capability_for_method("memory.search"));
      assert(server_http_route_caps("POST", "/v1/learning/approaches") == CAP_MEMORY_READ);
      assert(server_capability_for_method("learning.approaches") == CAP_MEMORY_READ);
      assert(server_http_route_caps("POST", "/v1/memory/search") == CAP_MEMORY_READ);
      assert(server_http_route_caps("POST", "/v1/memory/list") == CAP_MEMORY_READ);
      assert(server_http_route_caps("GET", "/v1/memory/stats") == CAP_MEMORY_READ);
      assert(server_http_route_caps("POST", "/v1/memory/get") == CAP_MEMORY_READ);
      assert(server_http_route_caps("GET", "/v1/memory/read") == CAP_MEMORY_READ);
      /* The existing recall route is unchanged. */
      assert(server_http_route_caps("POST", "/v1/memory/recall") ==
             server_capability_for_method("memory.recall"));
   }

   /* --- data-write families default to local-UDS-only (P1) --- */
   {
      const char *sb = "scope:project:alpha:s3cr3t";
      /* Caps still derive from the op for the local path. */
      assert(server_http_route_caps("POST", "/v1/memory/store") == CAP_MEMORY_WRITE);

      /* Mutating routes are allowed on UDS (is_tcp == 0) ... */
      assert(server_http_route_allowed(0, NULL, "POST", "/v1/memory/store", 0) == 1);
      /* ... but not over TCP at the default, regardless of bearer (unscoped or scoped). */
      assert(server_http_route_allowed(1, NULL, "POST", "/v1/memory/store", 0) == 0);
      assert(server_http_route_allowed(1, "plain-token", "POST", "/v1/memory/store", 0) == 0);
      assert(server_http_route_allowed(1, sb, "POST", "/v1/memory/store", 0) == 0);
      /* Read routes are unaffected: still reachable over TCP. */
      assert(server_http_route_allowed(1, NULL, "POST", "/v1/memory/search", 0) == 1);

      /* Later write batches: session + rules/collab-rules + skill mutations, all
       * UDS-only at the default remote_writes=off. */
      const char *write_paths[] = {
          "/v1/wm/set", "/v1/attempts/record", "/v1/rules/delete", "/v1/collab_rules/approve",
          "/v1/collab_rules/reject", "/v1/collab_rules/retire", "/v1/skills/create",
          "/v1/skills/edit", "/v1/skills/archive", "/v1/skills/pin",
          /* Typed-fact correction surface (§3 / §4). These are
           * data-plane writes; listing them here is what puts them
           * behind the write-tier gate rather than leaving them
           * reachable by anyone holding the shared bearer. */
          "/v1/facts/retract", "/v1/entities/merge", "/v1/entities/unmerge"};
      for (size_t i = 0; i < sizeof(write_paths) / sizeof(write_paths[0]); i++)
      {
         assert(server_http_route_allowed(0, NULL, "POST", write_paths[i], 0) == 1); /* UDS ok */
         assert(server_http_route_allowed(1, NULL, "POST", write_paths[i], 0) == 0); /* TCP deny */
         assert(server_http_route_allowed(1, sb, "POST", write_paths[i], 0) == 0); /* scoped deny */
         assert(server_http_route_allowed(1, "plain", "POST", write_paths[i], 0) ==
                0); /* unscoped deny */
      }
      /* Caps still derive from the op for the local path. */
      assert(server_http_route_caps("POST", "/v1/rules/delete") == CAP_RULES_ADMIN);
      assert(server_http_route_caps("POST", "/v1/collab_rules/approve") == CAP_RULES_ADMIN);
      assert(server_http_route_caps("POST", "/v1/skills/create") == CAP_TOOL_WRITE);
      /* Skill reads remain TCP-reachable (only the mutations are write-gated). */
      assert(server_http_route_allowed(1, NULL, "GET", "/v1/skills", 0) == 1);

      /* The typed-fact correction surface exists and carries the write capability.
       * Before this it did not exist at all: the layer could learn a fact and had
       * no route by which anyone could say it was wrong, and a recorded entity
       * merge was reversible only from a test. A non-zero cap here is also what
       * proves the route resolved — an unrouted path reports 0. */
      assert(server_http_route_caps("POST", "/v1/facts/retract") == CAP_MEMORY_WRITE);
      assert(server_http_route_caps("POST", "/v1/entities/merge") == CAP_MEMORY_WRITE);
      assert(server_http_route_caps("POST", "/v1/entities/unmerge") == CAP_MEMORY_WRITE);
   }

   /* --- aimee.api.remote_writes lifts the TCP write deny under capability control --- */
   {
      const char *sb = "scope:project:alpha:s3cr3t";

      /* OFF (default): mutating routes denied over TCP for any bearer. */
      assert(server_http_route_allowed(1, "plain", "POST", "/v1/memory/store",
                                       SERVER_REMOTE_WRITES_OFF) == 0);

      /* DATA: an unscoped TCP bearer reaches data-mutating routes (caps satisfied);
       * a scoped query-only bearer still cannot; reads are unchanged. */
      assert(server_http_route_allowed(1, "plain", "POST", "/v1/memory/store",
                                       SERVER_REMOTE_WRITES_DATA) == 1);
      assert(server_http_route_allowed(1, "plain", "POST", "/v1/rules/delete",
                                       SERVER_REMOTE_WRITES_DATA) == 1);
      assert(server_http_route_allowed(1, sb, "POST", "/v1/memory/store",
                                       SERVER_REMOTE_WRITES_DATA) == 0);
      assert(server_http_route_allowed(1, "plain", "POST", "/v1/memory/search",
                                       SERVER_REMOTE_WRITES_DATA) == 1);

      /* CAP_GRANT_ADMIN sits inside CAPS_ALL (so the UDS operator has it) and OUTSIDE
       * CAPS_AUTHENTICATED (so a mere authenticated bearer does not), matching
       * CAP_WORKFLOW_ADMIN and CAP_SHADOW_ADMIN. A bearer able to administer grants could
       * grant ITSELF a higher tier, which is why it cannot be in the authenticated set. */
      assert((CAPS_ALL & CAP_GRANT_ADMIN) == CAP_GRANT_ADMIN);
      assert((CAPS_AUTHENTICATED & CAP_GRANT_ADMIN) == 0);
      assert((CAPS_READ_ONLY & CAP_GRANT_ADMIN) == 0);

      /* Grant administration is GONE from aimee-server.
       *
       * It used to be UDS-only here, because a TCP bearer at remote_writes=full
       * holds CAPS_ALL and could otherwise have widened its own write tier. The
       * stronger answer is that the server does not proxy it at all: write-tier
       * grants are administered against aimee-kb, where the DB layer's
       * admin-or-team-lead RLS check is the authority. A route that does not
       * exist cannot be reached from either transport.
       *
       * v1_route_requires_uds now claims nothing, and this pins that it claims
       * nothing — a stale "true" would silently make some future route
       * UDS-only. */
      assert(v1_route_requires_uds("POST", "/v1/grants/write-tier") == 0);
      assert(v1_route_requires_uds("POST", "/v1/memory/store") == 0);
      assert(v1_route_requires_uds("GET", "/v1/kb/status") == 0);
      assert(v1_route_requires_uds(NULL, NULL) == 0);

      /* Route ABSENCE is not what allowed_caps answers: it is a capability/tier
       * predicate over a path, so for a path with no handler it reports "nothing
       * forbids this" and dispatch 404s separately. Asserting 0 here would be
       * asserting the wrong thing about the wrong function. The route table
       * itself is covered by server-api-conformance-check against the committed
       * route descriptor, which is where a resurrected /v1/grants route would
       * show up. */

      /* conn caps by level: data keeps CAPS_AUTHENTICATED, full grants CAPS_ALL. */
      assert(server_http_conn_caps(1, "plain", SERVER_REMOTE_WRITES_OFF) == CAPS_AUTHENTICATED);
      assert(server_http_conn_caps(1, "plain", SERVER_REMOTE_WRITES_DATA) == CAPS_AUTHENTICATED);
      assert(server_http_conn_caps(1, "plain", SERVER_REMOTE_WRITES_FULL) == CAPS_ALL);

      /* P8 thin-client posture uses the resolved per-user tier: bearer fallback
       * is query-only, a cert gains authenticated session capabilities at
       * off/data, and only a verified full grant gains CAPS_ALL. */
      uint32_t fallback = CAPS_READ_ONLY & ~(uint32_t)CAP_CHAT;
      assert(server_http_effective_conn_caps(1, "plain", SERVER_REMOTE_WRITES_FULL, 1, 0) ==
             fallback);
      /* The cutover metric reconstructs the retired global switch. It must not
       * reuse today's optional-mTLS fallback caps or the denied write vanishes
       * from remote_writes.global_ignored. */
      assert(server_http_retired_global_would_allow(-1, 1, "plain", SERVER_REMOTE_WRITES_FULL, 1, 0,
                                                    "POST", "/v1/memory/store") == 1);
      assert(server_http_retired_global_would_allow(-1, 1, "plain", SERVER_REMOTE_WRITES_OFF, 1, 0,
                                                    "POST", "/v1/memory/store") == 0);
      assert(server_http_effective_conn_caps(1, "plain", SERVER_REMOTE_WRITES_OFF, 1, 1) ==
             CAPS_AUTHENTICATED);
      assert(server_http_effective_conn_caps(1, "plain", SERVER_REMOTE_WRITES_DATA, 1, 1) ==
             CAPS_AUTHENTICATED);
      assert(server_http_effective_conn_caps(1, "plain", SERVER_REMOTE_WRITES_FULL, 1, 1) ==
             CAPS_ALL);
      assert(server_http_route_allowed_caps(
                 1, server_http_effective_conn_caps(1, "plain", SERVER_REMOTE_WRITES_FULL, 1, 1),
                 "POST", "/v1/kb/build", SERVER_REMOTE_WRITES_FULL) == 1);
      assert(server_http_mtls_transport_allowed(1, 1, 0, "GET", "/v1/config") == 1);
      assert(server_http_mtls_transport_allowed(1, 2, 0, "GET", "/v1/config") == 0);
      assert(server_http_mtls_transport_allowed(1, 2, 1, "GET", "/v1/config") == 1);
      assert(server_http_mtls_transport_allowed(0, 2, 0, "GET", "/v1/config") == 1);
      assert(server_http_mtls_transport_allowed(1, 2, 0, "POST", "/v1/cert/sign") == 1);
      assert(server_http_mtls_transport_allowed(1, 2, 0, "POST", "/v1/api/enroll_bearer") == 1);
      assert(server_http_mtls_transport_allowed(1, 2, 0, "POST", "/v1/api/rotate_bearer") == 1);
      assert(server_http_mtls_transport_allowed(1, 2, 0, "GET", "/v1/cert/sign") == 0);
      assert(server_http_mtls_transport_allowed(1, 2, 0, "POST", "/v1/cert/sign/extra") == 0);
      assert(server_http_mtls_recheck_status(PKI_CERT_VALID) == 200);
      assert(server_http_mtls_recheck_status(PKI_CERT_REVOKED) == 403);
      assert(server_http_mtls_recheck_status(PKI_CERT_EXPIRED) == 403);
      assert(server_http_mtls_recheck_status(PKI_CERT_UNKNOWN) == 403);
      assert(server_http_mtls_recheck_status(PKI_CERT_ERROR) == 503);
      assert(server_http_route_allowed_caps(1, fallback, "POST", "/v1/memory/store",
                                            SERVER_REMOTE_WRITES_OFF) == 0);
      assert(server_http_route_allowed_caps(1, CAPS_AUTHENTICATED, "POST", "/v1/memory/store",
                                            SERVER_REMOTE_WRITES_OFF) == 0);
      assert(server_http_route_allowed_caps(1, fallback, "POST", "/v1/chat/completions",
                                            SERVER_REMOTE_WRITES_OFF) == 0);
      assert(server_http_route_allowed_caps(1, CAPS_AUTHENTICATED, "POST", "/v1/chat/completions",
                                            SERVER_REMOTE_WRITES_OFF) == 1);
      assert(server_http_route_allowed_caps(1, CAPS_READ_ONLY, "POST", "/v1/help",
                                            SERVER_REMOTE_WRITES_OFF) == 1);
      assert(server_http_route_allowed_caps(1, CAPS_READ_ONLY, "POST", "/v1/mcp/call",
                                            SERVER_REMOTE_WRITES_OFF) == 0);

      /* UDS is always full, independent of the level. */
      assert(server_http_conn_caps(0, NULL, SERVER_REMOTE_WRITES_OFF) == CAPS_ALL);
   }

   /* --- declarative route registry: dispatch --- */
   {
      char rb[1024];
      /* A self-contained public route dispatches through the table. */
      assert(server_http_route("GET", "/v1/health", NULL, 0, rb, sizeof(rb)) == 200);
      assert(strstr(rb, "aimee-server"));
      char forensic[64 * 1024];
      assert(server_http_route("GET", "/v1/server/forensics", NULL, 0, forensic,
                               sizeof(forensic)) == 200);
      assert(strstr(forensic, "\"recent_shutdowns\":"));
      /* An unknown path 404s. */
      assert(server_http_route("GET", "/v1/nope", NULL, 0, rb, sizeof(rb)) == 404);
      /* A wrong-verb known path 404s (no matching row). */
      assert(server_http_route("DELETE", "/v1/health", NULL, 0, rb, sizeof(rb)) == 404);
      /* cJSON_Parse accepts a valid prefix by default. The HTTP contract is one
       * JSON document: trailing whitespace is valid, a second value is not, and
       * neither synchronous nor queued routes may execute the prefix. */
      const char *trailing = "{\"name\":\"probe\"} {}";
      g_disp_method[0] = '\0';
      assert(server_http_route("POST", "/v1/cron/add", trailing, (int)strlen(trailing), rb,
                               sizeof(rb)) == 400);
      assert(strstr(rb, "invalid JSON body"));
      assert(g_disp_method[0] == '\0');
      openai_runs_store_reset();
      assert(server_http_route("POST", "/v1/roundtable/review", trailing, (int)strlen(trailing), rb,
                               sizeof(rb)) == 400);
      assert(strstr(rb, "invalid JSON body"));
      const char *with_ws = "{\"name\":\"probe\"} \r\n\t";
      assert(server_http_route("POST", "/v1/cron/add", with_ws, (int)strlen(with_ws), rb,
                               sizeof(rb)) == 200);
      assert(strcmp(g_disp_method, "cron.add") == 0);
      /* Valid RFC 8259 \u0000 escapes inside JSON strings (e.g. binary tool
       * output) must sanitize to \uFFFD on model proxy routes without touching
       * escaped \\u0000, while hook/control routes still reject \u0000. */
      char hook_nul[] = "{\"tool_name\":\"Read\\u0000Write\"}";
      server_http_sanitize_json_nul_escapes("/v1/hooks/pre", hook_nul, (int)strlen(hook_nul));
      assert(!server_http_json_body_is_single_value(hook_nul, (int)strlen(hook_nul)));
      char nul_json[] = "{\"a\":\"hi\\u0000there\",\"b\":\"lit\\\\u0000ok\"}";
      assert(!server_http_json_body_is_single_value(nul_json, (int)strlen(nul_json)));
      server_http_sanitize_json_nul_escapes("/v1/messages", nul_json, (int)strlen(nul_json));
      assert(strstr(nul_json, "hi\\uFFFDthere") != NULL);
      assert(strstr(nul_json, "lit\\\\u0000ok") != NULL);
      assert(server_http_json_body_is_single_value(nul_json, (int)strlen(nul_json)));
      assert(server_http_route_body_limit("/v1/chat/completions") == SHTTP_MAX_MODEL_BODY);
      assert(server_http_route_body_limit("/v1/messages") == SHTTP_MAX_MODEL_BODY);
      assert(server_http_route_body_limit("/v1/responses") == SHTTP_MAX_MODEL_BODY);
      assert(server_http_route_body_limit("/v1/completions") == SHTTP_MAX_MODEL_BODY);
      assert(server_http_route_body_limit("/v1/roundtable/review") == SHTTP_MAX_ROUNDTABLE_BODY);
      assert(server_http_route_body_limit("/v1/commands/re.inspect") == SHTTP_MAX_RE_BODY);
      assert(server_http_route_body_limit("/v1/mcp/call") == SHTTP_MAX_RE_BODY);
      assert(server_http_route_body_limit("/v1/hooks/pre") == SHTTP_MAX_BODY);
      /* A real route with no handler seam wired in this test returns 503, not 404
       * — proving the row matched and dispatched. */
      assert(server_http_route("GET", "/v1/rules", NULL, 0, rb, sizeof(rb)) == 503);
      openai_runs_store_reset();
      request_context_t initial_op_owner = {.vault_transport = ATTEST_WEBCHAT_TRUSTED,
                                            .vault_principal = "webuser:initial-op-owner"};
      request_context_set(&initial_op_owner);
      server_http_identity_bind_request_owner(&initial_op_owner);
      const char *roundtable_body = "{\"prompt\":\"draft\"}";
      assert(server_http_route("POST", "/v1/roundtable/review", roundtable_body,
                               (int)strlen(roundtable_body), rb, sizeof(rb)) == 200);
      assert(strstr(rb, "\"object\":\"op.run\""));
      assert(strstr(rb, "\"method\":\"roundtable.review\""));
      assert(strstr(rb, "\"status\":\"queued\""));
      for (int i = 0; i < 100 && strcmp(g_disp_method, "roundtable.review") != 0; i++)
         usleep(1000);
      char *large_body = malloc(9200);
      assert(large_body);
      strcpy(large_body, "{\"prompt\":\"");
      size_t prefix_len = strlen(large_body);
      memset(large_body + prefix_len, 'x', 9000);
      strcpy(large_body + prefix_len + 9000, "\"}");
      assert(server_http_route("POST", "/v1/delegate/aggregate", large_body,
                               (int)strlen(large_body), rb, sizeof(rb)) == 200);
      assert(strstr(rb, "\"object\":\"op.run\""));
      assert(strstr(rb, "\"method\":\"delegate.aggregate\""));
      char run_id[96] = "";
      char *idp = strstr(rb, "\"id\":\"");
      assert(idp);
      idp += strlen("\"id\":\"");
      char *ide = strchr(idp, '"');
      assert(ide && (size_t)(ide - idp) < sizeof(run_id));
      snprintf(run_id, sizeof(run_id), "%.*s", (int)(ide - idp), idp);
      openai_run_status_t st = OPENAI_RUN_QUEUED;
      for (int i = 0; i < 100; i++)
      {
         assert(openai_runs_store_status(run_id, &st));
         if (openai_run_status_terminal(st))
            break;
         usleep(10000);
      }
      assert(st == OPENAI_RUN_COMPLETED);
      assert(openai_runs_store_get(run_id, rb, sizeof(rb)));
      assert(strstr(rb, "\"status\":\"completed\""));
      assert(strstr(g_agg_body, "\"method\":\"delegate.aggregate\""));
      assert(strstr(g_agg_body, "\"prompt\":\"xxx"));
      free(large_body);
      g_disp_method[0] = '\0';
      g_disp_body[0] = '\0';
      openai_runs_store_reset();

      request_context_clear();
      server_http_identity_clear();
      request_context_t op_owner = {0};
      op_owner.vault_transport = ATTEST_WEBCHAT_TRUSTED;
      op_owner.peer_uid = 0;
      op_owner.capabilities = CAP_DELEGATE;
      op_owner.request_budget_present = 1;
      snprintf(op_owner.vault_principal, sizeof op_owner.vault_principal, "webuser:op-owner");
      snprintf(op_owner.caller_authorization, sizeof op_owner.caller_authorization,
               "test-only-op-owner-proof");
      snprintf(op_owner.request_budget_limits, sizeof op_owner.request_budget_limits,
               "{\"max_tokens\":1234}");
      compute_ctx_t inherited = {0};
      for (int saved = 0; saved <= 1; ++saved)
         for (int allowed = 0; allowed <= 1; ++allowed)
         {
            request_context_t headed = op_owner;
            headed.control_reply_capability = saved;
            request_context_set(&headed);
            server_control_scope_t *controls = server_control_scope_open(
                "snapshot-chat", "snapshot-turn", op_owner.vault_principal);
            assert(controls);
            if (!allowed)
               server_control_scope_disable_replies(controls);
            server_control_scope_t *previous = server_control_scope_bind(controls);
            compute_ctx_capture_request_context(&inherited, NULL);
            assert(inherited.request_context.active &&
                   inherited.request_context.value.control_reply_capability == (saved && allowed));
            server_control_scope_bind(previous);
            server_control_scope_close(controls);
            request_context_restore(&inherited.request_context);
            /* A detached worker retains both the headed grant and explicit denial
             * after the launching scope ends; no ambient scope is fabricated. */
            compute_ctx_capture_request_context(&inherited, NULL);
            assert(inherited.request_context.value.control_reply_capability == (saved && allowed));
            request_context_snapshot_clear(&inherited.request_context);
         }
      request_context_set(&op_owner);
      compute_ctx_capture_request_context(&inherited, NULL);
      assert(inherited.conn_caps == CAP_DELEGATE);
      assert(!inherited.request_context.value.control_reply_capability);
      assert(inherited.attested_transport == ATTEST_WEBCHAT_TRUSTED);
      assert(!strcmp(inherited.vault_principal, "webuser:op-owner"));
      request_context_clear();
      compute_ctx_bind_request_context(&inherited);
      assert(request_context_get()->capabilities == CAP_DELEGATE);
      assert(!strcmp(request_context_caller_authorization(), "test-only-op-owner-proof"));
      server_conn_t bound = {0};
      server_http_identity_apply(&bound);
      assert(bound.attested_transport == ATTEST_WEBCHAT_TRUSTED);
      assert(!strcmp(bound.vault_principal, "webuser:op-owner"));
      compute_ctx_clear_request_context();
      assert(!request_context_get() && !agent_get_request_vault_principal()[0]);
      server_http_identity_apply(&bound);
      assert(bound.attested_transport == ATTEST_NONE);
      request_context_snapshot_clear(&inherited.request_context);

      /* An explicit authenticated new owner must not inherit the old owner's
       * caller proof/limits, and an un-attested loopback cannot broaden caps. */
      request_context_set(&op_owner);
      server_conn_t scoped = {0};
      scoped.capabilities = CAPS_ALL;
      compute_ctx_capture_request_context(&inherited, &scoped);
      assert(inherited.conn_caps == CAP_DELEGATE);
      request_context_snapshot_clear(&inherited.request_context);
      scoped.attested_transport = ATTEST_MTLS_CLIENT;
      scoped.capabilities = CAP_CHAT;
      snprintf(scoped.vault_principal, sizeof scoped.vault_principal, "cert:other-owner");
      compute_ctx_capture_request_context(&inherited, &scoped);
      assert(inherited.conn_caps == CAP_CHAT && inherited.attested_transport == ATTEST_MTLS_CLIENT);
      assert(!strcmp(inherited.vault_principal, "cert:other-owner"));
      assert(!inherited.request_context.value.caller_authorization[0]);
      assert(!inherited.request_context.value.request_budget_present);
      assert(inherited.request_context.value.peer_uid == -1);
      request_context_snapshot_clear(&inherited.request_context);
      request_context_clear();
      compute_ctx_capture_request_context(&inherited, NULL);
      assert(inherited.conn_caps == CAPS_ALL && inherited.attested_transport == ATTEST_NONE);
      request_context_snapshot_clear(&inherited.request_context);

      request_context_set(&op_owner);
      submit_and_wait_op("test.inspect_owned_op_context");
      assert(!request_context_get());
      request_context_set(&op_owner);
      server_conn_t pipeline_owner = {0};
      pipeline_owner.capabilities = CAP_DELEGATE;
      pipeline_owner.attested_transport = ATTEST_MTLS_CLIENT;
      snprintf(pipeline_owner.vault_principal, sizeof pipeline_owner.vault_principal,
               "cert:pipeline-owner");
      submit_and_wait_op_owned("test.inspect_connection_op_context", &pipeline_owner);
      assert(!request_context_get());
      assert(server_http_submit_op_run("roundtable.review", "{}", CAP_DELEGATE, rb, sizeof rb) ==
             403);

      /* A pooled orchestration worker must begin every op with empty checkout
       * and credential TLS, even when the previous op leaked both. This is the
       * roundtable artifact/Codex-seat isolation boundary under concurrency.
       * Keep the normal four-worker coverage above, then use a fresh one-worker
       * pool solely to guarantee that poison and inspect reuse one thread. */
      compute_pool_shutdown(&g_test_server_ctx.orchestration_pool);
      assert(compute_pool_init(&g_test_server_ctx.orchestration_pool, 1) == 0);
      atomic_store(&g_op_context_clean, 0);
      submit_and_wait_op("test.poison_op_context");
      submit_and_wait_op("test.inspect_op_context");
      assert(atomic_load(&g_op_context_clean) == 1);
      openai_runs_store_reset();

      assert(server_http_submit_op_run("roundtable.review", "{\"prompt\":\"draft\"}",
                                       CAP_TOOL_EXECUTE, rb, sizeof(rb)) == 403);
      assert(strstr(rb, "insufficient capabilities"));
      request_context_set(&op_owner);
      g_test_server_ctx_available = 0;
      assert(server_http_submit_op_run("roundtable.review", "{\"prompt\":\"draft\"}", CAP_DELEGATE,
                                       rb, sizeof(rb)) == 503);
      assert(strstr(rb, "orchestration unavailable"));
      g_test_server_ctx_available = 1;
      compute_pool_close(&g_test_server_ctx.orchestration_pool);
      assert(server_http_submit_op_run("roundtable.review", "{\"prompt\":\"draft\"}", CAP_DELEGATE,
                                       rb, sizeof(rb)) == 503);
      assert(strstr(rb, "orchestration unavailable"));
      request_context_clear();
      /* The /v1/rpc bridge was retired: the path is now unrouted (404). */
      assert(server_http_route("POST", "/v1/rpc", "{}", 2, rb, sizeof(rb)) == 404);
      /* A deeper run path (two segments, no /stop|/events) does not match. */
      assert(server_http_route("GET", "/v1/runs/a/b", NULL, 0, rb, sizeof(rb)) == 404);
   }

   /* --- api status report (pure VS Code provider-snippet generator) --- */
   {
      char report[2048];

      /* Enabled listener: emits the loopback base URL, model id, and providers. */
      server_http_api_status_report(8910, 1, 60, report, sizeof(report));
      assert(strstr(report, "http://127.0.0.1:8910/v1"));
      assert(strstr(report, "server loopback"));
      assert(strstr(report, "ssh -L 8910:127.0.0.1:8910 <server-host>"));
      assert(strstr(report, "model aimee"));
      assert(strstr(report, "Continue"));
      assert(strstr(report, "Copilot"));
      assert(strstr(report, "configured"));
      assert(strstr(report, "60 req/min"));
      /* Recommends a project-scoped bearer for the editor. */
      assert(strstr(report, "scope:project:<id>:<secret>"));

      /* A configured retired global is visible before the first refusal. The
       * live rig uses this as proof that its full-mode server actually started
       * with the value it intends to exercise. It still grants no authority. */
      g_remote_writes = SERVER_REMOTE_WRITES_FULL;
      server_http_api_status_report(8910, 1, 60, report, sizeof(report));
      assert(strstr(report, "aimee.api.remote_writes NO LONGER AUTHORIZES"));
      assert(strstr(report, "remote_writes.global_ignored"));
      g_remote_writes = SERVER_REMOTE_WRITES_OFF;

      /* Missing bearer is called out (the listener refuses to bind without it). */
      server_http_api_status_report(8910, 0, 0, report, sizeof(report));
      assert(strstr(report, "NOT configured"));
      assert(strstr(report, "unlimited"));

      /* Disabled listener: explains how to turn it on, no provider snippets. */
      server_http_api_status_report(0, 0, 0, report, sizeof(report));
      assert(strstr(report, "disabled"));
      assert(strstr(report, "aimee api enable"));
      assert(strstr(report, "directly into Vault"));
      assert(!strstr(report, "bearer_token:"));
      assert(!strstr(report, "http://127.0.0.1"));

      /* Never overflows a tiny buffer. */
      char tiny[16];
      server_http_api_status_report(8910, 1, 60, tiny, sizeof(tiny));
      assert(tiny[sizeof(tiny) - 1] == '\0');
   }

   /* --- server_http_rate_check: fixed 60s window, 429 + Retry-After --- */
   {
      server_http_rate_state_t st = {0, 0};

      /* limit <= 0 disables limiting entirely */
      assert(server_http_rate_check(&st, 0, 1000) == 0);
      assert(server_http_rate_check(&st, -5, 1000) == 0);

      /* limit=3: first three admitted, fourth throttled within the window */
      st.window_start = 0;
      st.count = 0;
      assert(server_http_rate_check(&st, 3, 1000) == 0);
      assert(server_http_rate_check(&st, 3, 1005) == 0);
      assert(server_http_rate_check(&st, 3, 1010) == 0);
      int retry = server_http_rate_check(&st, 3, 1015);
      assert(retry > 0 && retry <= 60); /* seconds until the window (started @1000) resets */
      assert(retry == 45);              /* 60 - (1015 - 1000) */

      /* once the window rolls over, the budget refreshes */
      assert(server_http_rate_check(&st, 3, 1061) == 0);

      /* a backwards clock jump resets the window rather than locking out */
      st.window_start = 5000;
      st.count = 3;
      assert(server_http_rate_check(&st, 3, 100) == 0);
   }

   /* --- server_http_request_id: echo provided, else generate <pid>-<seq> --- */
   {
      char rid[64];
      server_http_request_id("client-abc", 1234, 7, rid, sizeof(rid));
      assert(strcmp(rid, "client-abc") == 0); /* inbound id echoed verbatim */

      server_http_request_id("", 1234, 7, rid, sizeof(rid));
      assert(strcmp(rid, "1234-7") == 0); /* generated when absent */

      server_http_request_id(NULL, 99, 1, rid, sizeof(rid));
      assert(strcmp(rid, "99-1") == 0);

      /* truncation is safe (NUL-terminated within bounds) */
      char small[8];
      server_http_request_id("0123456789abcdef", 1, 1, small, sizeof(small));
      assert(small[sizeof(small) - 1] == '\0');
   }

   /* --- First-class op-route parity (P1/P3): a dedicated /v1/<family>/<verb>
    * route dispatches exactly its NDJSON op twin (method server-set from the
    * matched row, never the client body), preserves the request body, and echoes
    * the raw dispatch response byte-for-byte (only the trailing newline trimmed,
    * no envelope). The stub server_dispatch above writes "{...}\n"; the route body
    * must equal that NDJSON minus the newline. This is what let the /v1/rpc bridge
    * be retired — every method reaches the same dispatch surface via its route. --- */
   {
      struct
      {
         const char *verb;
         const char *path;
         const char *body;
         const char *expect_op;
      } cases[] = {
          {"POST", "/v1/cron/add", "{\"name\":\"nightly\"}", "cron.add"},
          {"POST", "/v1/provider/set", "{\"name\":\"openai\"}", "provider.set"},
          {"POST", "/v1/wm/context", "{\"k\":\"v\"}", "wm.context"},
          {"POST", "/v1/model/add", "{\"name\":\"a\"}", "model.add"},
          {"POST", "/v1/mcp/audit", "{}", "mcp.audit"},
          {"GET", "/v1/cron", NULL, "cron.list"},
          {"GET", "/v1/provider/list", NULL, "provider.list"},
          {"GET", "/v1/provider/connections", NULL, "provider.connections"},
          {"POST", "/v1/provider/save_connection", "{\"name\":\"work\"}",
           "provider.save_connection"},
          {"POST", "/v1/provider/remove_connection", "{\"name\":\"work\"}",
           "provider.remove_connection"},
          {"POST", "/v1/provider/connection_models", "{\"name\":\"work\"}",
           "provider.connection_models"},
      };
      for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
      {
         g_disp_method[0] = '\0';
         g_disp_body[0] = '\0';
         int blen = cases[i].body ? (int)strlen(cases[i].body) : 0;
         int st = server_http_route(cases[i].verb, cases[i].path, cases[i].body, blen, resp,
                                    sizeof(resp));
         assert(st == 200);
         /* dispatched exactly the op twin, server-set from the row */
         assert(strcmp(g_disp_method, cases[i].expect_op) == 0);
         /* byte-identical to the route's echo of the same dispatch */
         assert(strcmp(resp, "{\"status\":\"ok\",\"result\":42}") == 0);
         /* the client body survived (a field from it appears in the dispatch) */
         if (cases[i].body && strchr(cases[i].body, ':'))
            assert(strstr(g_disp_body, "name") || strstr(g_disp_body, "\"k\"") ||
                   strstr(g_disp_body, "\"id\""));
      }
      /* A client-supplied "method" in the body cannot override the row's op. */
      g_disp_method[0] = '\0';
      const char *spoof = "{\"method\":\"server.shutdown\",\"name\":\"x\"}";
      int st =
          server_http_route("POST", "/v1/cron/add", spoof, (int)strlen(spoof), resp, sizeof(resp));
      assert(st == 200);
      assert(strcmp(g_disp_method, "cron.add") == 0);

      /* Typed NDJSON errors carry their transport-independent HTTP mapping in
       * the envelope. The first-class HTTP adapter must honor it rather than
       * reporting a failed operation as a successful 200 response. */
      const char *typed_error = "{\"test_http_status\":true}";
      st = server_http_route("POST", "/v1/cron/add", typed_error, (int)strlen(typed_error), resp,
                             sizeof(resp));
      assert(st == 400);
      assert(strcmp(resp, "{\"status\":\"error\",\"kind\":\"invalid_argument\","
                          "\"http_status\":400}") == 0);
   }

   /* (The /v1/rpc method-allowlist tests were removed with the bridge: each method
    * now has a first-class route whose per-route caps + remote_writes tier are
    * enforced by server_http_route_allowed, covered above.) */

   /* --- /v1 listener bind policy: plaintext is loopback-only, always --- */
   {
      /* The plaintext listener passes allow_external=0: a non-loopback bind is
       * refused even when AIMEE_SERVER_HTTP_BIND requests one, so the bearer can
       * never face the network in cleartext. */
      assert(server_http_resolve_bind_addr(0 /*want_ext*/, 0 /*plaintext*/) == INADDR_LOOPBACK);
      assert(server_http_resolve_bind_addr(1 /*want_ext*/, 0 /*plaintext*/) == INADDR_LOOPBACK);
      /* The TLS listener (allow_external=1) may face the network when asked. */
      assert(server_http_resolve_bind_addr(0 /*want_ext*/, 1 /*tls*/) == INADDR_LOOPBACK);
      assert(server_http_resolve_bind_addr(1 /*want_ext*/, 1 /*tls*/) == INADDR_ANY);
   }

   /* Every user-facing ingress converges on one canonical caller context before
    * kb_client opens the independently authenticated server -> KB hop. This is
    * attribution, not another credential protocol at the KB boundary. */
   {
      int pair[2];
      assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
      const char *owner_headers = "GET /v1/search HTTP/1.1\r\n"
                                  "X-Aimee-Principal: webuser:display-only\r\n\r\n";
      server_http_identity_capture(pair[0], 0, owner_headers);
      server_conn_t captured_owner = {0};
      server_http_identity_apply(&captured_owner);
      server_http_populate_request_context(pair[0], 0, owner_headers, "ctx-uds", "GET",
                                           "/v1/search", CAPS_ALL);
      const request_context_t *captured_context = request_context_get();
      assert(captured_context->vault_transport == captured_owner.attested_transport);
      assert(!strcmp(captured_context->vault_principal, captured_owner.vault_principal));
      assert(strcmp(captured_context->vault_principal, "webuser:display-only"));
      server_http_identity_clear();
      server_conn_t cleared_owner = {0};
      server_http_identity_apply(&cleared_owner);
      assert(cleared_owner.attested_transport == ATTEST_NONE);
      server_http_identity_bind_request_owner(captured_context);
      server_http_identity_apply(&cleared_owner);
      assert(cleared_owner.attested_transport == captured_owner.attested_transport);
      assert(!strcmp(cleared_owner.vault_principal, captured_owner.vault_principal));
      server_http_identity_clear();
      server_http_identity_capture(pair[0], 0, "GET /v1/search HTTP/1.1\r\n\r\n");
      server_http_populate_request_context(pair[0], 0, "GET /v1/search HTTP/1.1\r\n\r\n", "ctx-uds",
                                           "GET", "/v1/search", CAPS_ALL);
      struct passwd *pw = getpwuid(getuid());
      assert(pw && pw->pw_name && pw->pw_name[0]);
      assert(strcmp(request_context_caller_subject(), pw->pw_name) == 0); /* local CLI */
      char missing_subject[64];
      assert(server_http_host_subject_for_uid(LONG_MAX, missing_subject, sizeof(missing_subject)) ==
             -1);
      assert(missing_subject[0] == '\0');
      request_context_clear();
      close(pair[0]);
      close(pair[1]);

      assert(runtime_secret_store("AIMEE_INGRESS_PROXY_SECRET", "ctx-secret") == 0);
      static const struct
      {
         const char *surface;
         const char *principal;
         const char *want;
      } proxied[] = {
          {"web", "webuser:web-alice", "web-alice"},
          {"remote-cli", "cli-alice", "cli-alice"},
          {"mcp", "mcp-alice", "mcp-alice"},
      };
      for (size_t i = 0; i < sizeof(proxied) / sizeof(proxied[0]); ++i)
      {
         char request[512];
         snprintf(request, sizeof(request),
                  "GET /v1/search HTTP/1.1\r\nX-Aimee-Proxy-Authorization: ctx-secret\r\n"
                  "X-Aimee-Principal: %s\r\nX-Aimee-Source: %s\r\n\r\n",
                  proxied[i].principal, proxied[i].surface);
         server_http_populate_request_context(-1, 1, request, "ctx-proxy", "GET", "/v1/search",
                                              CAPS_ALL);
         const request_context_t *ctx = request_context_get();
         assert(ctx && ctx->trusted && strcmp(ctx->source, proxied[i].surface) == 0);
         assert(strcmp(request_context_caller_subject(), proxied[i].want) == 0);
         request_context_clear();
      }
      runtime_secret_remove("AIMEE_INGRESS_PROXY_SECRET");

      /* Remote thinclient OIDC is verified by the existing identity-token gate;
       * handle_conn installs those verified claims after base context capture. */
      server_http_populate_request_context(-1, 1, "GET /v1/search HTTP/1.1\r\n\r\n", "ctx-oidc",
                                           "GET", "/v1/search", CAPS_ALL);
      request_context_override_caller_authorization("header.payload.signature");
      assert(strcmp(request_context_caller_authorization(), "header.payload.signature") == 0);
      assert(request_context_caller_subject()[0] == '\0');
      request_context_clear();

      /* Attested TCP client (e.g. mTLS / bearer webuser) populates principal
       * and caller_subject from the attested vault_principal. */
      request_context_t tcp_owner = {0};
      tcp_owner.vault_transport = ATTEST_MTLS_CLIENT;
      snprintf(tcp_owner.vault_principal, sizeof tcp_owner.vault_principal, "webuser:virant");
      server_http_identity_bind_request_owner(&tcp_owner);
      server_http_populate_request_context(-1, 1, "POST /v1/mcp/call HTTP/1.1\r\n\r\n", "ctx-mtls",
                                           "POST", "/v1/mcp/call", CAPS_ALL);
      const request_context_t *mtls_ctx = request_context_get();
      assert(mtls_ctx && strcmp(mtls_ctx->principal, "webuser:virant") == 0);
      assert(strcmp(request_context_caller_subject(), "virant") == 0);
      server_http_identity_clear();
      request_context_clear();
   }

   /* --- AIMEE_WEBCHAT_GIT=0 disables the whole git surface (503 first) --- */
   {
      char resp[2048];
      /* Every git-surface route; the gate runs before any other work, so a
       * disabled surface returns 503 for all of them (no server-ctx access). */
      static const struct
      {
         const char *m, *p, *body;
      } git_routes[] = {
          {"POST", "/v1/workspace/clone", "{}"},
          {"POST", "/v1/workspace/git", "{}"},
          {"GET", "/v1/workspace/projects", NULL},
          {"POST", "/v1/workspace/projects/delete", "{}"},
          {"POST", "/v1/workspace/session-dir", "{}"},
          {"GET", "/v1/git/credentials", NULL},
          {"POST", "/v1/git/sshkey", "{}"},
          {"POST", "/v1/git/oauth/github/start", "{}"},
          {"POST", "/v1/git/oauth/github/poll", "{}"},
          {"GET", "/v1/git/oauth/github/config", NULL},
      };
      const int gn = (int)(sizeof(git_routes) / sizeof(git_routes[0]));
      setenv("AIMEE_WEBCHAT_GIT", "0", 1);
      for (int i = 0; i < gn; i++)
      {
         int blen = git_routes[i].body ? (int)strlen(git_routes[i].body) : 0;
         int st = server_http_route(git_routes[i].m, git_routes[i].p, git_routes[i].body, blen,
                                    resp, sizeof(resp));
         assert(st == 503);
      }
      /* Enabled (default + any non-"0"): the gate no longer fires. The two
       * context-free routes fall through to their own 403 webuser check (no
       * attested webuser in this harness) — crucially NOT 503. */
      unsetenv("AIMEE_WEBCHAT_GIT");
      assert(server_http_route("GET", "/v1/workspace/projects", NULL, 0, resp, sizeof(resp)) ==
             403);
      assert(server_http_route("GET", "/v1/git/credentials", NULL, 0, resp, sizeof(resp)) == 403);
      setenv("AIMEE_WEBCHAT_GIT", "1", 1);
      assert(server_http_route("GET", "/v1/workspace/projects", NULL, 0, resp, sizeof(resp)) ==
             403);
      unsetenv("AIMEE_WEBCHAT_GIT");
   }

   /* Negotiated buffered responses use real RFC 1952 gzip framing and remain
    * byte-equivalent after bounded decoding. */
   {
      int pair[2];
      assert(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
      char body[8193];
      for (size_t i = 0; i < sizeof(body) - 1; i++)
         body[i] = (char)('a' + ((i * 31 + (i / 97) * 7) % 26));
      body[sizeof(body) - 1] = '\0';
      server_http_gzip_set(1);
      send_response(pair[0], 200, body, "gzip-test");
      close(pair[0]);
      unsigned char wire[16385];
      size_t used = 0;
      for (;;)
      {
         ssize_t n = read(pair[1], wire + used, sizeof(wire) - used - 1);
         if (n <= 0)
            break;
         used += (size_t)n;
      }
      close(pair[1]);
      wire[used] = '\0';
      char *payload = strstr((char *)wire, "\r\n\r\n");
      assert(payload && strstr((char *)wire, "Content-Encoding: gzip\r\n"));
      assert(strstr((char *)wire, "Accept-Request-Encoding: gzip\r\n"));
      payload += 4;
      unsigned char *decoded = NULL;
      size_t decoded_len = 0;
      assert(http_gzip_decompress(payload, used - (size_t)(payload - (char *)wire), 1u << 20, 1000,
                                  &decoded, &decoded_len) == 0);
      assert(decoded_len == strlen(body) && memcmp(decoded, body, decoded_len) == 0);
      free(decoded);
      server_http_gzip_set(0);
   }

   /* Every data-plane request accepts one unambiguous HTTP/1.1 frame and
    * rejects duplicate lengths, transfer coding, obs-fold, and pipelining. */
   {
      const char *valid = "GET /v1/health HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n";
      const char *valid_no_length = "OPTIONS /v1/health HTTP/1.1\r\nHost: localhost\r\n\r\n";
      const char *missing_host = "GET /v1/health HTTP/1.1\r\nContent-Length: 0\r\n\r\n";
      const char *empty_host = "GET /v1/health HTTP/1.1\r\nHost:   \r\n\r\n";
      const char *duplicate_host = "GET /v1/health HTTP/1.1\r\nHost: one\r\nHost: two\r\n\r\n";
      const char *partial =
          "POST /v1/responses HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\n\r\n{}";
      const char *route_oversize =
          "POST /v1/responses HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4194305\r\n\r\n";
      const char *length_overflow = "POST /v1/responses HTTP/1.1\r\nHost: localhost\r\n"
                                    "Content-Length: 18446744073709551616\r\n\r\n";
      const char *duplicate =
          "POST /v1/responses HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx";
      const char *chunked =
          "POST /v1/responses HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n";
      const char *conflicting_connection =
          "GET /v1/health HTTP/1.1\r\nConnection: keep-alive\r\nConnection: close\r\n\r\n";
      const char *folded = "GET /v1/health HTTP/1.1\r\n X-folded: bad\r\n\r\n";
      const char *pipelined =
          "GET /v1/health HTTP/1.1\r\nContent-Length: 0\r\n\r\nGET /v1/health HTTP/1.1\r\n\r\n";
      assert(server_http_request_framing_valid(valid, strlen(valid)) == 1);
      assert(server_http_request_framing_valid(valid_no_length, strlen(valid_no_length)) == 1);
      assert(server_http_request_framing_valid(missing_host, strlen(missing_host)) == 0);
      assert(server_http_request_framing_valid(empty_host, strlen(empty_host)) == 0);
      assert(server_http_request_framing_valid(duplicate_host, strlen(duplicate_host)) == 0);
      assert(server_http_request_framing_valid(partial, strlen(partial)) == 1);
      assert(server_http_request_framing_valid(route_oversize, strlen(route_oversize)) == 1);
      assert(server_http_request_framing_valid(length_overflow, strlen(length_overflow)) == 0);
      assert(server_http_request_framing_valid(duplicate, strlen(duplicate)) == 0);
      assert(server_http_request_framing_valid(chunked, strlen(chunked)) == 0);
      assert(server_http_request_framing_valid(conflicting_connection,
                                               strlen(conflicting_connection)) == 0);
      assert(server_http_request_framing_valid(folded, strlen(folded)) == 0);
      assert(server_http_request_framing_valid(pipelined, strlen(pipelined)) == 0);
   }

   /* Wizard enrollment with no store reachable.
    *
    * This suite stubs obs_bus_module_available() to 0 deliberately -- its
    * subject is the HTTP layer with no module attached -- so every
    * db1_remote_client_* call the enrollment path makes is refused before it
    * reaches a module. That makes this the right place to pin the FAIL-CLOSED
    * direction, and the wrong place to pin the happy path: a bootstrap that
    * reported success here would be handing out an owner credential that no
    * store has a record of.
    *
    * The happy path moved to where a store exists:
    *   - claim semantics: server-go/modules/aimee/families/identity.go
    *     (+ identity_test.go);
    *   - two setup requests racing for the single owner row, which is what the
    *     two threads here were really testing: scripts/test-family-identity.sql,
    *     against a real server. */
   {
      assert(runtime_secret_store("AIMEE_API_BEARER_TOKEN", "primary") == 0);
      assert(config_set_server_api_mtls(1) == 0);
      for (int i = 0; i < AIMEE_API_BEARER_EXTRA_MAX; i++)
      {
         char name[96];
         snprintf(name, sizeof(name), "AIMEE_API_BEARER_TOKEN_EXTRA_%d", i);
         runtime_secret_remove(name);
      }

      char bearer[65] = "";
      assert(server_http_first_user_bootstrap("webuser:alice", bearer, sizeof(bearer)) != 0);
      /* Nothing minted, nothing configured, nothing authorized: a refusal that
       * still left a usable bearer behind would be worse than a crash. */
      assert(bearer[0] == '\0');
      assert(server_http_enrolled_bearer_count() == 0);
      assert(config_server_api_bearer_extra_count() == 0);

      /* And the certificate side refuses rather than inventing a tier. It only
       * ever RAISES the caller's tier, so starting at OFF is what shows that an
       * unreachable store cannot elevate one. */
      char principal[128] = "unset";
      int effective_tier = SERVER_REMOTE_WRITES_OFF;
      assert(server_http_first_user_apply_cert_grant(1, "A1B2", &effective_tier, principal,
                                                     sizeof(principal)) < 0);
      assert(effective_tier == SERVER_REMOTE_WRITES_OFF);
      assert(principal[0] == '\0');
      runtime_secret_remove("AIMEE_API_BEARER_TOKEN");
   }

   compute_pool_shutdown(&g_test_server_ctx.orchestration_pool);
   g_test_server_ctx.orchestration_pool_initialized = 0;
   platform_test_rmrf(home);
   test_sse_keepalive_slow_generation();
   printf("OK\n");
   return 0;
}

/* The kb_client transport, stubbed. This test links the /v1 route table, which now
 * references the grant handlers, and those call kb over HTTP. The test never invokes them —
 * its concern is the route gate, not the handler bodies — so refusing stubs are both
 * sufficient and the safer default: if a grant handler is ever reached from here by
 * accident, it fails closed rather than proceeding against a fabricated kb.
 *
 * The handlers' own behaviour is covered by test_kb_client_grants.c (interpretation of kb's
 * answers) and test_kb_http_grants.c (kb's side). */
char *kb_client_v1_post_json(const char *path, cJSON *body, int timeout_ms, int *status_out)
{
   (void)path;
   (void)body;
   (void)timeout_ms;
   if (status_out)
      *status_out = 0;
   return NULL;
}

char *kb_client_v1_get_json(const char *path, int timeout_ms, int *status_out)
{
   (void)path;
   (void)timeout_ms;
   if (status_out)
      *status_out = 0;
   return NULL;
}

char *kb_client_query_escape(const char *s)
{
   (void)s;
   return NULL;
}

char *kb_client_project_status_json(const char *project)
{
   char buf[256];
   snprintf(buf, sizeof(buf), "{\"project\":\"%s\",\"chunks\":7,\"vector_points\":7}",
            project ? project : "");
   return strdup(buf);
}

char *kb_client_ingest_status_json(void)
{
   return strdup("{\"queue\":{\"pending\":0,\"running\":0},\"workers\":{\"configured\":1}}");
}

char *kb_client_corpus_pipeline_status_json(void)
{
   return strdup("{\"state\":\"idle\",\"processed\":0,\"pending\":0,"
                 "\"running\":0,\"done\":0,\"failed\":0}");
}

char *kb_client_corpus_pipeline_drain_json(int limit)
{
   (void)limit;
   return strdup("{\"state\":\"idle\",\"processed\":0,\"pending\":0,"
                 "\"running\":0,\"done\":0,\"failed\":0}");
}
