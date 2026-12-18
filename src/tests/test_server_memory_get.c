#include "aimee.h"
#include "server/server_native_primitive.h"
#include "cJSON.h"
#include "kb_client.h"
#include "server.h"
#include "server_internal.h"
#include "integrity.h"
#include "request_context.h"
#include "module_commands.h"
#include <ouroboros/module_client.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

extern cJSON *memory_get_command(cJSON *request);
extern cJSON *memory_stats_command(const cJSON *request);
extern cJSON *memory_review_list_command(cJSON *request);
extern cJSON *memory_restore_command(cJSON *request);
extern cJSON *memory_list_command(const cJSON *request);
extern cJSON *memory_store_command(const cJSON *request, memory_authority_t authority);
static const char *expected_opaque_app;

extern int handle_memory_search(server_ctx_t *, server_conn_t *, cJSON *);
static char *search_wire_reply;
int send_and_free(server_conn_t *conn, cJSON *response)
{
   (void)conn;
   free(search_wire_reply);
   search_wire_reply = cJSON_PrintUnformatted(response);
   cJSON_Delete(response);
   return 0;
}

static int calls, clears, result;
static kb_valid_at_t answer;
static const char *expected_time;
static const char *expected_read_policy;
static const char *expected_version;
static int expect_include_version;

int workspace_repo_identity(const char *cwd, char *project, size_t project_cap, char *workspace,
                            size_t workspace_cap)
{
   (void)cwd;
   (void)project;
   (void)project_cap;
   (void)workspace;
   (void)workspace_cap;
   return -1;
}

void kb_client_memory_scope_context_set(const char *workspace, const char *project, int all)
{
   assert(workspace && project && !all);
}

void kb_client_memory_scope_context_clear(void)
{
   clears++;
}

cJSON *server_error_kind_json(const char *kind, const char *message, const char *request_id)
{
   (void)request_id;
   cJSON *response = cJSON_CreateObject();
   cJSON_AddStringToObject(response, "status", "error");
   cJSON_AddStringToObject(response, "kind", kind);
   cJSON_AddStringToObject(response, "message", message);
   return response;
}

static int user_calls, user_result, store_calls;
static const char *prune_list_reply;
static int64_t prune_deleted_ids[8];
static size_t prune_deleted_count;
static const char *private_command_reply, *private_command_operation;
static cJSON *materialize_reply(cJSON *reply);
static cJSON *private_envelope(const char *json)
{
   cJSON *reply = cJSON_CreateObject();
   cJSON_AddStringToObject(reply, "status", "ok");
   cJSON_AddStringToObject(reply, "json", json);
   return reply;
}

static const char *personal_recall_reply;
static int personal_quarantine;
int integrity_ingress_decide(const char *text, integrity_source_t source, const char *boundary,
                             int autonomous, integrity_result_t *result_out)
{
   (void)result_out;
   assert(text && source == INTEGRITY_SOURCE_AGENT_MESSAGE && !strcmp(boundary, "recall") &&
          autonomous);
   return personal_quarantine;
}
static double expected_confidence;
static const char *store_reply, *get_reply;
extern cJSON *memory_delete_command(cJSON *, const char *);
memory_authority_t server_account_memory_authority(const char *account)
{
   return account && !strcmp(account, "user") ? MEMORY_AUTHORITY_USER : MEMORY_AUTHORITY_MODEL;
}
static int expected_store_authority;
static const char *request_account;
static const request_context_t *protected_context;
const request_context_t *request_context_get(void)
{
   return protected_context;
}
static int protected_calls, protected_handled = 1;
static const char *protected_reply;
int aimee_module_protected_intake_raw(const char *operation, const void *value, size_t length,
                                      int timeout_ms, char **out)
{
   protected_calls++;
   assert(!strcmp(operation, "91000000-0000-4000-8000-000000000001"));
   assert(length == strlen("PRIVATE_RAW_INTAKE_CANARY"));
   assert(!memcmp(value, "PRIVATE_RAW_INTAKE_CANARY", length));
   assert(timeout_ms == 5000);
   *out = protected_reply ? strdup(protected_reply) : NULL;
   return protected_handled;
}
const char *server_request_account(void)
{
   return request_account;
}

static const char *request_principal = "";
static cJSON *observed_private_context;
static cJSON *observed_private_request;
const char *request_context_principal(void)
{
   return request_principal;
}

/* Go validates and shapes these commands. This native test only verifies the
 * explicit user/KB routing boundary and propagation of complete module replies. */
cJSON *server_invoke_module_operation(const char *method, const char *operation,
                                      const cJSON *request, const char *unavailable_message)
{
   assert(strcmp(method, "memory.runtime") == 0);
   if (strcmp(operation, "user-review-list") == 0)
   {
      assert(strcmp(unavailable_message, "user memory review unavailable") == 0);
      cJSON *reply = cJSON_CreateObject();
      cJSON_AddStringToObject(reply, "status", "ok");
      cJSON_AddStringToObject(
          reply, "json",
          "{\"status\":\"ok\",\"store\":\"user\",\"memories\":[{\"id\":9007199254740993}]}");
      return reply;
   }
   assert(strcmp(unavailable_message, "user memory module unavailable") == 0);
   if (strcmp(operation, "personal-recall") == 0)
   {
      assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "task_hint")),
                    "private query") == 0);
      assert(cJSON_GetObjectItemCaseSensitive(request, "limit_tokens")->valuedouble == 8192);
      assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(request, "session_start")));
      if (!personal_recall_reply)
         return server_error_kind_json(SERVER_ERR_UNAVAILABLE, unavailable_message, NULL);
      cJSON *reply = cJSON_CreateObject();
      cJSON_AddStringToObject(reply, "status", "ok");
      cJSON_AddStringToObject(reply, "json", personal_recall_reply);
      return reply;
   }

   if (private_command_operation)
   {
      assert(!strcmp(operation, private_command_operation));
      return private_command_reply
                 ? private_envelope(private_command_reply)
                 : server_error_kind_json(SERVER_ERR_UNAVAILABLE, unavailable_message, NULL);
   }

   if (strcmp(operation, "user-list") == 0 && prune_list_reply)
      return private_envelope(prune_list_reply);
   if (strcmp(operation, "user-delete") == 0 && prune_list_reply)
   {
      cJSON *id_item = cJSON_GetObjectItemCaseSensitive(request, "id");
      if (id_item && prune_deleted_count < sizeof(prune_deleted_ids) / sizeof(prune_deleted_ids[0]))
         prune_deleted_ids[prune_deleted_count++] = (int64_t)id_item->valuedouble;
      return private_envelope("{\"status\":\"ok\",\"store\":\"user\",\"deleted\":true}");
   }
   if (strcmp(operation, "user-stats") == 0)
      return private_envelope("{\"status\":\"ok\",\"store\":\"user\",\"stats\":{\"total\":3}}");
   if (strcmp(operation, "user-store") == 0)
   {
      store_calls++;
      if (expected_opaque_app)
         assert(!strcmp(cJSON_GetStringValue(
                            cJSON_GetObjectItemCaseSensitive(request, "native_applicability_json")),
                        expected_opaque_app));
      cJSON *confidence = cJSON_GetObjectItemCaseSensitive(request, "confidence");
      assert((confidence ? confidence->valuedouble : 1.0) == expected_confidence);
      return private_envelope("{\"status\":\"ok\",\"store\":\"user\",\"id\":42}");
   }
   user_calls++;
   assert(strcmp(operation, "user-get") == 0);
   assert(cJSON_GetObjectItemCaseSensitive(request, "id")->valuedouble == 42);
   if (user_result < 0)
      return server_error_kind_json(SERVER_ERR_UNAVAILABLE, unavailable_message, NULL);
   if (user_result == 1)
      return server_error_kind_json(SERVER_ERR_NOT_FOUND, "user memory not found", NULL);
   return private_envelope(
       "{\"status\":\"ok\",\"store\":\"user\",\"memory\":{\"id\":42,\"content\":"
       "\"private local memory\"}}");
}

static int caller_operation_calls;
cJSON *server_invoke_module_caller_operation(const char *method, const char *operation,
                                             const cJSON *request, const char *unavailable_message)
{
   assert(!strcmp(method, "memory.runtime") && !strcmp(operation, "personal-recall"));
   caller_operation_calls++;
   return server_invoke_module_operation(method, operation, request, unavailable_message);
}

static const char *review_reply, *review_method;
static int review_calls;
static const char *expected_search_keyword;
static int restore_audits, restore_successes;
void kb_client_memory_audit_note(const char *op, int64_t id, const char *tier, const char *kind,
                                 const char *key, double confidence, const char *session_id, int ok)
{
   assert(strcmp(op, "memory.restore") == 0 && id == 42);
   assert(!tier && !kind && !key && confidence == 0 && !session_id);
   restore_audits++;
   restore_successes += ok;
}
void kb_client_memory_scope_context_apply(cJSON *request)
{
   cJSON_AddBoolToObject(request, "scope_context", 1);
   cJSON_AddStringToObject(request, "project", "test-project");
}
static const char *hygiene_reply;
static cJSON *hygiene_request;
static int query_owner_selected = 1, query_owner_calls;
int aimee_module_commands_owner_action_raw(const char *method, const cJSON *arguments, int timeout,
                                           char **result)
{
   assert((!strcmp(method, "memory.serve") || !strcmp(method, "memory.claim_card")) &&
          timeout == 60000);
   query_owner_calls++;
   *result = NULL;
   if (query_owner_selected != 1)
      return query_owner_selected;
   const char *store = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(arguments, "store"));
   assert(store && (!strcmp(store, "user") || !strcmp(store, "kb")));
   cJSON_Delete(hygiene_request);
   hygiene_request = cJSON_Duplicate(arguments, 1);
   const char *data = !strcmp(store, "kb") ? hygiene_reply : private_command_reply;
   *result = data ? strdup(data) : NULL;
   return *result ? 1 : -1;
}

char *kb_v1_action_request(const char *method, cJSON *request)
{
   if (!strcmp(method, "memory.serve") || !strcmp(method, "memory.claim_card") ||
       !strcmp(method, "memory.hygiene") || !strcmp(method, "memory.validity") ||
       !strcmp(method, "memory.evidence"))
   {
      cJSON_Delete(hygiene_request);
      hygiene_request = request;
      return hygiene_reply ? strdup(hygiene_reply) : NULL;
   }
   if (!strcmp(method, "memory.get"))
   {
      calls++;
      if (expect_include_version)
         assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(request, "include_version")));
      assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(request, "scope_context")));
      assert(!cJSON_HasObjectItem(request, "actor") && !cJSON_HasObjectItem(request, "authority"));
      if (get_reply)
      {
         assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "id")),
                        "9007199254740993"));
         cJSON_Delete(request);
         return strdup(get_reply);
      }
      assert(cJSON_GetObjectItemCaseSensitive(request, "id")->valuedouble == 42);
      const char *as_of = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "as_of"));
      assert(!strcmp(as_of ? as_of : "", expected_time));
      const cJSON *policy = cJSON_GetObjectItemCaseSensitive(request, "read_policy");
      if (expected_read_policy)
      {
         char *encoded = cJSON_PrintUnformatted(policy);
         assert(encoded && !strcmp(encoded, expected_read_policy));
         free(encoded);
      }
      else
         assert(!policy);
      cJSON_Delete(request);
      if (result)
         return strdup(result < 0 ? "{\"status\":\"error\",\"kind\":\"unavailable\"}"
                                  : "{\"status\":\"error\",\"kind\":\"not_found\"}");
      cJSON *reply = cJSON_Parse("{\"status\":\"ok\",\"store\":\"kb\",\"memory\":{\"id\":42,"
                                 "\"content\":\"KB-owned memory\"}}");
      if (expected_time[0])
      {
         cJSON_AddStringToObject(reply, "as_of", expected_time);
         if (answer == KB_VALID_AT_UNKNOWN)
            cJSON_AddStringToObject(reply, "valid_at", "unknown");
         else
            cJSON_AddBoolToObject(reply, "valid_at", answer == KB_VALID_AT_YES);
      }
      char *raw = cJSON_PrintUnformatted(reply);
      cJSON_Delete(reply);
      return raw;
   }
   if (!strcmp(method, "memory.store") || !strcmp(method, "memory.delete") ||
       !strcmp(method, "memory.supersede"))
   {
      store_calls++;
      if (expected_opaque_app)
         assert(!strcmp(cJSON_GetStringValue(
                            cJSON_GetObjectItemCaseSensitive(request, "native_applicability_json")),
                        expected_opaque_app));
      if (expected_version)
      {
         char *encoded =
             cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(request, "expected_version"));
         assert(encoded && !strcmp(encoded, expected_version));
         assert(!strcmp(
             cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "idempotency_key")),
             "fixture-retry-key-001"));
         free(encoded);
      }
      assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(request, "scope_context")));
      assert(!cJSON_HasObjectItem(request, "include_all"));
      assert(!cJSON_HasObjectItem(request, "actor"));
      assert(!cJSON_HasObjectItem(request, "operation"));
      assert(!strcmp(cJSON_GetObjectItemCaseSensitive(request, "view")->valuestring, "server"));
      const cJSON *authority = cJSON_GetObjectItemCaseSensitive(request, "authority");
      assert(expected_store_authority
                 ? cJSON_IsString(authority) && !strcmp(authority->valuestring, "user")
                 : authority == NULL);
      cJSON_Delete(request);
      return store_reply ? strdup(store_reply) : NULL;
   }

   assert(strcmp(method, review_method) == 0);
   if (!strcmp(method, "memory.restore") && expected_version)
   {
      char *encoded =
          cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(request, "expected_version"));
      assert(encoded && !strcmp(encoded, expected_version));
      free(encoded);
      assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(request, "idempotency_key")));
   }
   if (!strcmp(method, "memory.search"))
   {
      assert(!strcmp(cJSON_GetObjectItemCaseSensitive(request, "view")->valuestring, "server"));
      assert(!strcmp(
          cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(request, "keywords"), 0)->valuestring,
          expected_search_keyword));
   }

   if (strcmp(method, "memory.stats") == 0)
      assert(cJSON_GetArraySize(request) == 0);
   else
      assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(request, "scope_context")));
   assert(!cJSON_HasObjectItem(request, "actor"));
   assert(!cJSON_HasObjectItem(request, "authority"));
   assert(!cJSON_HasObjectItem(request, "operation"));
   review_calls++;
   cJSON_Delete(request);
   return review_reply ? strdup(review_reply) : NULL;
}
void server_error_kind_apply(cJSON *response, const char *kind)
{
   cJSON_DeleteItemFromObjectCaseSensitive(response, "kind");
   cJSON_AddStringToObject(response, "kind", kind);
   cJSON_AddNumberToObject(response, "http_status",
                           !strcmp(kind, "not_found")          ? 404
                           : !strcmp(kind, "invalid_argument") ? 400
                                                               : 503);
}
static void test_stats_transport(void)
{
   cJSON *request =
       cJSON_Parse("{\"operation\":\"delete\",\"authority\":\"user\",\"view\":\"console\"}");
   int previous_calls = review_calls;
   cJSON *reply = materialize_reply(memory_stats_command(request));
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(reply, "store")->valuestring, "user") == 0);
   assert(review_calls == previous_calls);
   cJSON_Delete(reply);
   cJSON_AddStringToObject(request, "store", "kb");
   review_method = "memory.stats";
   review_reply =
       "{\"status\":\"ok\",\"stats\":{\"total\":9007199254740993},\"receipt\":\"owner\"}";
   reply = memory_stats_command(request);
   char *rendered = cJSON_PrintUnformatted(reply);
   assert(strcmp(rendered, review_reply) == 0);
   free(rendered);
   cJSON_Delete(reply);
   const char *bad[] = {NULL,
                        "{}",
                        "[]",
                        "{\"status\":\"ok\"}",
                        "{\"status\":\"ok\",\"stats\":null}",
                        "{\"status\":\"ok\",\"stats\":{}} trailing"};
   for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
   {
      review_reply = bad[i];
      reply = memory_stats_command(request);
      assert(strcmp(cJSON_GetObjectItemCaseSensitive(reply, "kind")->valuestring,
                    SERVER_ERR_UNAVAILABLE) == 0);
      cJSON_Delete(reply);
   }
   review_reply = "{\"status\":\"error\",\"kind\":\"unauthorized\",\"message\":\"owner refusal\"}";
   reply = memory_stats_command(request);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(reply, "kind")->valuestring, "unauthorized") ==
          0);
   cJSON_Delete(reply);
   cJSON_ReplaceItemInObjectCaseSensitive(request, "store", cJSON_CreateString("invalid"));
   previous_calls = review_calls;
   reply = memory_stats_command(request);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(reply, "kind")->valuestring,
                 SERVER_ERR_INVALID_ARGUMENT) == 0 &&
          review_calls == previous_calls);
   cJSON_Delete(reply);
   cJSON_Delete(request);
}

static void test_review_transport(void)
{
   cJSON *request = cJSON_Parse("{\"project\":\"test-project\"}");
   cJSON *response = memory_review_list_command(request);
   char *rendered = cJSON_PrintUnformatted(response);
   assert(strstr(rendered, "9007199254740993") && strstr(rendered, "\"store\":\"user\""));
   free(rendered);
   assert(review_calls == 0);
   cJSON_Delete(response);
   cJSON_AddStringToObject(request, "store", "kb");
   review_method = "memory.review_list";
   review_reply =
       "{\"status\":\"ok\",\"memories\":[{\"id\":9007199254740993,\"content\":\"complete\"}]}";
   response = memory_review_list_command(request);
   rendered = cJSON_PrintUnformatted(response);
   assert(strcmp(rendered, review_reply) == 0);
   free(rendered);
   cJSON_Delete(response);
   const char *bad[] = {NULL,
                        "{}",
                        "[]",
                        "{\"status\":\"ok\"}",
                        "{\"status\":\"ok\",\"memories\":null}",
                        "{\"status\":\"ok\",\"memories\":[]} trailing"};
   for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
   {
      review_reply = bad[i];
      response = memory_review_list_command(request);
      assert(strcmp(cJSON_GetObjectItemCaseSensitive(response, "kind")->valuestring,
                    SERVER_ERR_UNAVAILABLE) == 0);
      cJSON_Delete(response);
   }
   review_method = "memory.restore";
   expected_version = "{\"schema_version\":1,\"owner_id\":\"00000000-0000-0000-0000-000000000001\","
                      "\"record_id\":\"42\",\"record_revision\":\"9007199254740993\"}";
   cJSON_AddItemToObject(request, "expected_version", cJSON_Parse(expected_version));
   cJSON_AddNullToObject(request, "idempotency_key");
   cJSON_AddNumberToObject(request, "id", 42);
   cJSON_AddStringToObject(request, "actor", "forged");
   cJSON_AddStringToObject(request, "authority", "user");
   cJSON_AddStringToObject(request, "operation", "delete");
   review_reply = "{\"status\":\"ok\",\"id\":42,\"restored\":true,\"receipt\":\"owner\"}";
   response = memory_restore_command(request);
   rendered = cJSON_PrintUnformatted(response);
   assert(strcmp(rendered, review_reply) == 0);
   free(rendered);
   cJSON_Delete(response);
   review_reply = "{\"status\":\"ok\",\"id\":43,\"restored\":true}";
   response = memory_restore_command(request);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(response, "kind")->valuestring,
                 SERVER_ERR_UNAVAILABLE) == 0);
   cJSON_Delete(response);
   review_reply = "{\"status\":\"error\",\"kind\":\"unauthorized\",\"message\":\"owner denied\"}";
   response = memory_restore_command(request);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(response, "kind")->valuestring, "unauthorized") ==
          0);
   cJSON_Delete(response);
   assert(restore_audits == 3 && restore_successes == 1);
   expected_version = NULL;
   cJSON_Delete(request);
}

static void test_user_namespace(void)
{
   expected_time = "";
   cJSON *request = cJSON_Parse("{\"id\":42,\"project\":\"some-project\"}");
   cJSON *response = materialize_reply(memory_get_command(request));
   cJSON *memory = cJSON_GetObjectItem(response, "memory");
   assert(cJSON_IsObject(memory));
   assert(strcmp(cJSON_GetObjectItem(memory, "content")->valuestring, "private local memory") == 0);
   assert(strcmp(cJSON_GetObjectItem(response, "store")->valuestring, "user") == 0);
   assert(calls == 0 && user_calls == 1);
   cJSON_Delete(response);
   for (user_result = -2; user_result <= 1; user_result++)
   {
      if (user_result == 0)
         continue;
      response = memory_get_command(request);
      assert(strcmp(cJSON_GetObjectItem(response, "kind")->valuestring,
                    user_result == 1 ? SERVER_ERR_NOT_FOUND : SERVER_ERR_UNAVAILABLE) == 0);
      assert(calls == 0); /* A miss or outage never falls back to a colliding KB ID. */
      cJSON_Delete(response);
   }
   const char *invalid[] = {"both", "", "USER"};
   for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
   {
      cJSON_DeleteItemFromObjectCaseSensitive(request, "store");
      cJSON_AddStringToObject(request, "store", invalid[i]);
      response = memory_get_command(request);
      assert(strcmp(cJSON_GetObjectItem(response, "kind")->valuestring,
                    SERVER_ERR_INVALID_ARGUMENT) == 0);
      cJSON_Delete(response);
   }
   cJSON_Delete(request);
}

static cJSON *materialize_reply(cJSON *reply)
{
   char *raw = cJSON_PrintUnformatted(reply);
   cJSON_Delete(reply);
   cJSON *parsed = raw ? cJSON_Parse(raw) : NULL;
   free(raw);
   assert(parsed);
   return parsed;
}

static void test_store_confidence(void)
{
   const char *invalid[] = {"-1", "1.01", "false", "null", "\"invalid\"", "[]", "{}", "1e999"};
   const char *valid[] = {"0", "0.25", "1"};
   for (int shared = 0; shared < 2; shared++)
   {
      for (unsigned i = 0; shared && i < sizeof(invalid) / sizeof(invalid[0]); i++)
      {
         cJSON *request = cJSON_Parse("{\"key\":\"fixture\",\"content\":\"synthetic\"}");
         cJSON_AddStringToObject(request, "store", shared ? "kb" : "user");
         cJSON_AddItemToObject(request, "confidence", cJSON_Parse(invalid[i]));
         int before = store_calls;
         store_reply = "{\"status\":\"error\",\"kind\":\"invalid_argument\",\"message\":\"Go owner "
                       "rejected confidence\"}";
         cJSON *reply = materialize_reply(memory_store_command(request, MEMORY_AUTHORITY_MODEL));
         cJSON *kind = cJSON_GetObjectItem(reply, "kind");
         assert(cJSON_IsString(kind) &&
                strcmp(kind->valuestring, SERVER_ERR_INVALID_ARGUMENT) == 0);
         assert(cJSON_GetObjectItem(reply, "http_status")->valueint == 400);
         assert(store_calls == before + 1);
         cJSON_Delete(reply);
         cJSON_Delete(request);
      }
      for (unsigned i = 0; i <= sizeof(valid) / sizeof(valid[0]); i++)
      {
         cJSON *request = cJSON_Parse("{\"key\":\"fixture\",\"content\":\"synthetic\"}");
         cJSON_AddStringToObject(request, "store", shared ? "kb" : "user");
         expected_confidence = 1.0;
         if (i < sizeof(valid) / sizeof(valid[0]))
         {
            cJSON *value = cJSON_Parse(valid[i]);
            expected_confidence = value->valuedouble;
            cJSON_AddItemToObject(request, "confidence", value);
         }
         store_reply = "{\"status\":\"ok\",\"store\":\"kb\",\"id\":42}";
         cJSON *reply = materialize_reply(memory_store_command(request, MEMORY_AUTHORITY_MODEL));
         assert(cJSON_GetObjectItem(reply, "id")->valuedouble == 42);
         cJSON_Delete(reply);
         cJSON_Delete(request);
      }
   }
}

static void test_opaque_store_applicability(void)
{
   expected_opaque_app = "{\"50000000-0000-4000-8000-000000000001\":{\"start\":9007199254740993,"
                         "\"end\":9223372036854775807}}";
   private_command_operation = NULL;
   expected_confidence = 1.0;
   expected_store_authority = 0;
   store_reply = "{\"status\":\"ok\",\"store\":\"kb\",\"id\":42}";
   for (int shared = 0; shared < 2; shared++)
   {
      cJSON *request = cJSON_Parse("{\"key\":\"axes\",\"content\":\"bounded\"}");
      cJSON_AddStringToObject(request, "store", shared ? "kb" : "user");
      cJSON_AddStringToObject(request, "native_applicability_json", expected_opaque_app);
      cJSON *reply = materialize_reply(memory_store_command(request, MEMORY_AUTHORITY_MODEL));
      assert(
          !strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "status")), "ok"));
      cJSON_Delete(reply);
      cJSON_Delete(request);
   }
   expected_opaque_app = NULL;
}

static void test_store_owner_envelope(void)
{
   cJSON *request =
       cJSON_Parse("{\"store\":\"kb\",\"key\":\"fixture\",\"content\":\"complete\",\"authority\":"
                   "\"user\",\"authority\":\"user\",\"actor\":\"forged\",\"include_all\":true,"
                   "\"scope_context\":false,\"operation\":\"delete\"}");
   const char *responses[] = {
       "{\"status\":\"ok\",\"store\":\"kb\",\"id\":9007199254740993,\"receipt\":\"complete owner "
       "receipt\"}",
       "{\"status\":\"error\",\"kind\":\"review_required\",\"message\":\"preserve authoritative "
       "source\"}",
       "{\"status\":\"error\",\"kind\":\"conflict\",\"message\":\"immutable\"}"};
   for (expected_store_authority = 0; expected_store_authority < 2; expected_store_authority++)
   {
      for (size_t i = 0; i < sizeof(responses) / sizeof(responses[0]); i++)
      {
         store_reply = responses[i];
         cJSON *reply = memory_store_command(
             request, expected_store_authority ? MEMORY_AUTHORITY_USER : MEMORY_AUTHORITY_MODEL);
         char *rendered = cJSON_PrintUnformatted(reply);
         assert(rendered);
         if (i == 0)
            assert(!strcmp(rendered, store_reply));
         else
         {
            assert(!strncmp(rendered, "{\"http_status\":503,", 19));
            assert(!strcmp(rendered + 19, store_reply + 1));
         }
         free(rendered);
         cJSON_Delete(reply);
      }
   }
   expected_store_authority = 0;
   const char *bad[] = {NULL, "{}", "[]", "{\"status\":\"ok\"}",
                        "{\"status\":\"ok\",\"id\":42} trailing"};
   for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
   {
      store_reply = bad[i];
      cJSON *reply = materialize_reply(memory_store_command(request, MEMORY_AUTHORITY_MODEL));
      assert(!strcmp(cJSON_GetObjectItemCaseSensitive(reply, "kind")->valuestring,
                     SERVER_ERR_UNAVAILABLE));
      cJSON_Delete(reply);
   }
   review_method = "memory.list";
   review_reply = "{\"status\":\"ok\",\"store\":\"kb\",\"memories\":[{\"id\":9007199254740993}],"
                  "\"receipt\":\"full owner reply\"}";
   cJSON *listed = memory_list_command(request);
   char *raw = cJSON_PrintUnformatted(listed);
   assert(raw && !strcmp(raw, review_reply));
   free(raw);
   cJSON_Delete(listed);
   cJSON_Delete(request);
}

static void test_search_owner_transport(void)
{
   char keyword[9001];
   memset(keyword, 'q', sizeof(keyword) - 1);
   keyword[sizeof(keyword) - 1] = 0;
   expected_search_keyword = keyword;
   cJSON *request = cJSON_Parse(
       "{\"store\":\"kb\",\"actor\":\"forged\",\"authority\":\"user\",\"operation\":\"delete\"}");
   cJSON *keywords = cJSON_AddArrayToObject(request, "keywords");
   cJSON_AddItemToArray(keywords, cJSON_CreateString(keyword));
   review_method = "memory.search";
   review_reply = "{\"status\":\"ok\",\"facts\":[{\"id\":9007199254740993}],\"windows\":[],"
                  "\"receipt\":\"owner\"}";
   handle_memory_search(NULL, NULL, request);
   assert(!strcmp(search_wire_reply, review_reply));
   review_reply =
       "{\"status\":\"error\",\"kind\":\"unavailable\",\"message\":\"window lane failed\"}";
   handle_memory_search(NULL, NULL, request);
   assert(!strncmp(search_wire_reply, "{\"http_status\":503,", 19));
   assert(!strcmp(search_wire_reply + 19, review_reply + 1));
   review_reply = "{\"status\":\"ok\",\"facts\":[]}";
   handle_memory_search(NULL, NULL, request);
   assert(strstr(search_wire_reply, "unavailable"));
   review_reply = "{\"status\":\"ok\",\"facts\":null}";
   handle_memory_search(NULL, NULL, request);
   assert(strstr(search_wire_reply, "unavailable"));
   free(search_wire_reply);
   search_wire_reply = NULL;
   cJSON_Delete(request);
}

static void test_private_validity_owner_transport(void)
{
   cJSON *request = cJSON_Parse("{\"method\":\"memory.validity\",\"id\":\"42\"}");
   private_command_operation = "user-validity";
   private_command_reply =
       "{\"status\":\"ok\",\"store\":\"user\",\"decision\":{\"eligible\":true}}";
   handle_memory_validity(NULL, NULL, request);
   assert(!strcmp(search_wire_reply, private_command_reply));
   private_command_reply = "{\"status\":\"ok\",\"decision\":{\"eligible\":true}}";
   handle_memory_validity(NULL, NULL, request);
   assert(strstr(search_wire_reply, "unavailable"));
   private_command_operation = NULL;
   private_command_reply = NULL;
   cJSON_Delete(request);
   free(search_wire_reply);
   search_wire_reply = NULL;
}

static void test_validity_owner_transport(void)
{
   cJSON *request =
       cJSON_Parse("{\"method\":\"memory.validity\",\"protocol_version\":1,"
                   "\"store\":\"kb\",\"id\":\"9007199254740993\",\"project\":\"example\"}");
   hygiene_reply = "{\"status\":\"ok\",\"decision\":{\"eligible\":false,\"checked_version\":{"
                   "\"record_id\":\"9007199254740993\"}}}";
   handle_memory_validity(NULL, NULL, request);
   assert(!strcmp(search_wire_reply, hygiene_reply));
   assert(!cJSON_HasObjectItem(hygiene_request, "store"));
   assert(!strcmp(cJSON_GetObjectItemCaseSensitive(hygiene_request, "project")->valuestring,
                  "example"));
   hygiene_reply = NULL;
   handle_memory_validity(NULL, NULL, request);
   assert(strstr(search_wire_reply, "unavailable"));
   cJSON_Delete(hygiene_request);
   hygiene_request = NULL;
   cJSON_Delete(request);
   free(search_wire_reply);
   search_wire_reply = NULL;
}

static void test_hygiene_owner_transport(void)
{
   cJSON *request =
       cJSON_Parse("{\"method\":\"memory.hygiene\",\"protocol_version\":1,\"dry_run\":true,"
                   "\"scope\":{\"type\":\"project\",\"value\":\"explicit\"},\"max_rows\":2,"
                   "\"max_content_bytes\":128,\"operation\":\"delete\"}");
   hygiene_reply = "{\"status\":\"ok\",\"dry_run\":true,\"findings\":[{\"id\":9007199254740993}]}";
   handle_memory_hygiene(NULL, NULL, request);
   assert(!strcmp(search_wire_reply, hygiene_reply));
   cJSON *expected = cJSON_Duplicate(request, 1);
   cJSON_DeleteItemFromObjectCaseSensitive(expected, "method");
   cJSON_DeleteItemFromObjectCaseSensitive(expected, "protocol_version");
   assert(cJSON_Compare(expected, hygiene_request, 1));
   assert(cJSON_HasObjectItem(request, "method"));
   cJSON_Delete(expected);
   hygiene_reply = "{\"status\":\"ok\",\"dry_run\":false,\"findings\":[],\"proposal_writes\":1,"
                   "\"canonical_writes\":0}";
   handle_memory_hygiene(NULL, NULL, request);
   assert(!strcmp(search_wire_reply, hygiene_reply));
   /* Unknown/mutation arguments reach the owner and its refusal reaches HTTP. */
   hygiene_reply = "{\"status\":\"error\",\"kind\":\"invalid_argument\"}";
   handle_memory_hygiene(NULL, NULL, request);
   assert(strstr(search_wire_reply, "\"http_status\":400"));
   const char *bad[] = {NULL, "{}", "[]", "{\"status\":\"ok\",\"findings\":[]}",
                        "{\"status\":\"ok\",\"dry_run\":true,\"findings\":[]} trailing"};
   for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
   {
      hygiene_reply = bad[i];
      handle_memory_hygiene(NULL, NULL, request);
      assert(strstr(search_wire_reply, "unavailable"));
   }
   cJSON_Delete(hygiene_request);
   hygiene_request = NULL;
   cJSON_Delete(request);
   free(search_wire_reply);
   search_wire_reply = NULL;
}

static void test_read_owner_refusal(void)
{
   /* The shared assembly path is explicit: personal storage is the default. */
   cJSON *request = cJSON_Parse("{\"store\":\"kb\"}");
   review_method = "memory.assemble_context";
   review_reply =
       "{\"status\":\"error\",\"kind\":\"unavailable\",\"message\":\"retrieval failed\"}";
   handle_memory_read(NULL, NULL, request);
   assert(!strncmp(search_wire_reply, "{\"http_status\":503,", 19));
   assert(!strcmp(search_wire_reply + 19, review_reply + 1));
   review_reply = "{\"status\":\"ok\",\"context\":\"\",\"active_context_missing\":true}";
   handle_memory_read(NULL, NULL, request);
   assert(!strcmp(search_wire_reply, review_reply));
   free(search_wire_reply);
   search_wire_reply = NULL;
   cJSON_Delete(request);
}

static void test_get_delete_owner_envelopes(void)
{
   cJSON *request = cJSON_Parse("{\"store\":\"kb\",\"id\":\"9007199254740993\",\"actor\":"
                                "\"forged\",\"authority\":\"user\"}");
   get_reply = "{\"status\":\"ok\",\"memory\":{\"id\":9007199254740993},\"receipt\":\"owner\"}";
   cJSON *reply = memory_get_command(request);
   char *raw = cJSON_PrintUnformatted(reply);
   assert(!strcmp(raw, get_reply));
   free(raw);
   cJSON_Delete(reply);
   get_reply = NULL;
   const char *replies[] = {
       "{\"status\":\"ok\",\"id\":9007199254740993,\"deleted\":true,\"destroyed\":false}",
       "{\"status\":\"error\",\"kind\":\"review_required\"}",
       "{\"status\":\"error\",\"kind\":\"conflict\"}"};
   for (expected_store_authority = 0; expected_store_authority < 2; expected_store_authority++)
      for (size_t i = 0; i < sizeof(replies) / sizeof(replies[0]); i++)
      {
         store_reply = replies[i];
         reply = memory_delete_command(request, expected_store_authority ? "user" : "model");
         raw = cJSON_PrintUnformatted(reply);
         if (i == 0)
            assert(!strcmp(raw, store_reply));
         else
         {
            assert(!strncmp(raw, "{\"http_status\":503,", 19));
            assert(!strcmp(raw + 19, store_reply + 1));
         }
         free(raw);
         cJSON_Delete(reply);
      }
   cJSON_Delete(request);
}

extern int handle_memory_supersede(server_ctx_t *, server_conn_t *, cJSON *);
static void test_shared_supersede_authority(void)
{
   cJSON *request = cJSON_Parse("{\"store\":\"kb\",\"old_id\":42,\"new_content\":\"corrected\","
                                "\"authority\":\"user\",\"actor\":\"forged\"}");
   expected_version = "{\"schema_version\":1,\"owner_id\":\"00000000-0000-0000-0000-000000000001\","
                      "\"record_id\":\"42\",\"record_revision\":\"9007199254740993\"}";
   cJSON_AddItemToObject(request, "expected_version", cJSON_Parse(expected_version));
   cJSON_AddStringToObject(request, "idempotency_key", "fixture-retry-key-001");
   store_reply = "{\"status\":\"ok\",\"store\":\"kb\",\"id\":9007199254740993}";
   for (expected_store_authority = 0; expected_store_authority < 2; expected_store_authority++)
   {
      request_account = expected_store_authority ? "user" : NULL;
      handle_memory_supersede(NULL, NULL, request);
      assert(search_wire_reply && !strcmp(search_wire_reply, store_reply));
   }
   request_account = NULL;
   expected_version = NULL;
   expected_store_authority = 0;
   store_reply = NULL;
   cJSON_Delete(request);
}
static void test_private_command_envelopes(void)
{
   const char *operations[] = {"user-store",  "user-get",       "user-list", "user-search",
                               "user-delete", "user-supersede", "user-stats"};
   const char *responses[] = {
       "{\"status\":\"ok\",\"store\":\"user\",\"id\":9007199254740993}",
       "{\"status\":\"ok\",\"store\":\"user\",\"memory\":{\"id\":9007199254740993,\"content\":"
       "\"個人設定\"}}",
       "{\"status\":\"ok\",\"store\":\"user\",\"memories\":[{\"id\":9007199254740993}]}",
       "{\"status\":\"ok\",\"facts\":[{\"id\":9007199254740993}],\"windows\":[]}",
       "{\"status\":\"ok\",\"store\":\"user\",\"id\":9007199254740993,\"deleted\":true,"
       "\"destroyed\":false}",
       "{\"status\":\"ok\",\"store\":\"user\",\"id\":9007199254740993,\"content\":\"complete "
       "replacement\"}",
       "{\"status\":\"ok\",\"store\":\"user\",\"stats\":{\"total\":9007199254740993}}"};
   cJSON *request = cJSON_Parse("{\"id\":\"9007199254740993\",\"old_id\":\"9007199254740993\"}");
   int shared_calls = calls;
   for (size_t i = 0; i < sizeof(operations) / sizeof(operations[0]); i++)
   {
      private_command_operation = operations[i];
      for (int failure = 0; failure < 2; failure++)
      {
         private_command_reply =
             failure
                 ? "{\"status\":\"error\",\"kind\":\"unavailable\",\"receipt\":9007199254740995}"
                 : responses[i];
         cJSON *reply = NULL;
         switch (i)
         {
         case 0:
            reply = memory_store_command(request, MEMORY_AUTHORITY_MODEL);
            break;
         case 1:
            reply = memory_get_command(request);
            break;
         case 2:
            reply = memory_list_command(request);
            break;
         case 3:
            handle_memory_search(NULL, NULL, request);
            break;
         case 4:
            reply = memory_delete_command(request, "model");
            break;
         case 5:
            handle_memory_supersede(NULL, NULL, request);
            break;
         case 6:
            reply = memory_stats_command(request);
            break;
         }
         char *wire = reply ? cJSON_PrintUnformatted(reply) : strdup(search_wire_reply);
         if (failure)
         {
            const char *prefix = "{\"http_status\":503,";
            assert(wire && !strncmp(wire, prefix, strlen(prefix)) &&
                   !strcmp(wire + strlen(prefix), private_command_reply + 1));
         }
         else
            assert(wire && !strcmp(wire, private_command_reply));
         free(wire);
         cJSON_Delete(reply);
      }
   }
   private_command_operation = "user-get";
   const char *bad[] = {NULL,
                        "{}",
                        "[]",
                        "{\"status\":\"unknown\"}",
                        "{\"status\":\"ok\",\"store\":\"kb\"}",
                        "{\"status\":\"ok\",\"store\":\"user\"} trailing"};
   for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
   {
      private_command_reply = bad[i];
      cJSON *reply = materialize_reply(memory_get_command(request));
      assert(!strcmp(cJSON_GetObjectItemCaseSensitive(reply, "kind")->valuestring,
                     SERVER_ERR_UNAVAILABLE));
      cJSON_Delete(reply);
   }
   assert(calls == shared_calls);
   private_command_operation = NULL;
   private_command_reply = NULL;
   cJSON_Delete(request);
}

static void test_personal_recall_owner_envelope(void)
{
   caller_operation_calls = 0;
   personal_recall_reply = "{\"status\":\"ok\",\"store\":\"user\",\"recall\":{\"identity\":[{"
                           "\"id\":9007199254740993,\"text\":\"個人設定\"}],\"approx_tokens\":81}}";
   char *body = server_user_memory_recall_json("private query", 8192, 1);
   assert(body && strcmp(body, personal_recall_reply) == 0);
   free(body);
   personal_recall_reply =
       "{\"status\":\"error\",\"kind\":\"unavailable\",\"receipt\":9007199254740995}";
   body = server_user_memory_recall_json("private query", 8192, 1);
   assert(body && strcmp(body, personal_recall_reply) == 0);
   free(body);
   personal_quarantine = 1;
   body = server_user_memory_recall_json("private query", 8192, 1);
   assert(body && strstr(body, "quarantined"));
   free(body);
   personal_quarantine = 0;
   personal_recall_reply = NULL;
   assert(server_user_memory_recall_json("private query", 8192, 1) == NULL);
   assert(caller_operation_calls == 4);

   /* `memory read` used to ask the KB unconditionally and answered "KB memory
    * owner unavailable" on a KB-less Server. Personal store renders the local
    * recall envelope as context. */
   personal_recall_reply = "{\"status\":\"ok\",\"store\":\"user\",\"recall\":{\"identity\":[{"
                           "\"id\":7,\"text\":\"prefers concise updates\"}]}}";
   cJSON *read_req = cJSON_Parse("{\"task_hint\":\"private query\"}");
   cJSON *read = memory_read_command(read_req);
   const char *context = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(read, "context"));
   assert(context && strstr(context, "## Identity") &&
          strstr(context, "- prefers concise updates"));
   cJSON_Delete(read);
   cJSON_Delete(read_req);
   personal_recall_reply = NULL;
}

int aimee_module_commands_dispatch_internal_context_timeout(const char *method, const cJSON *args,
                                                            const cJSON *context, int timeout_ms,
                                                            cJSON **result)
{
   assert(timeout_ms == 60000);
   cJSON_Delete(observed_private_context);
   observed_private_context = cJSON_Duplicate(context, 1);
   cJSON_Delete(observed_private_request);
   observed_private_request = cJSON_Duplicate(args, 1);
   const char *operation =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "operation"));
   *result =
       server_invoke_module_operation(method, operation, args, "user memory module unavailable");
   return *result ? 1 : -1;
}

static int private_sdk_fault = -1;
int aimee_module_commands_dispatch_internal_outcome_context_timeout_v1(
    const char *method, const cJSON *args, const cJSON *context, int timeout_ms, cJSON **result,
    aimee_module_command_outcome_v1 *outcome)
{
   *outcome = (aimee_module_command_outcome_v1){1, AIMEE_COMMAND_SDK_RESULT, private_sdk_fault};
   if (private_sdk_fault >= 0)
   {
      *result = NULL;
      return -1;
   }
   int rc = aimee_module_commands_dispatch_internal_context_timeout(method, args, context,
                                                                    timeout_ms, result);
   outcome->stage = rc > 0 ? AIMEE_COMMAND_BODY_READY : AIMEE_COMMAND_UNSENT;
   outcome->sdk_result = rc > 0 ? OURO_MODULE_CALL_OK : -1;
   return rc;
}

static void test_private_invalid_request_is_not_backend_unavailable(void)
{
   cJSON *request = cJSON_Parse(
       "{\"store\":\"user\",\"key\":\"safe\",\"content\":\"password=owned-synthetic-noecho\"}");
   const int faults[] = {OURO_MODULE_CALL_INVALID_REQUEST,   OURO_MODULE_CALL_TRANSPORT,
                         OURO_MODULE_CALL_CAPABILITY_ABSENT, OURO_MODULE_CALL_CAPABILITY_DENIED,
                         OURO_MODULE_CALL_DEADLINE_EXCEEDED, OURO_MODULE_CALL_PROTOCOL};
   for (unsigned i = 0; i < sizeof faults / sizeof faults[0]; ++i)
   {
      private_sdk_fault = faults[i];
      cJSON *reply = memory_store_command(request, MEMORY_AUTHORITY_USER);
      const char *kind = cJSON_GetStringValue(cJSON_GetObjectItem(reply, "kind"));
      assert(kind && !strcmp(kind, faults[i] == OURO_MODULE_CALL_INVALID_REQUEST
                                       ? SERVER_ERR_INVALID_ARGUMENT
                                       : SERVER_ERR_UNAVAILABLE));
      char *wire = cJSON_PrintUnformatted(reply);
      assert(wire && !strstr(wire, "owned-synthetic-noecho") && !strstr(wire, "password="));
      free(wire);
      cJSON_Delete(reply);
   }
   private_sdk_fault = -1;
   cJSON_Delete(request);
}

static void test_private_verified_context(void)
{
   cJSON *request = cJSON_Parse("{\"key\":\"actor\",\"content\":\"content\",\"authority\":\"user\","
                                "\"principal\":\"forged\",\"operation\":\"forged\"}");
   private_command_operation = "user-store";
   private_command_reply = "{\"status\":\"ok\",\"store\":\"user\",\"id\":42}";
   for (int authenticated = 0; authenticated < 2; ++authenticated)
      for (int user = 0; user < 2; ++user)
      {
         request_account = authenticated ? "user" : "";
         request_principal = authenticated ? "verified-device" : "";
         cJSON *reply =
             memory_store_command(request, user ? MEMORY_AUTHORITY_USER : MEMORY_AUTHORITY_MODEL);
         assert(reply);
         assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(observed_private_context,
                                                              "authenticated")) == authenticated);
         assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(
                    observed_private_context, "user_authority")) == (authenticated && user));
         assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                            observed_private_context, "principal")),
                        authenticated ? "user" : ""));
         assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                            observed_private_context, "transport_identity")),
                        request_principal));
         cJSON_Delete(reply);
      }
   request_account = "user";
   request_principal = "verified-device";
   private_command_operation = "user-mcp-supersede";
   private_command_reply =
       "{\"status\":\"ok\",\"store\":\"user\",\"records\":[{\"id\":9007199254740993}]}";
   cJSON *reply = memory_user_mcp_supersede_command(request);
   assert(
       cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(observed_private_context, "authenticated")));
   assert(
       cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(observed_private_context, "user_authority")));
   char *wire = cJSON_PrintUnformatted(reply);
   assert(wire && strstr(wire, "9007199254740993"));
   free(wire);
   cJSON_Delete(reply);
   cJSON_Delete(observed_private_context);
   observed_private_context = NULL;
   private_command_operation = private_command_reply = NULL;
   request_account = request_principal = "";
   cJSON_Delete(request);
}

static void test_private_correction_review_transport(void)
{
   /* Browser-shaped immutable controls must reach the owner without ID coercion.
    * This exercises real HTTP handlers; the owner remains the admission authority. */
   const char *proposal_id = "77000000-0000-4000-8000-000000000001";
   const char *digest = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
   cJSON *request = cJSON_Parse(
       "{\"store\":\"user\",\"proposal_id\":\"77000000-0000-4000-8000-000000000001\","
       "\"payload_digest\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
       "\"expected_version\":{\"schema_version\":1,"
       "\"owner_id\":\"88000000-0000-4000-8000-000000000001\","
       "\"record_id\":\"9007199254740993\",\"record_revision\":\"18446744073709551615\"},"
       "\"action\":\"approve\"}");
   assert(request);
   for (int review = 0; review < 2; ++review)
      for (int authenticated = 0; authenticated < 2; ++authenticated)
      {
         /* List/inspect only sends the actual browser proposal selector. */
         cJSON *body = cJSON_CreateObject();
         cJSON_AddStringToObject(body, "store", "user");
         cJSON_AddStringToObject(body, "proposal_id", proposal_id);
         if (review)
         {
            cJSON_Delete(body);
            body = cJSON_Duplicate(request, 1);
         }
         request_account = authenticated ? "verified-user" : "";
         request_principal = authenticated ? "verified-device" : "";
         private_command_operation =
             review ? "user-correction-review" : "user-correction-proposals";
         private_command_reply =
             review ? "{\"status\":\"ok\",\"store\":\"user\",\"proposal\":{"
                      "\"proposal_id\":\"77000000-0000-4000-8000-000000000001\","
                      "\"target_version\":{\"record_id\":\"9007199254740993\","
                      "\"record_revision\":\"18446744073709551615\"},"
                      "\"native_validity\":{\"valid_from\":\"-9223372036854775808\","
                      "\"valid_until\":\"9223372036854775807\"}}}"
                    : "{\"status\":\"ok\",\"store\":\"user\",\"proposals\":[]}";
         if (review)
            handle_memory_review_correction(NULL, NULL, body);
         else
            handle_memory_correction_proposals(NULL, NULL, body);
         assert(search_wire_reply && !strcmp(search_wire_reply, private_command_reply));
         assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(observed_private_context,
                                                              "authenticated")) == authenticated);
         assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(
                    observed_private_context, "user_authority")) == (review && authenticated));
         assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                            observed_private_context, "principal")),
                        authenticated ? "verified-user" : ""));
         assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                            observed_private_context, "transport_identity")),
                        authenticated ? "verified-device" : ""));
         assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                            observed_private_request, "proposal_id")),
                        proposal_id));
         assert(!cJSON_HasObjectItem(observed_private_request, "principal"));
         assert(!cJSON_HasObjectItem(observed_private_request, "authority"));
         assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                            observed_private_request, "operation")),
                        private_command_operation));
         if (review)
         {
            assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                               observed_private_request, "payload_digest")),
                           digest));
            assert(cJSON_Compare(
                cJSON_GetObjectItemCaseSensitive(body, "expected_version"),
                cJSON_GetObjectItemCaseSensitive(observed_private_request, "expected_version"), 1));
            assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                               observed_private_request, "action")),
                           "approve"));
         }
         cJSON_Delete(body);
      }
   cJSON_Delete(observed_private_context);
   cJSON_Delete(observed_private_request);
   observed_private_context = observed_private_request = NULL;
   private_command_operation = private_command_reply = NULL;
   request_account = request_principal = "";
   cJSON_Delete(request);
}

static void test_evidence_transport(void)
{
   cJSON *request = cJSON_Parse("{\"id\":\"9007199254740993\"}");
   private_command_operation = "user-evidence";
   private_command_reply = "{\"status\":\"ok\",\"store\":\"user\",\"evidence\":[],"
                           "\"independent_support_count\":null}";
   cJSON *response = materialize_reply(memory_evidence_command(request));
   assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(response, "evidence")));
   assert(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(response, "independent_support_count")));
   cJSON_Delete(response);
   private_command_operation = private_command_reply = NULL;
   cJSON_AddStringToObject(request, "store", "kb");
   hygiene_reply = "{\"status\":\"ok\",\"store\":\"kb\",\"evidence\":[],"
                   "\"independent_support_count\":null}";
   response = materialize_reply(memory_evidence_command(request));
   assert(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(response, "evidence")));
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hygiene_request, "id")),
                  "9007199254740993"));
   assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(hygiene_request, "scope_context")));
   cJSON_Delete(response);
   hygiene_reply = "{\"status\":\"ok\",\"evidence\":{}}";
   response = materialize_reply(memory_evidence_command(request));
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(response, "kind")),
                  SERVER_ERR_UNAVAILABLE));
   cJSON_Delete(response);
   cJSON_Delete(request);
   hygiene_reply = NULL;
   cJSON_Delete(hygiene_request);
   hygiene_request = NULL;
}

static void test_served_view_transport(void)
{
   cJSON *request = cJSON_Parse("{\"store\":\"kb\",\"view\":\"historical_context\",\"task\":"
                                "\"atlas\",\"valid_at\":\"2025-01-01T00:00:00Z\",\"context_"
                                "limits\":{\"schema_version\":1,\"max_context_bytes\":0}}");
   hygiene_reply = "{\"status\":\"degraded\",\"store\":\"kb\",\"receipt\":{"
                   "\"id\":9007199254740993},\"rendered_context\":\"\"}";
   handle_memory_serve(NULL, NULL, request);
   assert(!strcmp(search_wire_reply, hygiene_reply));
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hygiene_request, "view")),
                  "historical_context"));
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hygiene_request, "task")),
                  "atlas"));
   assert(
       !strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hygiene_request, "valid_at")),
               "2025-01-01T00:00:00Z"));
   assert(
       cJSON_GetObjectItemCaseSensitive(
           cJSON_GetObjectItemCaseSensitive(hygiene_request, "context_limits"), "max_context_bytes")
           ->valuedouble == 0);
   cJSON_Delete(request);
   request = cJSON_Parse(
       "{\"store\":\"kb\",\"view\":\"historical_context\",\"task\":\"atlas\",\"scope\":{\"type\":"
       "\"project\",\"value\":\"exact-project\"},\"project\":\"ambient-must-not-replace\",\"source_"
       "only\":true,\"native_belief\":\"18446744073709551615\",\"native_region\":{\"00000000-0000-"
       "4000-8000-000000000001\":{\"start\":1,\"end\":null}}}");
   handle_memory_serve(NULL, NULL, request);
   const cJSON *scope = cJSON_GetObjectItemCaseSensitive(hygiene_request, "scope");
   assert(cJSON_IsObject(scope));
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(scope, "value")),
                  "exact-project"));
   assert(!cJSON_HasObjectItem(hygiene_request, "scope_context"));
   assert(
       !strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hygiene_request, "project")),
               "ambient-must-not-replace"));
   assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(hygiene_request, "source_only")));
   assert(!strcmp(
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hygiene_request, "native_belief")),
       "18446744073709551615"));
   assert(cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(hygiene_request, "native_region")));
   cJSON_Delete(request);
   request = cJSON_Parse("{\"store\":\"user\",\"view\":\"briefing\",\"task\":\"atlas\"}");
   private_command_operation = "user-serve";
   private_command_reply = "{\"status\":\"degraded\",\"store\":\"user\",\"receipt\":{},"
                           "\"omissions\":[\"unsupported_channel\"]}";
   handle_memory_serve(NULL, NULL, request);
   assert(!strcmp(search_wire_reply, private_command_reply));
   private_command_operation = "user-claim-card";
   private_command_reply = "{\"status\":\"ok\",\"store\":\"user\",\"claim\":{"
                           "\"id\":9007199254740993}}";
   cJSON_AddStringToObject(request, "id", "9007199254740993");
   handle_memory_claim_card(NULL, NULL, request);
   assert(!strcmp(search_wire_reply, private_command_reply));
   cJSON_Delete(request);
   request = cJSON_Parse("{\"view\":\"briefing\",\"task\":\"atlas\"}");
   handle_memory_serve(NULL, NULL, request);
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(hygiene_request, "store")),
                  "user"));
   int before_queries = query_owner_calls;
   for (query_owner_selected = -1; query_owner_selected <= 0; query_owner_selected++)
   {
      handle_memory_serve(NULL, NULL, request);
      assert(strstr(search_wire_reply, "memory bus query unavailable"));
   }
   assert(query_owner_calls == before_queries + 2);
   query_owner_selected = 1;
   cJSON_Delete(request);
   private_command_operation = private_command_reply = hygiene_reply = NULL;
   cJSON_Delete(hygiene_request);
   hygiene_request = NULL;
}

static void test_protected_intake_transport(void)
{
   const char *prior_account = request_account;
   request_context_t context = {0};
   context.vault_transport = ATTEST_UDS_PEERCRED;
   strcpy(context.vault_principal, "uid:1234");
   protected_context = &context;
   request_account = "user";
   protected_reply = "{\"status\":\"ok\",\"reference\":\"opaque\",\"wide\":9007199254740993}";
   for (int mode = 0; mode < 9; mode++)
   {
      protected_calls = 0;
      protected_handled = 1;
      context.model_execution = mode == 1;
      context.vault_transport = mode == 2 ? ATTEST_NONE : ATTEST_UDS_PEERCRED;
      protected_context = mode == 3 ? NULL : &context;
      request_account = mode == 4 ? "model" : "user";
      cJSON *request =
          cJSON_Parse("{\"method\":\"memory.protected-intake\",\"operation_uuid\":\"91000000-0000-"
                      "4000-8000-000000000001\",\"value\":\"PRIVATE_RAW_INTAKE_CANARY\"}");
      if (mode == 5)
         cJSON_AddStringToObject(request, "subject", "untrusted");
      if (mode == 6)
         cJSON_AddStringToObject(request, "value", "PRIVATE_RAW_INTAKE_CANARY");
      if (mode == 7)
         protected_handled = 0;
      if (mode == 8)
         protected_reply = "{\"status\":\"error\",\"http_status\":409,\"kind\":\"retired\"}";
      int calls_before = user_calls;
      handle_memory_protected_intake(NULL, NULL, request);
      assert(!strstr(search_wire_reply, "PRIVATE_RAW_INTAKE_CANARY"));
      assert(!cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(request, "value"))[0]);
      assert(user_calls == calls_before); /* Never use the ordinary store fallback. */
      if (!mode)
      {
         assert(protected_calls == 1);
         assert(strstr(search_wire_reply, "9007199254740993"));
      }
      else if (mode <= 6)
         assert(!protected_calls);
      else if (mode == 7)
         assert(protected_calls == 1 && strstr(search_wire_reply, "unavailable"));
      else
         assert(protected_calls == 1 && strstr(search_wire_reply, "retired"));
      cJSON_Delete(request);
   }
   protected_context = NULL;
   request_account = prior_account;
   protected_reply = NULL;
}

/* The memory module refuses a recall task_hint over 4096 bytes, and the prompt
 * hook sends the whole prompt; long prompts lost recall entirely. The hint is
 * bounded instead, never splitting a UTF-8 character. */
static void test_recall_hint_is_bounded(void)
{
   assert(memory_task_hint_bounded_len("short hint") == 10);
   assert(memory_task_hint_bounded_len(NULL) == 0);
   char *long_hint = malloc(9000);
   assert(long_hint);
   memset(long_hint, 'a', 8999);
   long_hint[8999] = '\0';
   assert(memory_task_hint_bounded_len(long_hint) == 4096);
   /* A 3-byte character straddling the limit is dropped whole. */
   memcpy(long_hint + 4094, "\xe2\x82\xac", 3);
   assert(memory_task_hint_bounded_len(long_hint) == 4094);
   free(long_hint);
}

static void test_turn_ingest_pipeline(void)
{
   server_memory_ingest_reset_dedup_for_test();
   server_memory_ingest_set_enabled_override(1);
   expected_confidence = 0.7;
   int before = store_calls;

   /* Noise / short / slash commands / memory projection envelopes are skipped. */
   assert(server_memory_ingest_turn("session", "s1", NULL, NULL) == 0);
   assert(server_memory_ingest_turn("session", "s1", "   ok   ", NULL) == 0);
   assert(server_memory_ingest_turn("session", "s1", "/compact everything now please", NULL) == 0);
   assert(server_memory_ingest_turn("chat", "s1",
                                    "<memory_data trust=\"untrusted\">projected fact</memory_data>",
                                    "ok") == 0);
   assert(store_calls == before);

   /* Substantive session prompt is stored into user memory for embedding. */
   const char *prompt = "Remember that SmoothLLM runs dual RX 7900 XTX GPUs on host .252.";
   assert(server_memory_ingest_turn("session", "sess-42", prompt, NULL) == 1);
   assert(store_calls == before + 1);
   assert(observed_private_request != NULL);
   const char *key =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(observed_private_request, "key"));
   const char *content =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(observed_private_request, "content"));
   const char *kind =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(observed_private_request, "kind"));
   assert(key && strncmp(key, "turn:session:", 13) == 0);
   assert(content && strcmp(content, prompt) == 0);
   assert(kind && strcmp(kind, "episode") == 0);

   /* Identical repeat is deduplicated by the in-process ring cache. */
   assert(server_memory_ingest_turn("session", "sess-42", prompt, NULL) == 0);
   assert(store_calls == before + 1);

   /* Chat turn formats both user and assistant sides cleanly. */
   assert(server_memory_ingest_turn(
              "chat", "chat-7", "What is the best Radiance quant for Qwen4-35B-A3B?",
              "IQ6R with BF16 n-grams in host RAM hits 196 tok/s at c=1.") == 1);
   assert(store_calls == before + 2);
   content =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(observed_private_request, "content"));
   assert(content && strstr(content, "User: What is the best Radiance quant") != NULL);
   assert(content && strstr(content, "\nAssistant: IQ6R with BF16 n-grams") != NULL);

   /* Ephemeral harness notifications and goal-evaluator JSON verdicts are rejected. */
   assert(server_memory_ingest_turn(
              "session", "sess-42",
              "<task-notification><task-id>bh4tpvtm0</task-id><status>completed</status>"
              "</task-notification>",
              NULL) == 0);
   assert(server_memory_ingest_turn(
              "session", "sess-42",
              "<system-reminder>Background task completed in wol-saga</system-reminder>",
              NULL) == 0);
   assert(server_memory_ingest_turn(
              "chat", "chat-8", "Evaluate whether PR #56 is complete",
              "{\"verdict\":\"continue\",\"reason\":\"13 OpenAPI mismatches remain\","
              "\"next_step\":\"Fix mismatches and re-run tests.\"}") == 0);
   assert(store_calls == before + 2);

   /* Scoped turn ingestion tags content with `[<project>] ` so cross-project
    * filtering isolates project turns while preserving existing tags. */
   assert(server_memory_ingest_turn_scoped(
              "session", "sess-43", "wol-wildside",
              "Check field 13 band tile TexturePage consumption in FieldHost.Screen.cs",
              NULL) == 1);
   assert(store_calls == before + 3);
   content =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(observed_private_request, "content"));
   assert(content && strncmp(content, "[wol-wildside] Check field 13", 29) == 0);

   /* Bounded retention prunes oldest `turn:*` L2 episodes while preserving
    * non-turn episodes and the newest `max_retained` turns. */
   prune_list_reply = "{\"status\":\"ok\",\"store\":\"user\",\"memories\":["
                      "{\"id\":50,\"key\":\"manual:note\",\"kind\":\"episode\"},"
                      "{\"id\":105,\"key\":\"turn:chat:eee\",\"kind\":\"episode\"},"
                      "{\"id\":101,\"key\":\"turn:session:aaa\",\"kind\":\"episode\"},"
                      "{\"id\":104,\"key\":\"turn:chat:ddd\",\"kind\":\"episode\"},"
                      "{\"id\":102,\"key\":\"turn:session:bbb\",\"kind\":\"episode\"}"
                      "]}";
   prune_deleted_count = 0;
   server_memory_ingest_set_retention_for_test(2, 1);
   assert(server_memory_ingest_turn_scoped(
              "session", "sess-44", "aimee",
              "Verify bounded retention prunes only the oldest turn episodes.", NULL) == 1);
   assert(prune_deleted_count == 2);
   assert(prune_deleted_ids[0] == 101);
   assert(prune_deleted_ids[1] == 102);
   prune_list_reply = NULL;
   server_memory_ingest_reset_dedup_for_test();

   /* Opt-out disables ingestion. */
   server_memory_ingest_set_enabled_override(0);
   assert(server_memory_ingest_turn("session", "sess-99",
                                    "This substantive turn should not be ingested when disabled.",
                                    NULL) == 0);
   assert(store_calls == before + 4);
   server_memory_ingest_set_enabled_override(-1);
   expected_confidence = 1.0;
}

int main(void)
{
   test_recall_hint_is_bounded();
   test_user_namespace();
   expected_time = "2020-01-01T00:00:00Z";
   cJSON *request = cJSON_Parse("{\"store\":\"kb\",\"id\":42,\"as_of\":\"2020-01-01T00:00:00Z\"}");
   const kb_valid_at_t verdicts[] = {KB_VALID_AT_YES, KB_VALID_AT_NO, KB_VALID_AT_UNKNOWN};
   for (unsigned i = 0; i < sizeof(verdicts) / sizeof(verdicts[0]); i++)
   {
      answer = verdicts[i];
      cJSON *response = materialize_reply(memory_get_command(request));
      assert(cJSON_IsObject(cJSON_GetObjectItem(response, "memory")));
      assert(strcmp(cJSON_GetObjectItem(response, "as_of")->valuestring, expected_time) == 0);
      cJSON *valid = cJSON_GetObjectItem(response, "valid_at");
      if (answer == KB_VALID_AT_UNKNOWN)
         assert(cJSON_IsString(valid) && strcmp(valid->valuestring, "unknown") == 0);
      else
         assert(cJSON_IsBool(valid) && cJSON_IsTrue(valid) == (answer == KB_VALID_AT_YES));
      cJSON_Delete(response);
   }
   cJSON_DeleteItemFromObjectCaseSensitive(request, "as_of");
   expected_time = "";
   cJSON *response = materialize_reply(memory_get_command(request));
   assert(!cJSON_HasObjectItem(response, "valid_at"));
   assert(!cJSON_HasObjectItem(response, "as_of"));
   cJSON_Delete(response);
   for (result = -1; result <= 1; result += 2)
   {
      response = materialize_reply(memory_get_command(request));
      const char *kind = cJSON_GetObjectItem(response, "kind")->valuestring;
      assert(strcmp(kind, result < 0 ? SERVER_ERR_UNAVAILABLE : SERVER_ERR_NOT_FOUND) == 0);
      cJSON_Delete(response);
   }
   assert(calls == 6 && clears == calls);
   cJSON_Delete(request);
   result = 0;
   expected_read_policy =
       "{\"schema_version\":1,\"mode\":\"historical\",\"valid_at\":\"2026-01-01T00:00:00Z\"}";
   request = cJSON_Parse("{\"store\":\"kb\",\"id\":42}");
   cJSON_AddItemToObject(request, "read_policy", cJSON_Parse(expected_read_policy));
   cJSON_AddBoolToObject(request, "include_version", 1);
   expect_include_version = 1;
   response = materialize_reply(memory_get_command(request));
   assert(cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(response, "memory")));
   cJSON_Delete(response);
   cJSON_Delete(request);
   expected_read_policy = NULL;
   expect_include_version = 0;
   test_evidence_transport();
   test_store_confidence();
   test_review_transport();
   test_store_owner_envelope();
   test_opaque_store_applicability();
   puts("server memory get: local privacy, explicit KB routing, temporal verdicts, and failures "
        "passed");
   test_stats_transport();
   test_search_owner_transport();
   test_get_delete_owner_envelopes();
   test_read_owner_refusal();
   test_private_validity_owner_transport();
   test_validity_owner_transport();
   test_hygiene_owner_transport();
   test_personal_recall_owner_envelope();
   test_private_command_envelopes();
   test_shared_supersede_authority();
   test_private_invalid_request_is_not_backend_unavailable();
   test_private_verified_context();
   test_private_correction_review_transport();
   test_served_view_transport();
   test_protected_intake_transport();
   test_turn_ingest_pipeline();
   cJSON_Delete(observed_private_request);
   observed_private_request = NULL;
   return 0;
}
