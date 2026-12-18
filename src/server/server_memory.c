/* Public memory commands: explicit local-user or shared-KB placement. */
#include "server_state_internal.h"
#include "aimee.h"
#include "server.h"
#include "server_native_primitive.h"
#pragma weak server_code_index_recall_enter
#pragma weak server_code_index_recall_leave
extern void server_code_index_recall_enter(void);
extern void server_code_index_recall_leave(void);
#include "server_internal.h"
#include "server_error_kind.h"
#include "headers/module_commands.h"
#include "module_stage_adapters.h"
#include "kb_client.h"
#include "json_fluent.h"
#include "log.h"
#include "integrity.h"
#include "request_context.h"
#include <aimee/workspace/workspace.h>
#include <ctype.h>
#include <math.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <openssl/crypto.h>

#pragma weak aimee_module_protected_intake_raw
#pragma weak request_context_get
#pragma weak config_memory_turn_ingest_enabled
#include <ouroboros/module_protocol.h>
#include <ouroboros/module_client.h>

/* --- Memory handlers --- */

/* Placement is explicit at this transport boundary. A cwd, project, numeric
 * ID, or failed local lookup must never promote private memory to the KB. */
/* The web adapter preserves both advanced opaque JSON strings verbatim.
 * A linked private owner validates them; this flag grants no authority. */
__attribute__((used, externally_visible, retain))
const unsigned aimee_memory_opaque_fields_contract_v1 = 1;

__attribute__((used, externally_visible, retain))
const unsigned aimee_memory_protected_intake_web_contract_v1 = 1;

int server_memory_store_selection(const cJSON *req)
{
   const cJSON *store = cJSON_GetObjectItemCaseSensitive(req, "store");
   if (!store)
      return 0;
   if (!cJSON_IsString(store))
      return -1;
   if (strcmp(store->valuestring, "user") == 0)
      return 0;
   if (strcmp(store->valuestring, "kb") == 0)
      return 1;
   return -1;
}

static cJSON *memory_bad_store(void)
{
   return server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT, "memory store must be user or kb",
                                 NULL);
}

int server_memory_scope_begin(cJSON *req)
{
   const char *cwd = jo_str(req, "cwd", NULL);
   const char *project_arg = jo_str(req, "project", NULL);
   const char *workspace_arg = jo_str(req, "workspace", NULL);
   const char *scope_arg = jo_str(req, "scope", NULL);
   char project[MAX_PATH_LEN] = "";
   char workspace[MAX_PATH_LEN] = "";
   if (project_arg)
      snprintf(project, sizeof(project), "%s", project_arg);
   if (workspace_arg)
      snprintf(workspace, sizeof(workspace), "%s", workspace_arg);
   if ((!project[0] || !workspace[0]) && cwd && cwd[0])
   {
      char resolved_project[MAX_PATH_LEN] = "";
      char resolved_workspace[MAX_PATH_LEN] = "";
      if (workspace_repo_identity(cwd, resolved_project, sizeof(resolved_project),
                                  resolved_workspace, sizeof(resolved_workspace)) == 0)
      {
         if (!project[0])
            snprintf(project, sizeof(project), "%s", resolved_project);
         if (!workspace[0])
            snprintf(workspace, sizeof(workspace), "%s", resolved_workspace);
      }
   }
   int include_all = scope_arg && strcmp(scope_arg, "all") == 0;
   kb_client_memory_scope_context_set(workspace, project, include_all);
   return (!include_all && !workspace[0] && !project[0]) ? 1 : 0;
}

/* Classify transport errors without decoding/re-encoding owner integer tokens. */
static cJSON *memory_owner_error_reply(const char *raw, const cJSON *parsed)
{
   cJSON *reply = NULL;
   /* HTTP classification belongs to the host's runtime-web provider. Add
    * only that transport field; preserve all owner tokens, including IDs
    * inside error receipts. Owner envelopes cannot supply this host field. */
   cJSON *classification = cJSON_CreateObject();
   server_error_kind_apply(classification, jo_cstr(parsed, "kind"));
   const cJSON *http = cJSON_GetObjectItemCaseSensitive(classification, "http_status");
   if (cJSON_IsNumber(http) && http->valuedouble >= 400 && http->valuedouble <= 599 &&
       floor(http->valuedouble) == http->valuedouble)
   {
      size_t capacity = strlen(raw) + 64;
      char *classified = malloc(capacity);
      if (classified)
      {
         snprintf(classified, capacity, "{\"http_status\":%d,%s", http->valueint,
                  strchr(raw, '{') + 1);
         reply = cJSON_CreateRaw(classified);
         free(classified);
      }
   }
   else
      reply = cJSON_CreateRaw(raw);
   cJSON_Delete(classification);
   return reply;
}

/* THE command, in the shape the core command table can route.
 *
 * Every surface needs the same thing from a command -- a result -- but the RPC
 * handlers were written to WRITE ONE to a connection and return int, so there was
 * nothing for a table to hand back to MCP or ACP. That shape is why capability
 * surface ended up declared four separate times: a command reachable over RPC had
 * no result-returning form to register, so each surface grew its own list.
 *
 * Splitting it costs nothing at the wire: server_send_error and jo_err build the
 * identical {status:"error", message} envelope, so the bytes on the RPC path are
 * unchanged. handle_memory_store below is now only the connection write. */
/* Transport complete owner envelopes without a fixed memory_t buffer or a
 * decode/re-encode of integer tokens. The authenticated host chooses authority;
 * the Go owner validates arguments and admits the actual mutation. */
static cJSON *kb_memory_owner_command(const char *method, const cJSON *req,
                                      memory_authority_t authority, const char *required,
                                      int expected_type)
{
   cJSON *request = cJSON_CreateObject();
   if (!request)
      return server_error_kind_json(SERVER_ERR_UNAVAILABLE, "KB memory request unavailable", NULL);
   static const char *fields[] = {"expand_evidence",
                                  "task_hint",
                                  "task",
                                  "query",
                                  "queries",
                                  "valid_at",
                                  "believed_at",
                                  "context_limits",
                                  "evidence_requirements",
                                  "key",
                                  "content",
                                  "tier",
                                  "kind",
                                  "confidence",
                                  "session_id",
                                  "use_cases",
                                  "epistemic_kind",
                                  "source_only",
                                  "scope",
                                  "native_region",
                                  "native_region_json",
                                  "native_applicability_json",
                                  "native_belief",
                                  "limit",
                                  "old_id",
                                  "new_content",
                                  "keywords",
                                  "id",
                                  "as_of",
                                  "read_policy",
                                  "include_version",
                                  "at_version",
                                  "expected_version",
                                  "idempotency_key",
                                  "proposal_id",
                                  "payload_digest",
                                  "action",
                                  NULL};
   for (int i = 0; fields[i]; i++)
   {
      const cJSON *value = cJSON_GetObjectItemCaseSensitive(req, fields[i]);
      if (value)
         cJSON_AddItemToObject(request, fields[i], cJSON_Duplicate(value, 1));
   }
   int served_view = !strcmp(method, "memory.serve") || !strcmp(method, "memory.claim_card");
   const cJSON *requested_view = cJSON_GetObjectItemCaseSensitive(req, "view");
   if (served_view && requested_view)
      cJSON_AddItemToObject(request, "view", cJSON_Duplicate(requested_view, 1));
   else if (!served_view)
      cJSON_AddStringToObject(request, "view", "server");
   if (authority == MEMORY_AUTHORITY_USER)
      cJSON_AddStringToObject(request, "authority", "user");
   if (!cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(req, "scope")))
   {
      server_memory_scope_begin((cJSON *)req);
      kb_client_memory_scope_context_apply(request);
   }
   char *raw = kb_v1_action_request(method, request);
   kb_client_memory_scope_context_clear();
   cJSON *parsed = raw && strlen(raw) <= OURO_MODULE_MESSAGE_MAX_BODY
                       ? cJSON_ParseWithOpts(raw, NULL, 1)
                       : NULL;
   cJSON *reply = NULL;
   const cJSON *field = cJSON_GetObjectItemCaseSensitive(parsed, required);
   if (cJSON_IsObject(parsed) &&
       (!strcmp(jo_cstr(parsed, "status"), "ok") ||
        (served_view && !strcmp(jo_cstr(parsed, "status"), "degraded"))) &&
       field && (field->type & 0xff) == expected_type &&
       (strcmp(method, "memory.search") ||
        cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(parsed, "windows"))) &&
       (expected_type != cJSON_Number || (isfinite(field->valuedouble) && field->valuedouble > 0 &&
                                          floor(field->valuedouble) == field->valuedouble)))
      reply = cJSON_CreateRaw(raw);
   else if (cJSON_IsObject(parsed) && !strcmp(jo_cstr(parsed, "status"), "error") &&
            cJSON_IsString(cJSON_GetObjectItemCaseSensitive(parsed, "kind")))
      reply = cJSON_HasObjectItem(parsed, "http_status") ? cJSON_CreateRaw(raw)
                                                         : memory_owner_error_reply(raw, parsed);
   cJSON_Delete(parsed);
   free(raw);
   return reply ? reply
                : server_error_kind_json(SERVER_ERR_UNAVAILABLE,
                                         "KB memory owner unavailable or invalid response", NULL);
}

/* Hygiene has an explicit structured scope. Forward its arguments unchanged
 * for the Go owner to validate; ambient workspace state must not widen it. */
cJSON *memory_hygiene_command(cJSON *req)
{
   cJSON *request = cJSON_Duplicate(req, 1);
   if (!cJSON_IsObject(request))
   {
      cJSON_Delete(request);
      return server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT, "invalid hygiene request", NULL);
   }
   cJSON_DeleteItemFromObjectCaseSensitive(request, "method");
   cJSON_DeleteItemFromObjectCaseSensitive(request, "protocol_version");
   char *raw = kb_v1_action_request("memory.hygiene", request);
   cJSON *parsed = raw && strlen(raw) <= OURO_MODULE_MESSAGE_MAX_BODY
                       ? cJSON_ParseWithOpts(raw, NULL, 1)
                       : NULL;
   cJSON *reply = NULL;
   if (cJSON_IsObject(parsed) && !strcmp(jo_cstr(parsed, "status"), "ok") &&
       cJSON_IsBool(cJSON_GetObjectItemCaseSensitive(parsed, "dry_run")) &&
       cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(parsed, "findings")))
      reply = cJSON_CreateRaw(raw);
   else if (cJSON_IsObject(parsed) && !strcmp(jo_cstr(parsed, "status"), "error") &&
            cJSON_IsString(cJSON_GetObjectItemCaseSensitive(parsed, "kind")))
      reply = memory_owner_error_reply(raw, parsed);
   cJSON_Delete(parsed);
   free(raw);
   return reply ? reply
                : server_error_kind_json(SERVER_ERR_UNAVAILABLE,
                                         "KB hygiene owner unavailable or invalid response", NULL);
}

int handle_memory_hygiene(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return send_and_free(conn, memory_hygiene_command(req));
}

/* The runtime envelope quotes the owner's JSON so cJSON never rewrites its
 * integer tokens. Only the Go owner shapes private command results. */
/* The account's own typed facts over its personal memory. */
static int server_memory_typed_operation(const char *operation)
{
   return !strcmp(operation, "user-facts") || !strcmp(operation, "user-search-graph") ||
          !strcmp(operation, "user-entity-edges");
}

static cJSON *user_memory_owner_command_as(const char *operation, const cJSON *req,
                                           memory_authority_t authority)
{
   const char *account = server_request_account();
   const char *principal = request_context_principal();
   if (!account)
      account = "";
   cJSON *context = cJSON_CreateObject();
   if (!context || !cJSON_AddBoolToObject(context, "authenticated", account[0] || principal[0]) ||
       !cJSON_AddBoolToObject(context, "user_authority",
                              account[0] && authority == MEMORY_AUTHORITY_USER) ||
       !cJSON_AddStringToObject(context, "principal", account[0] ? account : principal) ||
       !cJSON_AddStringToObject(context, "transport_identity", principal))
   {
      cJSON_Delete(context);
      return server_error_kind_json(SERVER_ERR_UNAVAILABLE,
                                    "user memory caller context unavailable", NULL);
   }
   cJSON *request = req ? cJSON_Duplicate(req, 1) : cJSON_CreateObject();
   cJSON *transport = NULL;
   int dispatched = -1;
   aimee_module_command_outcome_v1 outcome = {0};
   if (cJSON_IsObject(request))
   {
      cJSON_DeleteItemFromObjectCaseSensitive(request, "operation");
      if (cJSON_AddStringToObject(request, "operation", operation))
         dispatched = aimee_module_commands_dispatch_internal_outcome_context_timeout_v1(
             "memory.runtime", request, context, 60000, &transport, &outcome);
   }
   cJSON_Delete(request);
   cJSON_Delete(context);
   if (dispatched <= 0)
   {
      cJSON_Delete(transport);
      if (outcome.stage == AIMEE_COMMAND_SDK_RESULT &&
          outcome.sdk_result == OURO_MODULE_CALL_INVALID_REQUEST)
         return server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT, "user memory request refused",
                                       NULL);
      return server_error_kind_json(SERVER_ERR_UNAVAILABLE, "user memory module unavailable", NULL);
   }
   if (transport && !strcmp(jo_cstr(transport, "status"), "error"))
   {
      char *kind = strdup(jo_cstr(transport, "kind"));
      if (!kind)
      {
         cJSON_Delete(transport);
         return server_error_kind_json(SERVER_ERR_UNAVAILABLE, "user memory module unavailable",
                                       NULL);
      }
      server_error_kind_apply(transport, kind);
      free(kind);
      return transport;
   }
   const char *raw = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(transport, "json"));
   cJSON *parsed = raw && strlen(raw) <= OURO_MODULE_MESSAGE_MAX_BODY
                       ? cJSON_ParseWithOpts(raw, NULL, 1)
                       : NULL;
   const char *status = jo_cstr(parsed, "status");
   cJSON *reply = NULL;
   if (cJSON_IsObject(parsed) &&
       (!strcmp(status, "ok") ||
        (!strcmp(operation, "user-serve") && !strcmp(status, "degraded"))) &&
       (!strcmp(operation, "user-search") || !strcmp(jo_cstr(parsed, "store"), "user") ||
        server_memory_typed_operation(operation)))
      reply = cJSON_CreateRaw(raw);
   else if (cJSON_IsObject(parsed) && !strcmp(status, "error") &&
            cJSON_IsString(cJSON_GetObjectItemCaseSensitive(parsed, "kind")) &&
            !cJSON_HasObjectItem(parsed, "http_status"))
   {
      reply = memory_owner_error_reply(raw, parsed);
   }
   cJSON_Delete(parsed);
   cJSON_Delete(transport);
   return reply ? reply
                : server_error_kind_json(SERVER_ERR_UNAVAILABLE,
                                         "user memory owner unavailable or invalid response", NULL);
}

static cJSON *user_memory_owner_command(const char *operation, const cJSON *req)
{
   return user_memory_owner_command_as(operation, req, MEMORY_AUTHORITY_MODEL);
}

cJSON *memory_user_typed_command(const char *operation, const cJSON *req)
{
   if (!operation || !server_memory_typed_operation(operation))
      return NULL;
   cJSON *reply = user_memory_owner_command(operation, req);
   cJSON *parsed = cJSON_IsRaw(reply) ? cJSON_Parse(reply->valuestring) : NULL;
   cJSON_Delete(reply);
   if (!cJSON_IsObject(parsed) || strcmp(jo_cstr(parsed, "status"), "ok") != 0)
   {
      cJSON_Delete(parsed);
      return NULL;
   }
   return parsed;
}

cJSON *memory_task_promotion_command(const cJSON *req)
{
   return user_memory_owner_command("task-projection-propose", req);
}

cJSON *memory_user_mcp_supersede_command(const cJSON *req)
{
   return user_memory_owner_command_as("user-mcp-supersede", req, MEMORY_AUTHORITY_MODEL);
}

/* Explicit placement keeps the existing shared command default. The host only
 * forwards the review envelope and authenticated context; Go admits decisions. */
static cJSON *memory_correction_command(cJSON *req, int review)
{
   int selection = cJSON_HasObjectItem(req, "store") ? server_memory_store_selection(req) : 1;
   if (selection == 0)
      return user_memory_owner_command_as(
          review ? "user-correction-review" : "user-correction-proposals", req,
          review ? MEMORY_AUTHORITY_USER : MEMORY_AUTHORITY_MODEL);
   if (selection != 1)
      return server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT, "memory store must be user or kb",
                                    NULL);
   return kb_memory_owner_command(
       review ? "memory.review_correction" : "memory.correction_proposals", req,
       review ? MEMORY_AUTHORITY_USER : MEMORY_AUTHORITY_MODEL, review ? "proposal" : "proposals",
       review ? cJSON_Object : cJSON_Array);
}

int handle_memory_correction_proposals(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return send_and_free(conn, memory_correction_command(req, 0));
}

int handle_memory_review_correction(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return send_and_free(conn, memory_correction_command(req, 1));
}

int handle_memory_search(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return send_and_free(conn, memory_bad_store());
   if (selection)
      return send_and_free(conn,
                           kb_memory_owner_command("memory.search", req, MEMORY_AUTHORITY_MODEL,
                                                   "facts", cJSON_Array));
   return send_and_free(conn, user_memory_owner_command("user-search", req));
}

/* Placement selection and opaque transport only; Go owns the diagnostic. */
int handle_memory_validity(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return send_and_free(conn, memory_bad_store());
   cJSON *request = cJSON_Duplicate(req, 1);
   if (!cJSON_IsObject(request))
   {
      cJSON_Delete(request);
      return send_and_free(conn, server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT,
                                                        "invalid validity request", NULL));
   }
   cJSON_DeleteItemFromObjectCaseSensitive(request, "store");
   if (!selection)
   {
      cJSON *reply = user_memory_owner_command_as(
          "user-validity", request, server_account_memory_authority(server_request_account()));
      cJSON_Delete(request);
      return send_and_free(conn, reply);
   }
   char *raw = kb_v1_action_request("memory.validity", request);
   cJSON *parsed = raw && strlen(raw) <= OURO_MODULE_MESSAGE_MAX_BODY
                       ? cJSON_ParseWithOpts(raw, NULL, 1)
                       : NULL;
   cJSON *reply = NULL;
   if (cJSON_IsObject(parsed) && !strcmp(jo_cstr(parsed, "status"), "ok") &&
       cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(parsed, "decision")))
      reply = cJSON_CreateRaw(raw);
   else if (cJSON_IsObject(parsed) && !strcmp(jo_cstr(parsed, "status"), "error") &&
            cJSON_IsString(cJSON_GetObjectItemCaseSensitive(parsed, "kind")))
      reply = memory_owner_error_reply(raw, parsed);
   cJSON_Delete(parsed);
   free(raw);
   return send_and_free(
       conn,
       reply ? reply
             : server_error_kind_json(SERVER_ERR_UNAVAILABLE,
                                      "KB validity owner unavailable or invalid response", NULL));
}

static cJSON *kb_memory_store_command(const cJSON *req, memory_authority_t authority)
{
   return kb_memory_owner_command("memory.store", req, authority, "id", cJSON_Number);
}

cJSON *memory_store_command(const cJSON *req, memory_authority_t authority)
{
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return memory_bad_store();
   if (selection)
      return kb_memory_store_command(req, authority);

   return user_memory_owner_command_as("user-store", req, authority);
}

int handle_memory_store(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   /* Carry verified caller identity separately from the request body. Go owns
    * mutation admission; the host only identifies this authenticated channel. */
   return send_and_free(
       conn, memory_store_command(req, server_account_memory_authority(server_request_account())));
}

/* This transport is deliberately absent from model/MCP command declarations.
 * The private client consumes raw input before sending safe module frames. */
static int protected_operation_uuid(const char *text)
{
   if (!text || strlen(text) != 36)
      return 0;
   int nonzero = 0;
   for (size_t i = 0; i < 36; i++)
   {
      if (i == 8 || i == 13 || i == 18 || i == 23)
      {
         if (text[i] != '-')
            return 0;
      }
      else
      {
         if (!((text[i] >= '0' && text[i] <= '9') || (text[i] >= 'a' && text[i] <= 'f')))
            return 0;
         nonzero |= text[i] != '0';
      }
   }
   return nonzero;
}

static cJSON *protected_intake_web_reply(cJSON *req)
{
   const request_context_t *context = request_context_get ? request_context_get() : NULL;
   if (!context || context->model_execution || context->vault_transport == ATTEST_NONE ||
       context->vault_transport == ATTEST_TCP_BEARER || !context->vault_principal[0] ||
       server_account_memory_authority(server_request_account()) != MEMORY_AUTHORITY_USER)
      return server_error_kind_json(SERVER_ERR_PERMISSION_DENIED,
                                    "protected intake requires an authenticated human", NULL);
   int operations = 0, values = 0, methods = 0;
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, req)
   {
      if (item->string && !strcmp(item->string, "operation_uuid"))
         operations++;
      else if (item->string && !strcmp(item->string, "value"))
         values++;
      else if (item->string && !strcmp(item->string, "method") && cJSON_IsString(item) &&
               !strcmp(item->valuestring, "memory.protected-intake"))
         methods++;
      else
         return server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT,
                                       "invalid protected intake envelope", NULL);
   }
   const cJSON *operation = cJSON_GetObjectItemCaseSensitive(req, "operation_uuid");
   const cJSON *value = cJSON_GetObjectItemCaseSensitive(req, "value");
   if (!cJSON_IsObject(req) || operations != 1 || values != 1 || methods > 1 ||
       !cJSON_IsString(operation) || !protected_operation_uuid(operation->valuestring) ||
       !cJSON_IsString(value) || !value->valuestring[0])
      return server_error_kind_json(SERVER_ERR_INVALID_ARGUMENT,
                                    "protected intake requires an operation UUID and value", NULL);
   size_t length = strlen(value->valuestring);
   if (length > 64 * 1024)
      return server_error_kind_json(SERVER_ERR_PAYLOAD_TOO_LARGE,
                                    "protected intake exceeds its input budget", NULL);
   if (!aimee_module_protected_intake_raw)
      return server_error_kind_json(SERVER_ERR_UNAVAILABLE, "protected intake unavailable", NULL);
   char *safe = NULL;
   int handled = aimee_module_protected_intake_raw(operation->valuestring, value->valuestring,
                                                   length, 5000, &safe);
   cJSON *parsed = handled == 1 && safe && strlen(safe) <= OURO_MODULE_MESSAGE_MAX_BODY
                       ? cJSON_ParseWithOpts(safe, NULL, 1)
                       : NULL;
   const cJSON *status = cJSON_GetObjectItemCaseSensitive(parsed, "status");
   const cJSON *http = cJSON_GetObjectItemCaseSensitive(parsed, "http_status");
   int ok = cJSON_IsObject(parsed) && cJSON_IsString(status) &&
            ((!strcmp(status->valuestring, "ok") &&
              (!http || (cJSON_IsNumber(http) && http->valuedouble == 200))) ||
             (!strcmp(status->valuestring, "error") && cJSON_IsNumber(http) &&
              (http->valuedouble == 400 || http->valuedouble == 403 || http->valuedouble == 409 ||
               http->valuedouble == 503)));
   cJSON *reply = ok ? cJSON_CreateRaw(safe) : NULL;
   cJSON_Delete(parsed);
   free(safe);
   return reply ? reply
                : server_error_kind_json(SERVER_ERR_UNAVAILABLE, "protected intake unavailable",
                                         NULL);
}

int handle_memory_protected_intake(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   cJSON *reply = protected_intake_web_reply(req);
   /* The parsed copy is no longer needed, even on refusal. The physical
    * transport retains responsibility for its original input buffer. */
   cJSON *item = NULL;
   cJSON_ArrayForEach(item, req) if (item->string && !strcmp(item->string, "value") &&
                                     cJSON_IsString(item))
       OPENSSL_cleanse(item->valuestring, strlen(item->valuestring));
   return send_and_free(conn, reply);
}

static cJSON *kb_memory_list_command(const cJSON *req)
{
   return kb_memory_owner_command("memory.list", req, MEMORY_AUTHORITY_MODEL, "memories",
                                  cJSON_Array);
}

cJSON *memory_list_command(const cJSON *req)
{
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return memory_bad_store();
   if (selection)
      return kb_memory_list_command(req);
   return user_memory_owner_command("user-list", req);
}

int handle_memory_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return send_and_free(conn, memory_list_command(req));
}

cJSON *memory_stats_command(const cJSON *req)
{
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return memory_bad_store();
   if (!selection)
      return user_memory_owner_command("user-stats", req);
   char *raw = kb_v1_action_request("memory.stats", cJSON_CreateObject());
   cJSON *parsed = raw && strlen(raw) <= OURO_MODULE_MESSAGE_MAX_BODY
                       ? cJSON_ParseWithOpts(raw, NULL, 1)
                       : NULL;
   cJSON *reply = NULL;
   if (cJSON_IsObject(parsed) && strcmp(jo_cstr(parsed, "status"), "ok") == 0 &&
       cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(parsed, "stats")))
      reply = cJSON_CreateRaw(raw);
   else if (cJSON_IsObject(parsed) && strcmp(jo_cstr(parsed, "status"), "error") == 0)
   {
      char *kind = strdup(jo_str(parsed, "kind", SERVER_ERR_UNAVAILABLE));
      if (kind)
      {
         server_error_kind_apply(parsed, kind[0] ? kind : SERVER_ERR_UNAVAILABLE);
         free(kind);
         reply = parsed;
         parsed = NULL;
      }
   }
   free(raw);
   cJSON_Delete(parsed);
   return reply ? reply
                : server_error_kind_json(SERVER_ERR_UNAVAILABLE,
                                         "memory statistics unavailable or invalid response", NULL);
}

int handle_memory_stats(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return send_and_free(conn, memory_stats_command(req));
}

/* cJSON stores numbers as doubles. Reject fractional and unrepresentable IDs
 * instead of truncating them into a different memory's integer primary key. */
int memory_request_positive_id(cJSON *req, const char *field, int64_t *out)
{
   cJSON *item = cJSON_GetObjectItemCaseSensitive(req, field);
   if (cJSON_IsString(item))
   {
      const char *text = item->valuestring;
      if (!text || text[0] < '1' || text[0] > '9')
         return -1;
      for (const char *p = text; *p; p++)
         if (*p < '0' || *p > '9')
            return -1;
      errno = 0;
      char *end = NULL;
      long long value = strtoll(text, &end, 10);
      if (errno || !end || *end || value <= 0 || value > INT64_MAX)
         return -1;
      *out = (int64_t)value;
      return 0;
   }
   if (!cJSON_IsNumber(item) || !isfinite(item->valuedouble) || item->valuedouble <= 0.0 ||
       item->valuedouble >= 9223372036854775808.0 || floor(item->valuedouble) != item->valuedouble)
      return -1;
   *out = (int64_t)item->valuedouble;
   return *out <= INT64_C(9007199254740991) ? 0 : -1;
}

/* Replacement and its version chain are owned by Go in the selected placement. */
int handle_memory_supersede(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return send_and_free(conn, memory_bad_store());
   if (!selection)
      return send_and_free(conn, user_memory_owner_command_as(
                                     "user-supersede", req,
                                     server_account_memory_authority(server_request_account())));

   return send_and_free(
       conn, kb_memory_owner_command("memory.supersede", req,
                                     server_account_memory_authority(server_request_account()),
                                     "id", cJSON_Number));
}

/* Retire one user memory by id. Physical deletion and KB provenance are not
 * part of the server placement's data contract. */
static cJSON *kb_memory_delete_command(cJSON *req, const char *account)
{
   return kb_memory_owner_command("memory.delete", req, server_account_memory_authority(account),
                                  "deleted", cJSON_True);
}

cJSON *memory_delete_command(cJSON *req, const char *account)
{
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return memory_bad_store();
   if (selection)
      return kb_memory_delete_command(req, account);
   return user_memory_owner_command_as("user-delete", req,
                                       server_account_memory_authority(account));
}

int handle_memory_delete(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return server_send_ok(conn, memory_delete_command(req, server_request_account()));
}

static cJSON *kb_memory_get_command(cJSON *req)
{
   return kb_memory_owner_command("memory.get", req, MEMORY_AUTHORITY_MODEL, "memory",
                                  cJSON_Object);
}

cJSON *memory_get_command(cJSON *req)
{
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return memory_bad_store();
   if (selection)
      return kb_memory_get_command(req);
   return user_memory_owner_command("user-get", req);
}

int handle_memory_get(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return send_and_free(conn, memory_get_command(req));
}

#pragma weak aimee_module_commands_owner_action_raw
static cJSON *memory_served_command(cJSON *req, int card)
{
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return memory_bad_store();
   cJSON *arguments = cJSON_Duplicate(req, 1);
   if (!arguments)
      return server_error_kind_json(SERVER_ERR_UNAVAILABLE, "memory query unavailable", NULL);
   /* The web API's published omitted-store default is User. The common
    * service requires an explicit store and owns all query/evidence policy. */
   cJSON_DeleteItemFromObjectCaseSensitive(arguments, "store");
   cJSON_AddStringToObject(arguments, "store", selection ? "kb" : "user");
   char *raw = NULL;
   int selected = aimee_module_commands_owner_action_raw
                      ? aimee_module_commands_owner_action_raw(
                            card ? "memory.claim_card" : "memory.serve", arguments, 60000, &raw)
                      : 0;
   cJSON_Delete(arguments);
   cJSON *result = selected == 1 && raw ? cJSON_CreateRaw(raw) : NULL;
   free(raw);
   return result ? result
                 : server_error_kind_json(SERVER_ERR_UNAVAILABLE, "memory bus query unavailable",
                                          NULL);
}

cJSON *memory_serve_command(cJSON *req)
{
   return memory_served_command(req, 0);
}

cJSON *memory_claim_card_command(cJSON *req)
{
   return memory_served_command(req, 1);
}

int handle_memory_serve(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return send_and_free(conn, memory_serve_command(req));
}

int handle_memory_claim_card(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return send_and_free(conn, memory_claim_card_command(req));
}

cJSON *memory_evidence_command(cJSON *req)
{
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return memory_bad_store();
   if (selection)
      return kb_memory_owner_command("memory.evidence", req, MEMORY_AUTHORITY_MODEL, "evidence",
                                     cJSON_Array);
   return user_memory_owner_command("user-evidence", req);
}

int handle_memory_evidence(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return send_and_free(conn, memory_evidence_command(req));
}

/* Render one recall section the way the session-start hook does. */
static void memory_read_section(cJSON *recall, const char *key, const char *title, char **text,
                                size_t *len, size_t *cap)
{
   const cJSON *arr = cJSON_GetObjectItemCaseSensitive(recall, key);
   if (!cJSON_IsArray(arr) || !cJSON_GetArraySize(arr))
      return;
   size_t need = strlen(title) + 8;
   const cJSON *it = NULL;
   cJSON_ArrayForEach(it, arr)
   {
      const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "title"));
      const char *d = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "description"));
      if (!t)
         t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "text"));
      need += (t ? strlen(t) : 0) + (d ? strlen(d) : 0) + 8;
   }
   if (*len + need + 1 > *cap)
   {
      size_t grown = (*len + need + 1) * 2;
      char *next = realloc(*text, grown);
      if (!next)
         return;
      *text = next;
      *cap = grown;
   }
   *len += (size_t)snprintf(*text + *len, *cap - *len, "## %s\n", title);
   cJSON_ArrayForEach(it, arr)
   {
      const char *t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "title"));
      const char *d = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "description"));
      if (!t)
         t = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "text"));
      if (!t && !d)
         continue;
      *len += (size_t)snprintf(*text + *len, *cap - *len, "- %s%s%s\n", t ? t : "",
                               d && d[0] ? ": " : "", d && d[0] ? d : "");
   }
   *len += (size_t)snprintf(*text + *len, *cap - *len, "\n");
}

/* `aimee memory read` assembles the current memory context. It always asked the
 * KB, so on a standalone Server (no KB, a supported deployment) it answered "KB
 * memory owner unavailable" while personal memory worked. Personal storage is
 * the default for ordinary memory commands; `--store kb` keeps the KB path. */
static cJSON *memory_read_personal(const cJSON *req)
{
   const char *hint = jo_cstr(req, "task_hint");
   if (!hint[0])
      hint = jo_cstr(req, "query");
   char *raw = server_user_memory_recall_json(hint, 8192, 1);
   cJSON *envelope = raw ? cJSON_Parse(raw) : NULL;
   free(raw);
   cJSON *recall = envelope ? cJSON_GetObjectItemCaseSensitive(envelope, "recall") : NULL;
   if (!cJSON_IsObject(recall))
   {
      cJSON_Delete(envelope);
      return server_error_kind_json(SERVER_ERR_UNAVAILABLE, "personal memory recall unavailable",
                                    NULL);
   }
   static const char *const sections[][2] = {{"always_on_rules", "Always-On Rules"},
                                             {"identity", "Identity"},
                                             {"preferences", "Preferences"},
                                             {"active_context", "Active Context"},
                                             {"open_commitments", "Open Commitments"},
                                             {"reminders", "Reminders"},
                                             {"directives", "Directives"}};
   size_t cap = 1024, len = 0;
   char *text = malloc(cap);
   if (!text)
   {
      cJSON_Delete(envelope);
      return server_error_kind_json(SERVER_ERR_UNAVAILABLE, "out of memory", NULL);
   }
   text[0] = '\0';
   for (size_t i = 0; i < sizeof sections / sizeof sections[0]; i++)
      memory_read_section(recall, sections[i][0], sections[i][1], &text, &len, &cap);
   cJSON *resp = jo_ok();
   cJSON_AddStringToObject(resp, "context", text);
   cJSON_AddStringToObject(resp, "store", "user");
   free(text);
   cJSON_Delete(envelope);
   return resp;
}

cJSON *memory_read_command(const cJSON *req)
{
   int selection = server_memory_store_selection(req);
   if (selection < 0)
      return memory_bad_store();
   if (!selection)
      return memory_read_personal(req);
   return kb_memory_owner_command("memory.assemble_context", req, MEMORY_AUTHORITY_MODEL, "context",
                                  cJSON_String);
}

int handle_memory_read(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   return send_and_free(conn, memory_read_command(req));
}

/* Personal recall uses the same memory module as shared recall, with the
 * process's own data grant. No KB request is needed to create its envelope. */
/* The memory module refuses a recall whose task_hint exceeds 4096 bytes
 * (InvalidRequest). The UserPromptSubmit hook sends the whole prompt as the hint,
 * so every long prompt -- pasted logs, long instructions -- lost its recall for
 * that turn ("memory recall is unavailable"), and the live Server logged the
 * rejection every few minutes. The hint only steers relevance, so its opening
 * is used, cut at a UTF-8 character boundary. */
#define MEMORY_TASK_HINT_MAX 4096u

size_t memory_task_hint_bounded_len(const char *hint)
{
   size_t n = hint ? strlen(hint) : 0;
   if (n <= MEMORY_TASK_HINT_MAX)
      return n;
   n = MEMORY_TASK_HINT_MAX;
   while (n > 0 && ((unsigned char)hint[n] & 0xC0u) == 0x80u)
      n--; /* never split a multi-byte character */
   return n;
}

static char *user_memory_recall_json(const char *hint, int limit_tokens, int session_start,
                                     const size_t *native_bytes)
{
   cJSON *request = cJSON_CreateObject();
   if (!request)
      return NULL;
   {
      size_t keep = memory_task_hint_bounded_len(hint);
      char *bounded = malloc(keep + 1);
      if (!bounded)
      {
         cJSON_Delete(request);
         return NULL;
      }
      if (keep)
         memcpy(bounded, hint, keep);
      bounded[keep] = '\0';
      cJSON_AddStringToObject(request, "task_hint", bounded);
      free(bounded);
   }
   cJSON_AddNumberToObject(request, "limit_tokens", limit_tokens);
   if (native_bytes)
      cJSON_AddNumberToObject(request, "native_context_bytes", (double)*native_bytes);
   cJSON_AddBoolToObject(request, "session_start", session_start != 0);
   if (server_code_index_recall_enter)
      server_code_index_recall_enter();
   cJSON *response = server_invoke_module_caller_operation(
       "memory.runtime", "personal-recall", request, "user memory module unavailable");
   if (server_code_index_recall_leave)
      server_code_index_recall_leave();
   cJSON_Delete(request);
   const char *body = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(response, "json"));
   char *json = body ? strdup(body) : NULL;
   cJSON_Delete(response);
   integrity_result_t gate;
   if (json && integrity_ingress_decide(json, INTEGRITY_SOURCE_AGENT_MESSAGE, "recall", 1, &gate))
   {
      free(json);
      return strdup("{\"status\":\"quarantined\",\"store\":\"user\",\"recall\":{},"
                    "\"integrity_verdict\":\"quarantine\"}");
   }
   return json;
}

char *server_user_memory_recall_json(const char *hint, int limit_tokens, int session_start)
{
   return user_memory_recall_json(hint, limit_tokens, session_start, NULL);
}
char *server_user_memory_recall_native_json(const char *hint, int limit_tokens, int session_start,
                                            size_t native_bytes)
{
   return user_memory_recall_json(hint, limit_tokens, session_start, &native_bytes);
}

#define TURN_INGEST_MIN_CHARS        24
#define TURN_INGEST_MAX_TOTAL        800
#define TURN_INGEST_MAX_USER         400
#define TURN_INGEST_MAX_ASSISTANT    360
#define TURN_INGEST_DEDUP_RING       256
#define TURN_INGEST_MAX_RETAINED     200u
#define TURN_INGEST_PRUNE_INTERVAL   25u
#define TURN_INGEST_PRUNE_LIST_LIMIT 500
#define TURN_INGEST_PRUNE_BATCH      50u

static pthread_mutex_t g_turn_ingest_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_turn_ingest_ring[TURN_INGEST_DEDUP_RING];
static size_t g_turn_ingest_pos = 0;
static size_t g_turn_ingest_count = 0;
static size_t g_turn_ingest_stored_count = 0;
static size_t g_turn_ingest_max_retained_override = 0;
static size_t g_turn_ingest_prune_interval_override = 0;
static int g_turn_ingest_enabled_override = -1;

void server_memory_ingest_set_enabled_override(int override_state)
{
   g_turn_ingest_enabled_override = override_state;
}

void server_memory_ingest_set_retention_for_test(size_t max_retained, size_t prune_interval)
{
   pthread_mutex_lock(&g_turn_ingest_mu);
   g_turn_ingest_max_retained_override = max_retained;
   g_turn_ingest_prune_interval_override = prune_interval;
   pthread_mutex_unlock(&g_turn_ingest_mu);
}

void server_memory_ingest_reset_dedup_for_test(void)
{
   pthread_mutex_lock(&g_turn_ingest_mu);
   memset(g_turn_ingest_ring, 0, sizeof(g_turn_ingest_ring));
   g_turn_ingest_pos = 0;
   g_turn_ingest_count = 0;
   g_turn_ingest_stored_count = 0;
   g_turn_ingest_max_retained_override = 0;
   g_turn_ingest_prune_interval_override = 0;
   pthread_mutex_unlock(&g_turn_ingest_mu);
}

static size_t turn_trim_span(const char *s, const char **start_out)
{
   if (!s)
   {
      *start_out = "";
      return 0;
   }
   while (*s && isspace((unsigned char)*s))
      s++;
   size_t len = strlen(s);
   while (len > 0 && isspace((unsigned char)s[len - 1]))
      len--;
   *start_out = s;
   return len;
}

static size_t turn_utf8_clamp(const char *s, size_t len, size_t max_bytes)
{
   if (len <= max_bytes)
      return len;
   size_t n = max_bytes;
   while (n > 0 && ((unsigned char)s[n] & 0xC0u) == 0x80u)
      n--;
   return n;
}

static size_t turn_count_non_ws(const char *s, size_t len)
{
   size_t n = 0;
   for (size_t i = 0; i < len; i++)
      if (!isspace((unsigned char)s[i]))
         n++;
   return n;
}

static uint64_t turn_fnv1a_64(uint64_t h, const char *s, size_t len)
{
   for (size_t i = 0; i < len; i++)
   {
      h ^= (uint64_t)(unsigned char)s[i];
      h *= 1099511628211ULL;
   }
   return h;
}

static int turn_dedup_seen_or_insert(uint64_t hash)
{
   if (hash == 0)
      hash = 1;
   pthread_mutex_lock(&g_turn_ingest_mu);
   for (size_t i = 0; i < g_turn_ingest_count; i++)
   {
      if (g_turn_ingest_ring[i] == hash)
      {
         pthread_mutex_unlock(&g_turn_ingest_mu);
         return 1;
      }
   }
   g_turn_ingest_ring[g_turn_ingest_pos] = hash;
   g_turn_ingest_pos = (g_turn_ingest_pos + 1) % TURN_INGEST_DEDUP_RING;
   if (g_turn_ingest_count < TURN_INGEST_DEDUP_RING)
      g_turn_ingest_count++;
   pthread_mutex_unlock(&g_turn_ingest_mu);
   return 0;
}

static int turn_project_tag_valid(const char *project)
{
   if (!project || !project[0])
      return 0;
   size_t n = 0;
   for (; project[n]; ++n)
   {
      unsigned char ch = (unsigned char)project[n];
      if (!(isalnum(ch) || ch == '-' || ch == '_' || ch == '.'))
         return 0;
      if (n >= 63u)
         return 0;
   }
   return n >= 2u;
}

static int turn_ingest_cmp_i64(const void *a, const void *b)
{
   int64_t va = *(const int64_t *)a;
   int64_t vb = *(const int64_t *)b;
   return (va > vb) - (va < vb);
}

/* Keep auto-ingested L2 `turn:*` episodes bounded so personal memory never
 * grows unboundedly into aims-db's query budget. Only rows whose key starts
 * with `turn:` are eligible; facts, preferences, identities, procedures, and
 * user-authored episodes are never touched. */
static void turn_ingest_prune_excess(size_t max_retained)
{
   if (max_retained == 0)
      return;
   cJSON *list_req = cJSON_CreateObject();
   if (!list_req)
      return;
   cJSON_AddStringToObject(list_req, "store", "user");
   cJSON_AddStringToObject(list_req, "tier", "L2");
   cJSON_AddStringToObject(list_req, "kind", "episode");
   cJSON_AddNumberToObject(list_req, "limit", TURN_INGEST_PRUNE_LIST_LIMIT);

   cJSON *list_reply = memory_list_command(list_req);
   cJSON_Delete(list_req);
   if (!list_reply)
      return;

   cJSON *parsed = NULL;
   const cJSON *root = list_reply;
   if (cJSON_IsRaw(list_reply) && list_reply->valuestring)
   {
      parsed = cJSON_Parse(list_reply->valuestring);
      root = parsed;
   }
   const cJSON *memories = root ? cJSON_GetObjectItemCaseSensitive(root, "memories") : NULL;
   if (!cJSON_IsArray(memories))
   {
      cJSON_Delete(parsed);
      cJSON_Delete(list_reply);
      return;
   }

   size_t total = (size_t)cJSON_GetArraySize(memories);
   if (total <= max_retained)
   {
      cJSON_Delete(parsed);
      cJSON_Delete(list_reply);
      return;
   }

   int64_t *ids = calloc(total, sizeof(*ids));
   if (!ids)
   {
      cJSON_Delete(parsed);
      cJSON_Delete(list_reply);
      return;
   }

   size_t n_turns = 0;
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, memories)
   {
      const char *key = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "key"));
      if (!key || strncmp(key, "turn:", 5) != 0)
         continue;
      const cJSON *id_item = cJSON_GetObjectItemCaseSensitive(item, "id");
      int64_t id = 0;
      if (cJSON_IsNumber(id_item) && id_item->valuedouble > 0)
         id = (int64_t)id_item->valuedouble;
      else if (cJSON_IsString(id_item) && id_item->valuestring)
         id = strtoll(id_item->valuestring, NULL, 10);
      if (id > 0)
         ids[n_turns++] = id;
   }

   cJSON_Delete(parsed);
   cJSON_Delete(list_reply);

   if (n_turns > max_retained)
   {
      qsort(ids, n_turns, sizeof(*ids), turn_ingest_cmp_i64);
      size_t to_delete = n_turns - max_retained;
      if (to_delete > TURN_INGEST_PRUNE_BATCH)
         to_delete = TURN_INGEST_PRUNE_BATCH;
      for (size_t i = 0; i < to_delete; i++)
      {
         cJSON *del_req = cJSON_CreateObject();
         if (!del_req)
            break;
         cJSON_AddStringToObject(del_req, "store", "user");
         cJSON_AddNumberToObject(del_req, "id", (double)ids[i]);
         cJSON_AddStringToObject(del_req, "reason", "turn-ingest retention cap");
         cJSON *del_reply =
             user_memory_owner_command_as("user-delete", del_req, MEMORY_AUTHORITY_MODEL);
         cJSON_Delete(del_req);
         cJSON_Delete(del_reply);
      }
   }
   free(ids);
}

int server_memory_ingest_turn_scoped(const char *source, const char *session_id,
                                     const char *project, const char *user_text,
                                     const char *assistant_text)
{
   int enabled = g_turn_ingest_enabled_override >= 0 ? (g_turn_ingest_enabled_override != 0)
                                                     : (!config_memory_turn_ingest_enabled ||
                                                        config_memory_turn_ingest_enabled() != 0);
   if (!enabled)
      return 0;

   const char *src = (source && source[0]) ? source : "turn";
   const char *u_start = "";
   size_t u_len = turn_trim_span(user_text, &u_start);
   if (u_len == 0 || u_start[0] == '/')
      return 0;
   if (turn_count_non_ws(u_start, u_len) < TURN_INGEST_MIN_CHARS)
      return 0;
   /* Never ingest Aimee envelopes, harness notifications, or goal-evaluator JSON. */
   if (server_memory_text_is_ephemeral(u_start))
      return 0;

   const char *a_start = "";
   size_t a_len = turn_trim_span(assistant_text, &a_start);
   if (a_len > 0 && server_memory_text_is_ephemeral(a_start))
      return 0;

   char prefix[72] = "";
   size_t prefix_len = 0;
   if (turn_project_tag_valid(project) && u_start[0] != '[')
   {
      int pn = snprintf(prefix, sizeof(prefix), "[%s] ", project);
      if (pn > 0 && (size_t)pn < sizeof(prefix))
         prefix_len = (size_t)pn;
   }

   char formatted[TURN_INGEST_MAX_TOTAL + 144];
   size_t f_len = 0;
   if (a_len > 0)
   {
      size_t u_keep = turn_utf8_clamp(u_start, u_len, TURN_INGEST_MAX_USER);
      size_t a_keep = turn_utf8_clamp(a_start, a_len, TURN_INGEST_MAX_ASSISTANT);
      int n = snprintf(formatted, sizeof(formatted), "%sUser: %.*s\nAssistant: %.*s", prefix,
                       (int)u_keep, u_start, (int)a_keep, a_start);
      if (n <= 0)
         return 0;
      f_len = (size_t)n < sizeof(formatted) ? (size_t)n : sizeof(formatted) - 1;
   }
   else
   {
      size_t u_keep = turn_utf8_clamp(u_start, u_len, TURN_INGEST_MAX_TOTAL);
      if (prefix_len > 0)
         memcpy(formatted, prefix, prefix_len);
      memcpy(formatted + prefix_len, u_start, u_keep);
      formatted[prefix_len + u_keep] = '\0';
      f_len = prefix_len + u_keep;
   }

   uint64_t h = 14695981039346656037ULL;
   h = turn_fnv1a_64(h, src, strlen(src));
   h = turn_fnv1a_64(h, "\0", 1);
   h = turn_fnv1a_64(h, formatted, f_len);
   if (turn_dedup_seen_or_insert(h))
      return 0;

   char key[64];
   char idemp[64];
   snprintf(key, sizeof(key), "turn:%s:%016llx", src, (unsigned long long)h);
   snprintf(idemp, sizeof(idemp), "turn-ingest:%016llx", (unsigned long long)h);

   cJSON *req = cJSON_CreateObject();
   if (!req)
      return 0;
   cJSON_AddStringToObject(req, "store", "user");
   cJSON_AddStringToObject(req, "key", key);
   cJSON_AddStringToObject(req, "content", formatted);
   cJSON_AddStringToObject(req, "kind", "episode");
   cJSON_AddStringToObject(req, "tier", "L2");
   cJSON_AddNumberToObject(req, "confidence", 0.7);
   cJSON_AddStringToObject(req, "idempotency_key", idemp);
   if (session_id && session_id[0])
      cJSON_AddStringToObject(req, "session_id", session_id);

   cJSON *reply = memory_store_command(req, MEMORY_AUTHORITY_MODEL);
   cJSON_Delete(req);
   int ok = reply != NULL;
   int stored_ok = reply != NULL && cJSON_IsRaw(reply);
   cJSON_Delete(reply);
   if (stored_ok)
   {
      size_t max_retained = TURN_INGEST_MAX_RETAINED;
      size_t prune_interval = TURN_INGEST_PRUNE_INTERVAL;
      int should_prune = 0;
      pthread_mutex_lock(&g_turn_ingest_mu);
      if (g_turn_ingest_max_retained_override > 0)
         max_retained = g_turn_ingest_max_retained_override;
      if (g_turn_ingest_prune_interval_override > 0)
         prune_interval = g_turn_ingest_prune_interval_override;
      g_turn_ingest_stored_count++;
      if (prune_interval > 0 && (g_turn_ingest_stored_count % prune_interval) == 0)
         should_prune = 1;
      pthread_mutex_unlock(&g_turn_ingest_mu);
      if (should_prune)
         turn_ingest_prune_excess(max_retained);
   }
   return ok;
}

int server_memory_ingest_turn(const char *source, const char *session_id, const char *user_text,
                              const char *assistant_text)
{
   return server_memory_ingest_turn_scoped(source, session_id, NULL, user_text, assistant_text);
}
