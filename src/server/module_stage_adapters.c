#define _POSIX_C_SOURCE 200809L

#include "module_stage_adapters.h"
#include "mono_time.h"
#include "tls_buf.h"
#include "vault_content_privacy.h"
#pragma weak vault_content_protect_json
#include "agent_exec.h"
#include "module_commands.h"

#include <aimee/tools/agent_tools.h>
#include <aimee/delegates/delegate_xml_fallback.h>
#include <aimee/ir/session_event.h>
#include "delegate_verify.h"
#include <aimee/delegates/delegate_economics.h>
#include <aimee/delegates/delegate_patch_coordinator.h>
#include <aimee/git/git_ops.h>
#include "gw_stage_governance.h"
#include "wfe_advance.h"
#include <aimee/learning/learning.h>
#include "response_dedup.h"
#include "server_error_kind.h"
#include "modules/skills/skill_trigger_policy.h"
#include "cmd_agent_delegate_impl.h" /* delegate_routing_register_capability_provider */
#include "modules/webuser/webuser_runtime.h"
#include "modules/workspace/workspace_scope.h"
#include <aimee/audit/obs_bus.h>
#include "log.h"
#include <aimee/benchmarks/module_api.h>
#include <ouroboros/module_protocol.h>
#include <aimee/delegates/delegate_role.h>
#include <aimee/delegates/delegate_launch_args.h>
#include <aimee/delegates/delegate_launch_args.h>
#include <aimee/delegates/module_api.h>
#include <aimee/git/module_api.h>
#include <aimee/governance/module_api.h>
#include <aimee/learning/module_api.h>
#include "headers/memory_stage_contract.h"
#include "kb_mdl.h"
#include "artifacts.h" /* aimee_kb_store_register_mdl_score_provider */
#include <aimee/response-composition/module_api.h>
#include <aimee/runtime-web/module_api.h>
#include <aimee/skills/module_api.h>
#include <aimee/server/module_api.h>
#include <aimee/server/module_api.h>
#include <aimee/tools/module_api.h>
#include <aimee/tools/lsp_api.h>
#include <aimee/translation/module_api.h>
#include "lsp.h"
#include "lsp_bridge.h"
#include "otel.h"
#include <aimee/translation/module_api.h>
#include "lsp.h"
#include "otel.h"
#include <aimee/workspace/module_api.h>
#include <aimee/workflows/module_api.h>
#include "cJSON.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MODULE_STAGE_DEADLINE_NS (500ULL * 1000000ULL)
/* Match KB and the shared memory adapter: data stages perform database I/O. */
#define MODULE_MEMORY_DATA_DEADLINE_NS (5ULL * 1000000000ULL)
/* Every code-index request does bounded work: memory publishes or deletes a
 * large repository over several requests of at most 8 s each, answering
 * "pending" between them. 120 s here once let one request run past the 30 s
 * database capability it carries, and its later writes were then refused. */
#define MODULE_CODE_INDEX_DEADLINE_NS (15ULL * 1000000000ULL)

static atomic_uint_fast64_t next_trace = 1;

static int call_module_with_budget(uint32_t event_kind, uint32_t stage_id, const void *request,
                                   uint32_t request_len, void *response, uint32_t response_capacity,
                                   uint32_t *response_len, uint64_t budget_ns)
{
   uint64_t now = aimee_monotonic_ns();
   if (!now || budget_ns > UINT64_MAX - now)
      return -1;
   uint64_t trace = atomic_fetch_add_explicit(&next_trace, 1, memory_order_relaxed);
   if (trace == 0)
      trace = atomic_fetch_add_explicit(&next_trace, 1, memory_order_relaxed);
   return (int)obs_bus_module_call(event_kind, stage_id, trace, now + budget_ns, request,
                                   request_len, response, response_capacity, response_len, NULL,
                                   NULL);
}

static int call_module(uint32_t event_kind, uint32_t stage_id, const void *request,
                       uint32_t request_len, void *response, uint32_t response_capacity,
                       uint32_t *response_len)
{
   return call_module_with_budget(event_kind, stage_id, request, request_len, response,
                                  response_capacity, response_len, MODULE_STAGE_DEADLINE_NS);
}

int server_module_memory_ready(void)
{
   return obs_bus_module_available(AIMEE_MEMORY_EVENT_DATA) > 0;
}

static const char *module_call_result_name(int rc)
{
   switch ((ouro_module_call_result_t)rc)
   {
   case OURO_MODULE_CALL_OK:
      return "ok";
   case OURO_MODULE_CALL_CAPABILITY_ABSENT:
      return "not registered";
   case OURO_MODULE_CALL_CAPABILITY_DENIED:
      return "capability denied";
   case OURO_MODULE_CALL_CANCELLED:
      return "cancelled";
   case OURO_MODULE_CALL_DEADLINE_EXCEEDED:
      return "deadline exceeded";
   case OURO_MODULE_CALL_INVALID_REQUEST:
      return "invalid request";
   case OURO_MODULE_CALL_INTERNAL:
      return "internal error";
   case OURO_MODULE_CALL_RESPONSE_TOO_LARGE:
      return "response too large";
   case OURO_MODULE_CALL_TRANSPORT:
      return "transport failure";
   case OURO_MODULE_CALL_PROTOCOL:
      return "protocol error";
   case OURO_MODULE_CALL_INVALID_ARGUMENT:
      return "invalid argument";
   }
   return rc < 0 ? "not sent" : "unknown result";
}

cJSON *server_module_memory_data(const cJSON *request)
{
   if (!cJSON_IsObject(request))
      return NULL;
   cJSON *wire = cJSON_Duplicate(request, 1);
   cJSON *scope = cJSON_CreateObject();
   if (!wire || !scope)
   {
      cJSON_Delete(wire);
      cJSON_Delete(scope);
      return NULL;
   }
   cJSON_AddStringToObject(scope, "type", "user");
   cJSON_DeleteItemFromObjectCaseSensitive(wire, "scope");
   cJSON_AddItemToObject(wire, "scope", scope);
   char *encoded = cJSON_PrintUnformatted(wire);
   cJSON_Delete(wire);
   if (!encoded)
      return NULL;
   /* Source code is not screened as memory text is: ordinary code is full of
    * `token = ...`, and the index must hold each file as the branch has it. */
   const cJSON *wire_operation = cJSON_GetObjectItemCaseSensitive(request, "operation");
   int code_index =
       cJSON_IsString(wire_operation) && strcmp(wire_operation->valuestring, "code-index") == 0;
   if (vault_content_protect_json && !code_index)
   {
      char *safe = NULL;
      if (vault_content_protect_json(encoded, &safe))
      {
         free(encoded);
         return NULL;
      }
      if (safe)
      {
         free(encoded);
         encoded = safe;
      }
   }
   size_t request_len = strlen(encoded);
   if (request_len == 0 || request_len > OURO_MODULE_MESSAGE_MAX_BODY || request_len > UINT32_MAX)
   {
      free(encoded);
      return NULL;
   }
   aimee_tls_buf_slot_t *resp_slot = NULL;
   uint8_t *response = aimee_tls_buf_acquire(OURO_MODULE_MESSAGE_MAX_BODY, &resp_slot);
   uint32_t response_len = 0;
   if (!response)
   {
      free(encoded);
      return NULL;
   }
   uint64_t budget = MODULE_MEMORY_DATA_DEADLINE_NS;
   const char *backend = config_memory_backend_current();
   if (backend && backend[0] && strcmp(backend, "native") != 0 &&
       strcmp(backend, "aimee-native") != 0)
      budget = 120ULL * 1000000000ULL;
   const cJSON *operation = cJSON_GetObjectItemCaseSensitive(request, "operation");
   if (cJSON_IsString(operation) && strcmp(operation->valuestring, "reset-derived") == 0)
      budget = 120ULL * 1000000000ULL;
   const cJSON *index = cJSON_GetObjectItemCaseSensitive(request, "code_index");
   const char *route = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(index, "route"));
   if (cJSON_IsString(operation) && strcmp(operation->valuestring, "code-index") == 0)
      budget = MODULE_CODE_INDEX_DEADLINE_NS;
   uint64_t started = aimee_monotonic_ns();
   int rc = call_module_with_budget(AIMEE_MEMORY_EVENT_DATA, AIMEE_MEMORY_STAGE_DATA, encoded,
                                    (uint32_t)request_len, response, OURO_MODULE_MESSAGE_MAX_BODY,
                                    &response_len, budget);
   free(encoded);
   if (rc != 0)
   {
      /* The bus logs the bare result. Say which request it was, and whether it
       * ran out of time or was refused at once, so the caller's own "no answer"
       * line can be traced to a cause. */
      uint64_t ended = aimee_monotonic_ns();
      const char *phase = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(index, "phase"));
      const char *project =
          cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(index, "project"));
      aimee_log(LOG_WARN, "memory", "%s%s%s%s%s%s%s failed: %s after %llums (budget %llums)",
                cJSON_IsString(operation) ? operation->valuestring : "data request",
                route ? " " : "", route ? route : "", phase ? " " : "", phase ? phase : "",
                project ? " of " : "", project ? project : "", module_call_result_name(rc),
                (unsigned long long)(ended > started ? (ended - started) / 1000000ULL : 0),
                (unsigned long long)(budget / 1000000ULL));
   }
   cJSON *decoded = NULL;
   if (rc == 0 && response_len > 0)
      decoded = cJSON_ParseWithLength((const char *)response, response_len);
   aimee_tls_buf_release(resp_slot, response, response_len);
   return decoded;
}

static int learning_classify(const char *signal, uint32_t *sink_mask)
{
   uint8_t request[AIMEE_LEARNING_REQUEST_LEN], response[AIMEE_LEARNING_RESPONSE_LEN];
   uint32_t response_len = 0;
   return aimee_learning_request_encode(signal, request, sizeof(request)) == 0 &&
                  call_module(AIMEE_LEARNING_EVENT_OBSERVE, AIMEE_LEARNING_STAGE_OBSERVE, request,
                              sizeof(request), response, sizeof(response), &response_len) == 0
              ? aimee_learning_response_decode(response, response_len, sink_mask)
              : -1;
}

static int delegate_canonicalize(const char *role, char *out, size_t out_cap)
{
   uint8_t request[AIMEE_DELEGATES_MESSAGE_LEN], response[AIMEE_DELEGATES_MESSAGE_LEN];
   uint32_t response_len = 0;
   return aimee_delegates_message_encode(AIMEE_DELEGATES_REQUEST_MAGIC, role, request,
                                         sizeof(request)) == 0 &&
                  call_module(AIMEE_DELEGATES_EVENT_INVOKE, AIMEE_DELEGATES_STAGE_INVOKE, request,
                              sizeof(request), response, sizeof(response), &response_len) == 0
              ? aimee_delegates_message_decode(response, response_len,
                                               AIMEE_DELEGATES_RESPONSE_MAGIC, out, out_cap)
              : -1;
}

/* A prompt is carried whole, so the request is sized to it rather than to a
 * fixed frame. Failure leaves the caller's outputs untouched and reports -1:
 * guessing a capability set here would route work to a model that cannot see
 * half its input, which is worse than refusing to route it. */
static int delegate_infer_caps(const char *prompt, int tools_enabled, unsigned *required_caps,
                               int *min_context)
{
   size_t prompt_len = prompt ? strlen(prompt) : 0;
   if (prompt_len > AIMEE_DELEGATES_CAP_PROMPT_MAX)
      return -1;
   size_t request_cap = AIMEE_DELEGATES_CAP_HEADER_LEN + prompt_len;
   uint8_t *request = malloc(request_cap);
   if (!request)
      return -1;
   size_t request_len =
       aimee_delegates_cap_request_encode(prompt, prompt_len, tools_enabled, request, request_cap);
   uint8_t response[AIMEE_DELEGATES_CAP_RESPONSE_LEN];
   uint32_t response_len = 0;
   int rc =
       request_len > 0 &&
               call_module(AIMEE_DELEGATES_EVENT_CAPABILITIES, AIMEE_DELEGATES_STAGE_CAPABILITIES,
                           request, (uint32_t)request_len, response, sizeof(response),
                           &response_len) == 0
           ? aimee_delegates_cap_response_decode(response, response_len, required_caps, min_context)
           : -1;
   free(request);
   return rc;
}

static int delegate_chain(unsigned op, int has_depth, int has_parent, int parent_known,
                          int parent_active, int parent_depth, int max_depth, int *flag,
                          int32_t *current_depth)
{
   uint8_t request[AIMEE_DELEGATES_CHAIN_REQUEST_LEN];
   uint8_t response[AIMEE_DELEGATES_CHAIN_RESPONSE_LEN];
   uint32_t response_len = 0;
   return aimee_delegates_chain_request_encode(op, has_depth, has_parent, parent_known,
                                               parent_active, (int32_t)parent_depth,
                                               (int32_t)max_depth, request, sizeof(request)) == 0 &&
                  call_module(AIMEE_DELEGATES_EVENT_CHAIN, AIMEE_DELEGATES_STAGE_CHAIN, request,
                              sizeof(request), response, sizeof(response), &response_len) == 0
              ? aimee_delegates_chain_response_decode(response, response_len, flag, current_depth)
              : -1;
}

static int delegate_paths(const char *prompt, unsigned max_paths, char *paths, size_t path_stride)
{
   size_t prompt_len = prompt ? strlen(prompt) : 0;
   if (prompt_len > AIMEE_DELEGATES_PATHS_PROMPT_MAX)
      return -1;
   size_t request_cap = AIMEE_DELEGATES_PATHS_HEADER_LEN + prompt_len;
   uint8_t *request = malloc(request_cap);
   if (!request)
      return -1;
   size_t request_len =
       aimee_delegates_paths_request_encode(prompt, prompt_len, max_paths, request, request_cap);

   /* Bounded by what the module can return: a count it caps, each path bounded
    * by the caller's stride, plus a two-byte length prefix each. */
   uint32_t response_cap =
       (uint32_t)(AIMEE_DELEGATES_PATHS_RESP_HEADER_LEN + max_paths * (path_stride + 2));
   uint8_t *response = malloc(response_cap);
   if (!response)
   {
      free(request);
      return -1;
   }
   uint32_t response_len = 0;
   int rc = request_len > 0 &&
                    call_module(AIMEE_DELEGATES_EVENT_PATHS, AIMEE_DELEGATES_STAGE_PATHS, request,
                                (uint32_t)request_len, response, response_cap, &response_len) == 0
                ? aimee_delegates_paths_response_decode(response, response_len, paths, path_stride,
                                                        max_paths)
                : -1;
   free(request);
   free(response);
   return rc;
}

static int delegate_handoff(const char *text, const char *owned_files_json,
                            int require_verification, delegate_handoff_validation_t *out)
{
   size_t text_len = text ? strlen(text) : 0;
   size_t owned_len = owned_files_json ? strlen(owned_files_json) : 0;
   if (text_len > AIMEE_DELEGATES_HANDOFF_TEXT_MAX || owned_len > AIMEE_DELEGATES_HANDOFF_TEXT_MAX)
      return -1;
   size_t request_cap = AIMEE_DELEGATES_HANDOFF_HEADER_LEN + text_len + owned_len;
   uint8_t *request = malloc(request_cap);
   if (!request)
      return -1;
   size_t request_len = aimee_delegates_handoff_request_encode(
       text, text_len, owned_files_json, owned_len, require_verification, request, request_cap);

   uint8_t response[AIMEE_DELEGATES_HANDOFF_RESPONSE_LEN];
   uint32_t response_len = 0;
   int rc =
       request_len > 0 &&
               call_module(AIMEE_DELEGATES_EVENT_HANDOFF, AIMEE_DELEGATES_STAGE_HANDOFF, request,
                           (uint32_t)request_len, response, sizeof(response), &response_len) == 0
           ? 0
           : -1;
   free(request);
   if (rc != 0 || response_len != AIMEE_DELEGATES_HANDOFF_RESPONSE_LEN ||
       aimee_delegates_get_u32(response) != AIMEE_DELEGATES_HANDOFF_RESPONSE_MAGIC)
      return -1;

   out->valid = (int)aimee_delegates_get_u32(response + 4);
   out->repair_attempted = (int)aimee_delegates_get_u32(response + 8);
   out->done_without_verification = (int)aimee_delegates_get_u32(response + 12);
   out->needs_supervisor_review = (int)aimee_delegates_get_u32(response + 16);
   out->changed_files_count = (int)aimee_delegates_get_u32(response + 20);
   out->outside_ownership_count = (int)aimee_delegates_get_u32(response + 24);
   out->passed_tests = (int)aimee_delegates_get_u32(response + 28);
   out->commands_run = (int)aimee_delegates_get_u32(response + 32);
   aimee_delegates_handoff_field(response, 36, AIMEE_DELEGATES_HANDOFF_STATUS_LEN, out->status,
                                 sizeof(out->status));
   aimee_delegates_handoff_field(response, 36 + AIMEE_DELEGATES_HANDOFF_STATUS_LEN,
                                 AIMEE_DELEGATES_HANDOFF_STATUS_LEN, out->raw_status,
                                 sizeof(out->raw_status));
   aimee_delegates_handoff_field(response, 36 + 2 * AIMEE_DELEGATES_HANDOFF_STATUS_LEN,
                                 AIMEE_DELEGATES_HANDOFF_ERROR_LEN, out->error, sizeof(out->error));
   /* A malformed handoff is a verdict, not a transport failure: the module
    * answered, and the answer is "not valid". The caller distinguishes the two
    * by the return code, so an invalid handoff must report non-zero here while
    * still carrying its reason in *out. */
   return out->valid ? 0 : -1;
}

/* Recovering tool calls from prose: the caller's tool inventory is gathered
 * here, at the boundary, because the module cannot look tools up itself and the
 * call sites should not have to carry the list around. */
static int delegate_rescue(const char *text, int allow_json, int detect_only, aimee_message_t *out)
{
   const char *names[AIMEE_DELEGATES_RESCUE_KNOWN_MAX];
   size_t length = text ? strlen(text) : 0;
   if (!length)
      return 0;
   if (length > AIMEE_DELEGATES_RESCUE_TEXT_MAX)
      return -1;
   int count = agent_tool_known_names(names, (int)AIMEE_DELEGATES_RESCUE_KNOWN_MAX);
   if (count < 0 || count > (int)AIMEE_DELEGATES_RESCUE_KNOWN_MAX)
      return -1;
   size_t capacity = AIMEE_DELEGATES_RESCUE_REQ_HEADER_LEN + length;
   for (int i = 0; i < count; i++)
   {
      size_t n = strlen(names[i]);
      if (n > 65535 || capacity > OURO_MODULE_MESSAGE_MAX_BODY - 2 - n)
         return -1;
      capacity += 2 + n;
   }
   uint8_t *request = malloc(capacity);
   if (!request)
      return -1;
   size_t used = aimee_delegates_rescue_request_encode(
       text, length, names, (size_t)count, allow_json,
       detect_only ? AIMEE_DELEGATES_RESCUE_MODE_DETECT : AIMEE_DELEGATES_RESCUE_MODE_PARSE,
       request, capacity);
   if (!used)
   {
      free(request);
      return -1;
   }
   size_t response_capacity = length * 6 + 4096u * 128u + 1024u;
   if (response_capacity > OURO_MODULE_MESSAGE_MAX_BODY)
      response_capacity = OURO_MODULE_MESSAGE_MAX_BODY;
   char *response = malloc(response_capacity);
   if (!response)
   {
      free(request);
      return -1;
   }
   uint32_t response_length = 0;
   int rc = call_module(AIMEE_DELEGATES_EVENT_RESCUE, AIMEE_DELEGATES_STAGE_RESCUE, request,
                        (uint32_t)used, response, (uint32_t)response_capacity, &response_length);
   free(request);
   if (rc != OURO_MODULE_CALL_OK)
   {
      free(response);
      return rc == OURO_MODULE_CALL_CAPABILITY_ABSENT ? 0 : -1;
   }
   const char *end = NULL;
   cJSON *root = cJSON_ParseWithLengthOpts(response, response_length, &end, 0);
   if (end)
      while (end < response + response_length &&
             (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n'))
         end++;
   int result = -1;
   if (!cJSON_IsObject(root) || !aimee_ir_json_unique(root) || end != response + response_length)
      goto done;
   const cJSON *field;
   cJSON_ArrayForEach(field, root) if (strcmp(field->string, "version") &&
                                       strcmp(field->string, "matched") &&
                                       strcmp(field->string, "message")) goto done;
   const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
   const cJSON *matched = cJSON_GetObjectItemCaseSensitive(root, "matched");
   const cJSON *message = cJSON_GetObjectItemCaseSensitive(root, "message");
   if (!cJSON_IsNumber(version) || version->valuedouble != 1 || !cJSON_IsBool(matched))
      goto done;
   if (detect_only)
   {
      if (!message)
         result = cJSON_IsTrue(matched);
      goto done;
   }
   if (cJSON_IsFalse(matched))
   {
      if (!message)
         result = 0;
      goto done;
   }
   if (!out || aimee_ir_message_parse(message, out))
      goto done;
   result = 0;
   for (int i = 0; i < out->n_blocks; i++)
      result += out->blocks[i].type == AIMEE_BLK_TOOL_USE;
done:
   cJSON_Delete(root);
   free(response);
   return result;
}

static int delegate_verify(int op, int a, int b, int max_signal_status, int *outcome_out,
                           int *escalate_out)
{
   uint8_t request[AIMEE_DELEGATES_VERIFY_REQUEST_LEN];
   uint8_t response[AIMEE_DELEGATES_VERIFY_RESPONSE_LEN];
   uint32_t response_len = 0;

   if (!outcome_out || !escalate_out ||
       aimee_delegates_verify_request_encode((unsigned)op, a, b, max_signal_status, request,
                                             sizeof(request)) != 0 ||
       call_module(AIMEE_DELEGATES_EVENT_VERIFY, AIMEE_DELEGATES_STAGE_VERIFY, request,
                   sizeof(request), response, sizeof(response), &response_len) != 0 ||
       response_len != AIMEE_DELEGATES_VERIFY_RESPONSE_LEN ||
       aimee_delegates_get_u32(response) != AIMEE_DELEGATES_VERIFY_RESPONSE_MAGIC)
      return -1;

   *outcome_out = (int)aimee_delegates_get_u32(response + 4);
   *escalate_out = (int)aimee_delegates_get_u32(response + 8);
   return 0;
}

/* A coordinated run's cost to the supervisor. The tasks and the agent tiers are
 * gathered here because they are the caller's rows and the caller's config; the
 * module reads the four fields the rule needs and forgets them. */
static void delegate_economics(const db1_coord_task_t *tasks, int task_count,
                               const agent_config_t *cfg, delegate_economics_report_t *out)
{
   if (!out || task_count < 0 || (uint32_t)task_count > AIMEE_DELEGATES_ECON_MAX_TASKS)
      return;
   int agent_count = cfg ? cfg->agent_count : 0;
   if (agent_count < 0 || (uint32_t)agent_count > AIMEE_DELEGATES_ECON_MAX_AGENTS)
      return;

   size_t cap = AIMEE_DELEGATES_ECON_REQ_HEADER_LEN;
   for (int i = 0; i < task_count; i++)
   {
      cap += 12 + strlen(tasks[i].status) + strlen(tasks[i].claimed_by) + strlen(tasks[i].files) +
             strlen(tasks[i].result);
   }
   for (int i = 0; i < agent_count; i++)
      cap += 2 + strlen(cfg->agents[i].name) + 4;

   uint8_t *request = malloc(cap);
   if (!request)
      return;
   size_t at = aimee_delegates_econ_request_begin((uint32_t)task_count, (uint32_t)agent_count,
                                                  request, cap);
   for (int i = 0; i < task_count && at; i++)
   {
      at = aimee_delegates_econ_put_task(tasks[i].status, tasks[i].claimed_by, tasks[i].files,
                                         tasks[i].result, request, at, cap);
   }
   for (int i = 0; i < agent_count && at; i++)
      at = aimee_delegates_econ_put_agent(cfg->agents[i].name, cfg->agents[i].cost_tier, request,
                                          at, cap);
   if (at == 0 || at > UINT32_MAX)
   {
      free(request);
      return;
   }

   uint8_t response[AIMEE_DELEGATES_ECON_RESPONSE_LEN];
   uint32_t response_len = 0;
   int rc = call_module(AIMEE_DELEGATES_EVENT_ECONOMICS, AIMEE_DELEGATES_STAGE_ECONOMICS, request,
                        (uint32_t)at, response, sizeof(response), &response_len);
   free(request);
   if (rc != 0 || response_len != AIMEE_DELEGATES_ECON_RESPONSE_LEN ||
       aimee_delegates_get_u32(response) != AIMEE_DELEGATES_ECON_RESPONSE_MAGIC)
      return;

   int *fields[] = {
       &out->delegate_count,
       &out->tier_counts[0],
       &out->tier_counts[1],
       &out->tier_counts[2],
       &out->tier_counts[3],
       &out->unknown_tier_count,
       &out->prompt_tokens_total,
       &out->completion_tokens_total,
       &out->delegate_tokens_estimated,
       &out->tokenized_delegate_results,
       &out->supervisor_prompt_tokens_estimated,
       &out->handoff_count,
       &out->valid_handoffs,
       &out->invalid_handoffs,
       &out->focused_tests_run_by_delegates,
       &out->delegates_with_focused_tests,
       &out->manual_integration_events,
       &out->supervisor_actions_required,
       &out->reviewer_findings_blocking,
   };
   for (unsigned i = 0; i < AIMEE_DELEGATES_ECON_FIELD_COUNT; i++)
      *fields[i] = (int)aimee_delegates_get_u32(response + 4 + i * 4);

   size_t off = 4 + AIMEE_DELEGATES_ECON_FIELD_COUNT * 4;
   aimee_delegates_handoff_field(response, off, AIMEE_DELEGATES_ECON_VERDICT_LEN, out->verdict,
                                 sizeof(out->verdict));
   off += AIMEE_DELEGATES_ECON_VERDICT_LEN;
   aimee_delegates_handoff_field(response, off, AIMEE_DELEGATES_ECON_ADVICE_LEN,
                                 out->recommendation, sizeof(out->recommendation));
   off += AIMEE_DELEGATES_ECON_ADVICE_LEN;
   aimee_delegates_handoff_field(response, off, AIMEE_DELEGATES_ECON_LABEL_LEN, out->verdict_label,
                                 sizeof(out->verdict_label));
   off += AIMEE_DELEGATES_ECON_LABEL_LEN;
   aimee_delegates_handoff_field(response, off, AIMEE_DELEGATES_ECON_LABEL_LEN,
                                 out->cost_model_label, sizeof(out->cost_model_label));
}

/* Where a run's patches stand. The task rows are gathered here; the module
 * reads the six fields the rule needs and forgets them. */
static void delegate_patch_coord(const db1_coord_task_t *tasks, int task_count,
                                 delegate_patch_report_t *out)
{
   if (!out || task_count < 0 || (uint32_t)task_count > AIMEE_DELEGATES_PATCH_MAX_TASKS)
      return;

   size_t cap = AIMEE_DELEGATES_PATCH_REQ_HEADER_LEN;
   for (int i = 0; i < task_count; i++)
   {
      cap += 20 + strlen(tasks[i].status) + strlen(tasks[i].error) + strlen(tasks[i].files) +
             strlen(tasks[i].result);
   }

   uint8_t *request = malloc(cap);
   if (!request)
      return;
   size_t at = aimee_delegates_patch_request_begin((uint32_t)task_count, request, cap);
   for (int i = 0; i < task_count && at; i++)
   {
      at = aimee_delegates_patch_put_task(tasks[i].id, tasks[i].step_id, tasks[i].status,
                                          tasks[i].error, tasks[i].files, tasks[i].result, request,
                                          at, cap);
   }
   if (at == 0 || at > UINT32_MAX)
   {
      free(request);
      return;
   }

   size_t response_cap = AIMEE_DELEGATES_PATCH_RESP_HEADER_LEN +
                         AIMEE_DELEGATES_PATCH_MAX_TASKS * AIMEE_DELEGATES_PATCH_TASK_REC_LEN;
   uint8_t *response = malloc(response_cap);
   if (!response)
   {
      free(request);
      return;
   }

   uint32_t response_len = 0;
   int rc = call_module(AIMEE_DELEGATES_EVENT_PATCH, AIMEE_DELEGATES_STAGE_PATCH, request,
                        (uint32_t)at, response, (uint32_t)response_cap, &response_len);
   free(request);
   if (rc != 0 || response_len < AIMEE_DELEGATES_PATCH_RESP_HEADER_LEN ||
       aimee_delegates_get_u32(response) != AIMEE_DELEGATES_PATCH_RESPONSE_MAGIC)
   {
      free(response);
      return;
   }

   int *run_fields[] = {
       &out->task_count,
       &out->implementation_packets,
       &out->planned,
       &out->running,
       &out->returned,
       &out->verified,
       &out->reviewable,
       &out->accepted,
       &out->failed,
       &out->needs_supervisor,
       &out->invalid_handoffs,
       &out->outside_ownership_touches,
       &out->patch_overlaps,
       &out->stale_worktrees,
       &out->focused_tests_passed,
       &out->reviewer_packets,
       &out->reviewer_blocking_findings,
       &out->reviewer_owner_packet_routes,
   };
   for (unsigned i = 0; i < AIMEE_DELEGATES_PATCH_RUN_FIELDS; i++)
      *run_fields[i] = (int)aimee_delegates_get_u32(response + 4 + i * 4);

   size_t off = 4 + AIMEE_DELEGATES_PATCH_RUN_FIELDS * 4;
   aimee_delegates_handoff_field(response, off, AIMEE_DELEGATES_PATCH_STATE_LEN,
                                 out->reviewer_status, sizeof(out->reviewer_status));
   off += AIMEE_DELEGATES_PATCH_STATE_LEN;
   aimee_delegates_handoff_field(response, off, AIMEE_DELEGATES_PATCH_NEXTCMD_LEN,
                                 out->recommended_next_command,
                                 sizeof(out->recommended_next_command));

   int count = out->task_count;
   if (count < 0 || (uint32_t)count > AIMEE_DELEGATES_PATCH_MAX_TASKS ||
       response_len != AIMEE_DELEGATES_PATCH_RESP_HEADER_LEN +
                           (uint32_t)count * AIMEE_DELEGATES_PATCH_TASK_REC_LEN)
   {
      /* The header and the body disagree: report nothing rather than a
       * partially decoded run. */
      memset(out, 0, sizeof(*out));
      free(response);
      return;
   }

   for (int i = 0; i < count; i++)
   {
      const uint8_t *rec = response + AIMEE_DELEGATES_PATCH_RESP_HEADER_LEN +
                           (size_t)i * AIMEE_DELEGATES_PATCH_TASK_REC_LEN;
      delegate_patch_task_report_t *tr = &out->tasks[i];
      int *task_fields[] = {
          &tr->task_id,
          &tr->step_id,
          &tr->handoff_valid,
          &tr->changed_files_count,
          &tr->passed_tests,
          &tr->outside_ownership_count,
          &tr->overlap_task_id,
          &tr->stale_base,
          &tr->supervisor_actions,
      };
      for (unsigned f = 0; f < AIMEE_DELEGATES_PATCH_TASK_FIELDS; f++)
         *task_fields[f] = (int)aimee_delegates_get_u32(rec + f * 4);

      size_t s_off = AIMEE_DELEGATES_PATCH_TASK_FIELDS * 4;
      aimee_delegates_handoff_field(rec, s_off, AIMEE_DELEGATES_PATCH_STATE_LEN, tr->task_status,
                                    sizeof(tr->task_status));
      s_off += AIMEE_DELEGATES_PATCH_STATE_LEN;
      aimee_delegates_handoff_field(rec, s_off, AIMEE_DELEGATES_PATCH_STATE_LEN, tr->patch_state,
                                    sizeof(tr->patch_state));
      s_off += AIMEE_DELEGATES_PATCH_STATE_LEN;
      aimee_delegates_handoff_field(rec, s_off, AIMEE_DELEGATES_PATCH_STATE_LEN, tr->handoff_status,
                                    sizeof(tr->handoff_status));
      s_off += AIMEE_DELEGATES_PATCH_STATE_LEN;
      aimee_delegates_handoff_field(rec, s_off, AIMEE_DELEGATES_PATCH_NOTE_LEN, tr->note,
                                    sizeof(tr->note));
   }
   free(response);
}

/* What a role implies about how it is run. One call answers whichever question
 * the caller asked; the module resolves the alias itself, so every answer is
 * computed from the same canonical spelling. */
static int delegate_role_policy(int op, const char *role, int a, int b, int c, int *out)
{
   uint8_t request[AIMEE_DELEGATES_ROLEPOL_REQUEST_LEN];
   uint8_t response[AIMEE_DELEGATES_ROLEPOL_RESPONSE_LEN];
   uint32_t response_len = 0;

   if (!out ||
       aimee_delegates_rolepol_request_encode(role, a, b, c, request, sizeof(request)) != 0 ||
       call_module(AIMEE_DELEGATES_EVENT_ROLEPOL, AIMEE_DELEGATES_STAGE_ROLEPOL, request,
                   sizeof(request), response, sizeof(response), &response_len) != 0 ||
       response_len != AIMEE_DELEGATES_ROLEPOL_RESPONSE_LEN ||
       aimee_delegates_get_u32(response) != AIMEE_DELEGATES_ROLEPOL_RESPONSE_MAGIC)
      return -1;

   switch (op)
   {
   case DELEGATE_ROLE_OP_IS_WRITE:
      *out = (int)aimee_delegates_get_u32(response + 4);
      return 0;
   case DELEGATE_ROLE_OP_BUILTIN:
      *out = (int)aimee_delegates_get_u32(response + 8);
      return 0;
   case DELEGATE_ROLE_OP_CACHE:
      *out = (int)aimee_delegates_get_u32(response + 12);
      return 0;
   case DELEGATE_ROLE_OP_AUTO_TOOLS:
      *out = (int)aimee_delegates_get_u32(response + 16);
      return 0;
   case DELEGATE_ROLE_OP_FINAL_TURNS:
      *out = (int)aimee_delegates_get_u32(response + 20);
      return 0;
   case DELEGATE_ROLE_OP_PARENT_DIFF:
      *out = (int)aimee_delegates_get_u32(response + 24);
      return 0;
   case DELEGATE_ROLE_OP_TASK_SHAPE:
      *out = (int)aimee_delegates_get_u32(response + 28);
      return 0;
   default:
      return -1;
   }
}

/* The create argv for a delegate container, decided by the module.
 *
 * The request is built here and the answer is used verbatim: this adapter makes
 * no decision about mounts, environment, the container's name or its flags. It
 * is a wire, and deliberately nothing more -- a "small fix" applied here would
 * be a rule with none of the module's checks behind it.
 *
 * The mount table is the largest field (the runtime's report of this process's
 * own mounts), so the request buffer is sized for it rather than hand-counted. */
static int delegate_launch_args(const aimee_delegates_launch_spec_t *spec, char *name_out,
                                size_t name_cap, const char **argv_out, size_t argv_cap,
                                size_t *arg_len_out, uint8_t *buf, size_t buf_cap)
{
   if (!spec || !buf || buf_cap < 2)
      return -1;

   size_t request_cap = 1u << 20;
   uint8_t *request = malloc(request_cap);
   if (!request)
      return -1;
   size_t request_len = aimee_delegates_launch_request_encode(spec, request, request_cap);
   if (request_len == 0)
   {
      free(request);
      return -1;
   }

   /* One byte of slack: the caller NUL-terminates the last argv entry in place,
    * which writes one past the response. */
   uint32_t response_len = 0;
   int rc = call_module(AIMEE_DELEGATES_EVENT_LAUNCH, AIMEE_DELEGATES_STAGE_LAUNCH, request,
                        (uint32_t)request_len, buf, (uint32_t)(buf_cap - 1), &response_len);
   free(request);
   if (rc != 0)
      return -1;

   return aimee_delegates_launch_response_decode(buf, response_len, name_out, name_cap, argv_out,
                                                 argv_cap, arg_len_out);
}

/* The Dockerfile a sandbox image is built from, and the tag naming its content.
 * A wire, like the launch adapter: it validates nothing and renders nothing. */
static int delegate_image_spec(const char *base, const char *const *pkgs, int npkgs,
                               const char *verbatim, char *tag, size_t tag_cap, char *dockerfile,
                               size_t df_cap)
{
   /* An operator-committed Dockerfile can be large, so both buffers are heap. */
   size_t request_cap = 1u << 20;
   size_t response_cap = (1u << 20) + 4096;
   uint8_t *request = malloc(request_cap);
   uint8_t *response = malloc(response_cap);
   if (!request || !response)
   {
      free(request);
      free(response);
      return -1;
   }
   size_t request_len =
       aimee_delegates_imgspec_request_encode(base, pkgs, npkgs, verbatim, request, request_cap);
   if (request_len == 0)
   {
      free(request);
      free(response);
      return -1;
   }

   uint32_t response_len = 0;
   int rc = call_module(AIMEE_DELEGATES_EVENT_IMGSPEC, AIMEE_DELEGATES_STAGE_IMGSPEC, request,
                        (uint32_t)request_len, response, (uint32_t)response_cap, &response_len);
   free(request);
   if (rc == 0)
      rc = aimee_delegates_imgspec_response_decode(response, response_len, tag, tag_cap, dockerfile,
                                                   df_cap);
   else
      rc = -1;
   free(response);
   return rc;
}

/* The isolation verdict for a container the runtime just started. A wire. */
static int delegate_isolation(const char *report, int probe_failed, int require_isolation,
                              int *refuse, int *warn, int *is_error, char *reason,
                              size_t reason_cap)
{
   uint8_t request[AIMEE_DELEGATES_ISOLATION_REPORT_MAX + 64];
   size_t request_len = aimee_delegates_isolation_request_encode(
       report, probe_failed, require_isolation, request, sizeof(request));
   if (request_len == 0)
      return -1;

   uint8_t response[2048];
   uint32_t response_len = 0;
   if (call_module(AIMEE_DELEGATES_EVENT_ISOLATION, AIMEE_DELEGATES_STAGE_ISOLATION, request,
                   (uint32_t)request_len, response, sizeof(response), &response_len) != 0)
      return -1;
   return aimee_delegates_isolation_response_decode(response, response_len, refuse, warn, is_error,
                                                    reason, reason_cap);
}

/* Which built sandbox images may be deleted. A wire: the inventory goes out and
 * the verdicts come back, and nothing here decides either. */
static int delegate_image_gc(const uint8_t *request, size_t request_len, uint8_t *response,
                             size_t response_cap, size_t *response_len)
{
   uint32_t got = 0;
   if (call_module(AIMEE_DELEGATES_EVENT_IMGGC, AIMEE_DELEGATES_STAGE_IMGGC, request,
                   (uint32_t)request_len, response, (uint32_t)response_cap, &got) != 0)
      return -1;
   *response_len = got;
   return 0;
}

/* Which agents may serve this packet. A wire. */
static int delegate_route_filter(const uint8_t *request, size_t request_len, uint8_t *response,
                                 size_t response_cap, size_t *response_len)
{
   uint32_t got = 0;
   if (call_module(AIMEE_DELEGATES_EVENT_ROUTEFILTER, AIMEE_DELEGATES_STAGE_ROUTEFILTER, request,
                   (uint32_t)request_len, response, (uint32_t)response_cap, &got) != 0)
      return -1;
   *response_len = got;
   return 0;
}

/* Did a successful write delegate change anything? A wire. */
static int delegate_noop_write(unsigned flags, int named_count, int *noop, int *benign,
                               char *message, size_t message_cap)
{
   uint8_t request[AIMEE_DELEGATES_NOOPWRITE_REQUEST_LEN];
   if (aimee_delegates_noopwrite_request_encode(flags, named_count, request, sizeof(request)) != 0)
      return -1;

   uint8_t response[1024];
   uint32_t response_len = 0;
   if (call_module(AIMEE_DELEGATES_EVENT_NOOPWRITE, AIMEE_DELEGATES_STAGE_NOOPWRITE, request,
                   sizeof(request), response, sizeof(response), &response_len) != 0)
      return -1;
   return aimee_delegates_noopwrite_response_decode(response, response_len, noop, benign, message,
                                                    message_cap);
}

/* What a delegate plan becomes. A passthrough: the caller encodes, because the
 * caller is what holds the plan and the filesystem facts that go with it. */
static int delegate_launch_plan(const uint8_t *request, size_t request_len, uint8_t *response,
                                size_t response_cap, size_t *response_len)
{
   uint32_t got = 0;
   if (call_module(AIMEE_DELEGATES_EVENT_LAUNCHPLAN, AIMEE_DELEGATES_STAGE_LAUNCHPLAN, request,
                   (uint32_t)request_len, response, (uint32_t)response_cap, &got) != 0)
      return -1;
   *response_len = got;
   return 0;
}

/* Did a review look at what it reviewed? A wire. */
static int delegate_review_evidence(const char *role, const char *response, unsigned flags,
                                    unsigned *verdict, char *message, size_t message_cap)
{
   /* A delegate's report, plus a short role. Larger than any real review; a
    * report that does not fit is not judged rather than judged in part.
    * Heap-allocated so every idle server thread does not carry 256 KB in .tbss. */
   const size_t request_cap = 256 * 1024;
   uint8_t *request = malloc(request_cap);
   if (!request)
      return -1;
   int request_len =
       aimee_delegates_reviewev_request_encode(role, response, flags, request, request_cap);
   if (request_len < 0)
   {
      free(request);
      return -1;
   }

   uint8_t buf[1024];
   uint32_t response_len = 0;
   int call_rc = call_module(AIMEE_DELEGATES_EVENT_REVIEWEV, AIMEE_DELEGATES_STAGE_REVIEWEV,
                             request, (uint32_t)request_len, buf, sizeof(buf), &response_len);
   free(request);
   if (call_rc != 0)
      return -1;
   return aimee_delegates_reviewev_response_decode(buf, response_len, verdict, message,
                                                   message_cap);
}

/* Did the delegate touch the files its brief named? A passthrough: the caller
 * encodes, because the caller holds the paths and the facts about them. */
static int delegate_drift(const uint8_t *request, size_t request_len, unsigned *severity,
                          char *message, size_t message_cap)
{
   uint8_t response[4096];
   uint32_t response_len = 0;
   if (call_module(AIMEE_DELEGATES_EVENT_DRIFT, AIMEE_DELEGATES_STAGE_DRIFT, request,
                   (uint32_t)request_len, response, sizeof(response), &response_len) != 0)
      return -1;
   return aimee_delegates_drift_response_decode(response, response_len, severity, message,
                                                message_cap);
}

/* What a delegate may do. A passthrough: the caller encodes, because the caller
 * holds the role and the definition that came with it. */
static int delegate_permissions(const uint8_t *request, size_t request_len, uint8_t *response,
                                size_t response_cap, size_t *response_len)
{
   uint32_t got = 0;
   if (call_module(AIMEE_DELEGATES_EVENT_PERMS, AIMEE_DELEGATES_STAGE_PERMS, request,
                   (uint32_t)request_len, response, (uint32_t)response_cap, &got) != 0)
      return -1;
   *response_len = got;
   return 0;
}

extern int agent_tools_module_native_has(const char *) __attribute__((weak));
extern int agent_tools_module_native_metadata(const char *, aimee_tool_metadata_t *)
    __attribute__((weak));
static int tool_metadata(const char *name, aimee_tool_metadata_t *metadata)
{
   if (agent_tools_module_native_has && agent_tools_module_native_has(name))
      return agent_tools_module_native_metadata ? agent_tools_module_native_metadata(name, metadata)
                                                : -1;
   uint8_t request[AIMEE_TOOLS_METADATA_REQUEST_MAX], response[AIMEE_TOOLS_METADATA_LEN];
   uint32_t response_len = 0;
   size_t request_len = aimee_tools_metadata_request_encode(name, request, sizeof request);
   if (!request_len ||
       call_module(AIMEE_TOOLS_EVENT_DISPATCH, AIMEE_TOOLS_STAGE_DISPATCH, request,
                   (uint32_t)request_len, response, sizeof(response), &response_len) != 0)
      return -1;
   return aimee_tools_metadata_response_decode(response, response_len, metadata);
}

static int tool_classify(const char *name, int *classification)
{
   aimee_tool_metadata_t metadata;
   if (!classification || tool_metadata(name, &metadata) != 0)
      return -1;
   *classification = (int)metadata.classification;
   return 0;
}

static int delegate_exit_classify(const uint8_t *request, size_t request_len, uint8_t *response,
                                  size_t response_cap, size_t *response_len)
{
   uint32_t got = 0;
   if (call_module(AIMEE_DELEGATES_EVENT_EXIT_CLASSIFY, AIMEE_DELEGATES_STAGE_EXIT_CLASSIFY,
                   request, (uint32_t)request_len, response, (uint32_t)response_cap, &got) != 0)
      return -1;
   *response_len = got;
   return 0;
}

static int tool_lsp_bridge(const uint8_t *request, size_t request_len, uint8_t *response,
                           size_t response_cap, size_t *response_len)
{
   uint32_t got = 0;
   if (call_module(AIMEE_TOOLS_EVENT_LSP_BRIDGE, AIMEE_TOOLS_STAGE_LSP_BRIDGE, request,
                   (uint32_t)request_len, response, (uint32_t)response_cap, &got) != 0)
      return -1;
   *response_len = got;
   return 0;
}

static int server_otel_export(const uint8_t *request, size_t request_len, uint8_t *response,
                              size_t response_cap, size_t *response_len)
{
   uint32_t got = 0;
   if (call_module(AIMEE_SERVER_EVENT_OTEL_EXPORT, AIMEE_SERVER_STAGE_OTEL_EXPORT, request,
                   (uint32_t)request_len, response, (uint32_t)response_cap, &got) != 0)
      return -1;
   *response_len = got;
   return 0;
}

static int workspace_validate(const char *ref, size_t ref_len, int *allowed)
{
   uint8_t request[AIMEE_WORKSPACE_REQUEST_LEN], response[AIMEE_WORKSPACE_RESPONSE_LEN];
   uint32_t response_len = 0;
   return aimee_workspace_request_encode(ref, ref_len, request, sizeof(request)) == 0 &&
                  call_module(AIMEE_WORKSPACE_EVENT_ACCESS, AIMEE_WORKSPACE_STAGE_ACCESS, request,
                              sizeof(request), response, sizeof(response), &response_len) == 0
              ? aimee_workspace_response_decode(response, response_len, allowed)
              : -1;
}

static int git_classify(const char *op, aimee_git_classification_t *classification)
{
   uint8_t request[AIMEE_GIT_REQUEST_LEN], response[AIMEE_GIT_RESPONSE_LEN];
   uint32_t response_len = 0;
   return aimee_git_request_encode(op, request, sizeof(request)) == 0 &&
                  call_module(AIMEE_GIT_EVENT_OPERATION, AIMEE_GIT_STAGE_OPERATION, request,
                              sizeof(request), response, sizeof(response), &response_len) == 0
              ? aimee_git_response_decode(response, response_len, classification)
              : -1;
}

static int git_validate_ref(const char *ref, int *allowed)
{
   uint8_t request[AIMEE_GIT_REF_REQUEST_LEN], response[AIMEE_GIT_REF_RESPONSE_LEN];
   uint32_t response_len = 0;
   if (!allowed || aimee_git_ref_request_encode(ref, request, sizeof(request)) != 0)
      return -1;
   int result = call_module(AIMEE_GIT_EVENT_REF_VALIDATE, AIMEE_GIT_STAGE_REF_VALIDATE, request,
                            sizeof(request), response, sizeof(response), &response_len);
   return result == OURO_MODULE_CALL_OK
              ? aimee_git_ref_response_decode(response, response_len, allowed)
              : result;
}

static int governance_evaluate(int policy_active, const aimee_tool_identity_view_t *tools,
                               uint32_t tool_count, const char *stop_reason,
                               aimee_governance_decision_t *decision)
{
   if (!decision || !stop_reason || (policy_active != 0 && policy_active != 1) ||
       tool_count > AIMEE_GOVERNANCE_TOOL_COUNT_MAX || (tool_count && !tools))
      return -1;
   cJSON *request = cJSON_CreateObject();
   cJSON *items = request ? cJSON_AddArrayToObject(request, "tools") : NULL;
   if (!items || !cJSON_AddNumberToObject(request, "version", AIMEE_GOVERNANCE_WIRE_VERSION) ||
       !cJSON_AddBoolToObject(request, "policy_active", policy_active) ||
       !cJSON_AddStringToObject(request, "stop_reason", stop_reason))
      goto invalid;
   for (uint32_t i = 0; i < tool_count; i++)
   {
      cJSON *tool = cJSON_CreateObject();
      if (!tool)
         goto invalid;
      if (!cJSON_AddItemToArray(items, tool))
      {
         cJSON_Delete(tool);
         goto invalid;
      }
      if (!tools[i].name || !tools[i].name[0] ||
          !cJSON_AddStringToObject(tool, "name", tools[i].name) ||
          (tools[i].namespace_name &&
           !cJSON_AddStringToObject(tool, "namespace", tools[i].namespace_name)))
         goto invalid;
   }
   char *encoded = cJSON_PrintUnformatted(request);
   cJSON_Delete(request);
   if (!encoded)
      return -1;
   size_t request_len = strlen(encoded);
   uint8_t response[AIMEE_GOVERNANCE_RESPONSE_LEN];
   uint32_t response_len = 0;
   int result = -1;
   if (request_len && request_len <= OURO_MODULE_MESSAGE_MAX_BODY && request_len <= UINT32_MAX &&
       call_module(AIMEE_GOVERNANCE_EVENT_EVALUATE, AIMEE_GOVERNANCE_STAGE_EVALUATE, encoded,
                   (uint32_t)request_len, response, sizeof(response), &response_len) == 0)
      result = aimee_governance_response_decode(response, response_len, tool_count, decision);
   free(encoded);
   return result;
invalid:
   cJSON_Delete(request);
   return -1;
}

static int workflows_advance_decide(const char *bound_wi, const wfe_advance_args_t *args,
                                    const char *actual_stage, const char *actual_state,
                                    const char *last_nonce, wfe_advance_outcome_t *outcome)
{
   _Static_assert((int)WFE_ADV_OK == (int)AIMEE_WORKFLOWS_ADVANCE_OK, "workflow outcome drift");
   _Static_assert((int)WFE_ADV_BADARGS == (int)AIMEE_WORKFLOWS_ADVANCE_BADARGS,
                  "workflow outcome drift");
   uint8_t request[AIMEE_WORKFLOWS_REQUEST_LEN], response[AIMEE_WORKFLOWS_RESPONSE_LEN];
   uint32_t response_len = 0;
   aimee_workflows_advance_outcome_t decision;
   if (!args || !outcome ||
       aimee_workflows_request_encode(bound_wi, args->work_item_id, args->observed_stage,
                                      actual_stage, actual_state, args->have_nonce, args->nonce,
                                      last_nonce, request, sizeof(request)) != 0 ||
       call_module(AIMEE_WORKFLOWS_EVENT_ADVANCE, AIMEE_WORKFLOWS_STAGE_ADVANCE, request,
                   sizeof(request), response, sizeof(response), &response_len) != 0 ||
       aimee_workflows_response_decode(response, response_len, &decision) != 0)
      return -1;
   *outcome = (wfe_advance_outcome_t)decision;
   return 0;
}

int server_module_skill_should_fire(int hook_count, int interval, int *fire)
{
   uint8_t request[AIMEE_SKILLS_REQUEST_LEN], response[AIMEE_SKILLS_RESPONSE_LEN];
   uint32_t response_len = 0;
   return aimee_skills_request_encode(hook_count, interval, request, sizeof(request)) == 0 &&
                  call_module(AIMEE_SKILLS_EVENT_CONTEXT, AIMEE_SKILLS_STAGE_CONTEXT, request,
                              sizeof(request), response, sizeof(response), &response_len) == 0
              ? aimee_skills_response_decode(response, response_len, fire)
              : -1;
}

static int skill_trigger_match(const char *content, const char *tool_name, const char *subject,
                               int *match)
{
   if (!match)
      return -1;
   size_t request_len = aimee_skills_trigger_request_size(content, tool_name, subject);
   if (!request_len || request_len > OURO_MODULE_MESSAGE_MAX_BODY || request_len > UINT32_MAX)
      return -1;
   uint8_t *request = malloc(request_len);
   uint8_t response[AIMEE_SKILLS_TRIGGER_RESPONSE_LEN];
   uint32_t response_len = 0;
   if (!request)
      return -1;
   int rc =
       aimee_skills_trigger_request_encode(content, tool_name, subject, request, request_len) ==
                   0 &&
               call_module(AIMEE_SKILLS_EVENT_TRIGGER, AIMEE_SKILLS_STAGE_TRIGGER, request,
                           (uint32_t)request_len, response, sizeof(response), &response_len) == 0
           ? aimee_skills_trigger_response_decode(response, response_len, match)
           : -1;
   free(request);
   return rc;
}

static int runtime_web_http_status(const char *kind, uint32_t *http_status)
{
   uint8_t request[AIMEE_RUNTIME_WEB_REQUEST_LEN], response[AIMEE_RUNTIME_WEB_RESPONSE_LEN];
   uint32_t response_len = 0;
   return http_status && aimee_runtime_web_request_encode(kind, request, sizeof(request)) == 0 &&
                  call_module(AIMEE_RUNTIME_WEB_EVENT_CLASSIFY, AIMEE_RUNTIME_WEB_STAGE_CLASSIFY,
                              request, sizeof(request), response, sizeof(response),
                              &response_len) == 0
              ? aimee_runtime_web_response_decode(response, response_len, http_status)
              : -1;
}

static int response_key(const response_dedup_key_inputs_t *in, char *out, size_t out_cap)
{
   if (!in || !out || out_cap == 0)
      return -1;
   size_t request_len = aimee_response_request_size(in);
   if (!request_len || request_len > OURO_MODULE_MESSAGE_MAX_BODY || request_len > UINT32_MAX)
      return -1;
   uint8_t *request = malloc(request_len);
   uint8_t response[AIMEE_RESPONSE_KEY_MAX + 4u];
   uint32_t response_len = 0;
   if (!request)
      return -1;
   int rc =
       aimee_response_request_encode(in, request, request_len) == 0 &&
               call_module(AIMEE_RESPONSE_EVENT_COMPOSE, AIMEE_RESPONSE_STAGE_COMPOSE, request,
                           (uint32_t)request_len, response, sizeof(response), &response_len) == 0
           ? aimee_response_response_decode(response, response_len, out, out_cap)
           : -1;
   free(request);
   return rc;
}

/* The same canonical MDL scorer aimee-kb installs: artifacts the server
 * commits carry the same MDL features as those the KB commits. */
static int score_mdl(const char *candidate, const char *evidence, double *l_candidate,
                     double *l_residual, double *total)
{
   if (!l_candidate || !l_residual || !total)
      return -1;
   kb_mdl_score_t score = {0};
   if (kb_mdl_score(candidate, evidence, &score) != 0)
      return -1;
   *l_candidate = score.l_candidate;
   *l_residual = score.l_residual;
   *total = score.total;
   return 0;
}

void server_module_tools_adapters_configure(void)
{
   agent_tools_register_classifier(tool_classify);
   lsp_register_bridge_provider(tool_lsp_bridge);
   agent_tools_register_metadata(tool_metadata);
}

void server_module_stage_adapters_configure(void)
{
   learning_router_register_signal_classifier(learning_classify);
   aimee_kb_store_register_mdl_score_provider(score_mdl);
   delegate_role_register_canonicalizer(delegate_canonicalize);
   delegate_routing_register_capability_provider(delegate_infer_caps);
   delegate_register_chain_provider(delegate_chain);
   delegate_register_paths_provider(delegate_paths);
   delegate_register_handoff_provider(delegate_handoff);
   delegate_register_rescue_provider(delegate_rescue);
   delegate_register_verify_provider(delegate_verify);
   delegate_register_economics_provider(delegate_economics);
   delegate_register_patch_provider(delegate_patch_coord);
   delegate_register_role_policy_provider(delegate_role_policy);
   delegate_register_launch_args_provider(delegate_launch_args);
   delegate_register_image_spec_provider(delegate_image_spec);
   delegate_register_isolation_provider(delegate_isolation);
   delegate_register_image_gc_provider(delegate_image_gc);
   delegate_register_route_filter_provider(delegate_route_filter);
   delegate_register_noop_write_provider(delegate_noop_write);
   delegate_register_launch_plan_provider(delegate_launch_plan);
   delegate_register_review_evidence_provider(delegate_review_evidence);
   delegate_register_drift_provider(delegate_drift);
   delegate_register_permissions_provider(delegate_permissions);
   delegate_register_exit_classify_provider(delegate_exit_classify);
   otel_register_export_provider(server_otel_export);
   server_module_tools_adapters_configure();
   agent_tools_register_action_owner(policy_action_begin, policy_action_finish);
   ws_scope_register_ref_validator(workspace_validate);
   /* Same decision, same owner: webuser's runtime dir names a single path
    * component, and workspace owns what a reference may be. One registration
    * serves both seams so the rule cannot drift between them. */
   webuser_runtime_register_name_validator(workspace_validate);
   git_ops_register_classifier(git_classify);
   git_ops_register_ref_validator(git_validate_ref);
   gw_response_governance_register_provider(governance_evaluate);
   wfe_advance_register_decision_provider(workflows_advance_decide);
   skill_trigger_register_match_provider(skill_trigger_match);
   response_dedup_register_key_provider(response_key);
   server_error_kind_register_http_status_provider(runtime_web_http_status);
}

/* Called only by the existing authenticated erasure coordinator. */

char *server_module_translate_payload(uint32_t event_kind, uint32_t stage_id,
                                      const char *source_wire, const char *target_wire,
                                      const char *payload_json)
{
   if (!source_wire || !target_wire || !payload_json || !obs_bus_module_available(event_kind))
      return NULL;
   if (event_kind != AIMEE_TRANSLATION_EVENT_REQUEST &&
       event_kind != AIMEE_TRANSLATION_EVENT_RESPONSE)
      return NULL;
   cJSON *parsed = cJSON_Parse(payload_json);
   if (!parsed)
      return NULL;
   cJSON *req = cJSON_CreateObject();
   if (!req)
   {
      cJSON_Delete(parsed);
      return NULL;
   }
   cJSON_AddNumberToObject(req, "version", 1);
   cJSON_AddStringToObject(req, "source_wire", source_wire);
   cJSON_AddStringToObject(req, "target_wire", target_wire);
   cJSON_AddItemToObject(req, "payload", parsed);
   char *req_str = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!req_str)
      return NULL;
   uint8_t *resp_buf = malloc(131072);
   uint32_t resp_len = 0;
   char *out = NULL;
   if (resp_buf &&
       call_module(event_kind, stage_id, req_str, (uint32_t)strlen(req_str), resp_buf, 131071,
                   &resp_len) == 0 &&
       resp_len > 0)
   {
      resp_buf[resp_len] = '\0';
      cJSON *resp = cJSON_Parse((const char *)resp_buf);
      cJSON *pay = resp ? cJSON_GetObjectItemCaseSensitive(resp, "payload") : NULL;
      if (pay)
         out = cJSON_PrintUnformatted(pay);
      cJSON_Delete(resp);
   }
   free(resp_buf);
   free(req_str);
   return out;
}
