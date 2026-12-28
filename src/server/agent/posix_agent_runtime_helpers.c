/* posix_agent_runtime_helpers.c: context assembly, compaction, evidence bootstrap,
 * and public entrypoints split from posix_agent_runtime.c. */
#include <aimee/ir/session_event.h>
#include "posix_agent_runtime_priv.h"
#include "aimee.h"
#include "agent_exec.h"
#include "agent_protocol.h"
#include "agent_request_build.h"
#include "agent_runtime_messages.h"
#include "server_session_log.h"
#include "server_session_capture.h"
#include "request_context.h"
#include <aimee/tools/agent_tools.h>
#include <aimee/delegates/delegate_driver.h>
#include "tool_args_coerce.h"
#include "log.h"
#include "model_registry.h"
#include "payload_rewrite.h"
#include "session_compact.h"
#include "util.h"
#include "config.h"
#include "cJSON.h"
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void posix_delegate_response_release(aimee_response_t *response, char *text, char **arguments,
                                     int count)
{
   if (arguments)
   {
      for (int i = 0; i < count; i++)
         free(arguments[i]);
      free(arguments);
   }
   free(text);
   aimee_response_free(response);
}

void posix_delegate_capture_stop(agent_result_t *out, int *failed)
{
   *failed = 1;
   out->success = 0;
   snprintf(out->stop_reason, sizeof out->stop_reason, "capture_failed");
}

int posix_delegate_append_response(cJSON *messages, const aimee_response_t *response)
{
   aimee_message_t message = {.role = response->role ? response->role : "assistant",
                              .blocks = response->content,
                              .n_blocks = response->n_content};
   cJSON *item = aimee_ir_message_json(&message);
   if (!item || !cJSON_AddItemToArray(messages, item))
   {
      cJSON_Delete(item);
      return -1;
   }
   return 0;
}

int posix_delegate_append_tool_result_source(cJSON *messages, const char *id, const char *text,
                                             int failed, const cJSON *source)
{
   aimee_block_t block = {.type = AIMEE_BLK_TOOL_RESULT,
                          .tool_id = (char *)id,
                          .tool_is_error = failed,
                          .tool_source = (cJSON *)source,
                          .tool_result = cJSON_CreateString(text ? text : "")};
   aimee_message_t message = {.role = "tool", .blocks = &block, .n_blocks = 1};
   aimee_request_t request = {.messages = &message, .n_messages = 1};
   aimee_ir_classify_context(&request);
   cJSON *item = block.tool_result ? aimee_ir_message_json(&message) : NULL;
   cJSON_Delete(block.tool_result);
   if (!item || !cJSON_AddItemToArray(messages, item))
   {
      cJSON_Delete(item);
      return -1;
   }
   return 0;
}

int posix_delegate_append_tool_result(cJSON *messages, const char *id, const char *text, int failed)
{
   return posix_delegate_append_tool_result_source(messages, id, text, failed, NULL);
}

/* A provider may ignore a text-only request after its native ToolUse has
 * already entered canonical capture. Retain that exact response and close each
 * call with the existing failed-result protocol without ToolSource or execution.
 * Partial append/persistence failure is terminal; never retry invalid history. */
int posix_delegate_reject_final_native_calls(cJSON *messages, aimee_response_t *response)
{
   static const char refused[] =
       "error: tool was not executed because a text-only final response is required";
   if (posix_delegate_append_response(messages, response))
      return -1;
   int count = aimee_ir_response_tool_count(response);
   for (int i = 0; i < count; i++)
   {
      const aimee_block_t *call = aimee_ir_response_tool(response, i);
      if (!call || !call->tool_id ||
          posix_delegate_append_tool_result(messages, call->tool_id, refused, 1) ||
          aimee_ir_session_emit_tool_result(call->tool_id, refused, 1))
         return -1;
   }
   return 0;
}

void posix_finish_final_tool_violation(agent_result_t *out, const char *attempted_tool)
{
   agent_result_clear_response(out);
   out->success = 0;
   out->abstained = 1;
   snprintf(out->abstain_reason, sizeof(out->abstain_reason),
            "final response synthesized after disabled tool call");
   snprintf(out->error, sizeof(out->error), "model attempted %s on the forced final response turn",
            attempted_tool && attempted_tool[0] ? attempted_tool : "a tool call");
}

int posix_agent_allows_json_content_rescue(const agent_t *agent)
{
   if (!agent)
      return 0;
   if (strcmp(agent->provider, "llama_native") == 0 || strcmp(agent->provider, "ollama") == 0 ||
       strcmp(agent->provider, "llama-eval") == 0)
      return 1;
   if (strstr(agent->name, "llama") || strstr(agent->model, ".gguf") ||
       strstr(agent->model, "Mistral") || strstr(agent->model, "mistral") ||
       strstr(agent->model, "Ministral") || strstr(agent->model, "ministral") ||
       strstr(agent->model, "Devstral") || strstr(agent->model, "devstral"))
      return 1;
   return 0;
}

int posix_agent_should_inject_respond_tool(const agent_t *agent, const char *role)
{
   if (!agent || !role || !role[0])
      return 0;
   if (agent->ablation.configured && !agent->ablation.respond_tool)
      return 0;
   if (!agent->tools_enabled || !agent->inject_respond_tool)
      return 0;
   if (is_chatgpt_provider(agent) || is_anthropic_provider(agent))
      return 0;
   return 1;
}

int posix_agent_progress_tool_is_mutation(const char *name)
{
   if (!name)
      return 0;
   return strcmp(name, "write_file") == 0 || strcmp(name, "edit_file") == 0 ||
          strcmp(name, "edit_symbol") == 0 || strcmp(name, "apply_patch") == 0;
}

/* Convert a tool call into the stable identity consumed by the dependency-free
 * liveness state machine. read_file receives range-aware treatment; other
 * retrievals use their canonical argument JSON, which still catches a call
 * revisited after unrelated work. */
void posix_agent_progress_retrieval(const char *name, const char *arguments, char *target,
                                    size_t target_sz, int *range_start, int *range_end,
                                    int *has_range)
{
   if (target && target_sz)
      target[0] = '\0';
   if (range_start)
      *range_start = 0;
   if (range_end)
      *range_end = 0;
   if (has_range)
      *has_range = 0;
   if (!name || !arguments || !target || target_sz == 0)
      return;

   if (strcmp(name, "read_file") == 0)
   {
      cJSON *root = cJSON_Parse(arguments);
      if (root)
      {
         cJSON *path = cJSON_GetObjectItemCaseSensitive(root, "path");
         cJSON *offset = cJSON_GetObjectItemCaseSensitive(root, "offset");
         cJSON *limit = cJSON_GetObjectItemCaseSensitive(root, "limit");
         if (cJSON_IsString(path) && path->valuestring)
            snprintf(target, target_sz, "%s", path->valuestring);
         if (cJSON_IsNumber(offset) && cJSON_IsNumber(limit) && limit->valuedouble > 0)
         {
            long long start = offset->valuedouble < 0 ? 0 : (long long)offset->valuedouble;
            long long end = start + (long long)limit->valuedouble - 1;
            if (start > INT_MAX)
               start = INT_MAX;
            if (end > INT_MAX)
               end = INT_MAX;
            if (range_start)
               *range_start = (int)start;
            if (range_end)
               *range_end = (int)end;
            if (has_range)
               *has_range = 1;
         }
         cJSON_Delete(root);
      }
   }
   if (!target[0])
      snprintf(target, target_sz, "%.255s", arguments);
}

int posix_agent_bootstrap_repository_evidence(const aimee_request_t *catalog, cJSON *messages,
                                              int turn, int timeout_ms, char *last_tool_name,
                                              size_t last_tool_name_n, char *last_tool_result,
                                              size_t last_tool_result_n)
{
   static const char *const name = "list_files";
   /* Never let a synthetic evidence call fall back to the server process CWD.
    * Delegate execution installs its effective worktree in thread-local command
    * context; a direct roundtable without a checkout must remain ungrounded. */
   const char *worktree = run_cmd_get_cwd();
   if (!worktree || !worktree[0] || !aimee_path_is_absolute(worktree))
      return 0;
   const aimee_tool_t *admitted = aimee_ir_find_function(catalog, NULL, name);
   if (!admitted)
      return 0;
   cJSON *arg_obj = cJSON_CreateObject();
   if (!arg_obj)
      return 0;
   cJSON_AddStringToObject(arg_obj, "path", worktree);
   cJSON *canonical = tool_args_canonicalize(admitted->schema, arg_obj);
   char *args = canonical ? cJSON_PrintUnformatted(canonical) : NULL;
   cJSON_Delete(arg_obj);
   if (!args)
   {
      cJSON_Delete(canonical);
      return 0;
   }
   char reason[256] = {0}, effect[32], attempt[64];
   aimee_tool_metadata_t metadata;
   snprintf(attempt, sizeof attempt, "bootstrap-repository:%d", turn);
   if (tool_validate_ir(admitted, args, reason, sizeof reason) != 0 ||
       directive_check_tool(name, args, reason, sizeof reason) != 0 ||
       tool_policy_metadata(name, &metadata, effect, sizeof effect, reason, sizeof reason) != 0 ||
       policy_check_tool_metadata_attempt(name, &metadata, effect, args, attempt, reason,
                                          sizeof reason) != 0)
   {
      aimee_log(LOG_WARN, "agent.evidence", "repository evidence admission refused: %s", reason);
      free(args);
      cJSON_Delete(canonical);
      return 0;
   }
   int is_error = 1;
   char *result = dispatch_tool_call_ir_ctx_status(admitted, canonical, timeout_ms, &is_error);
   agent_trace_log(0, turn, "tool_call", NULL, name, args, result, NULL);
   if (last_tool_name && last_tool_name_n)
      snprintf(last_tool_name, last_tool_name_n, "%s", name);
   if (last_tool_result && last_tool_result_n)
      snprintf(last_tool_result, last_tool_result_n, "%.500s", result ? result : "");
   int usable = !is_error;
   if (usable)
      agent_session_append_repository_evidence(messages, name, args, result);
   free(result);
   free(args);
   cJSON_Delete(canonical);
   return usable;
}

int posix_request_prompt_token_estimate(cJSON *messages, const char *system_prompt)
{
   int tokens = session_compact_estimate_tokens(messages);
   if (system_prompt && system_prompt[0])
      tokens += (int)(strlen(system_prompt) / 4) + 1;
   return tokens;
}

int posix_agent_effective_context_window(const agent_t *agent)
{
   if (!agent)
      return 0;
   if (agent->middleware.context_window > 0)
      return agent->middleware.context_window;
   return model_context_window(agent->model);
}

static int agent_effective_auto_compact_pct(const agent_t *agent)
{
   if (!agent)
      return 0;
   if (agent->middleware.auto_compact_pct < 0)
      return 0;
   if (agent->middleware.auto_compact_pct > 0)
      return agent->middleware.auto_compact_pct;
   return SESSION_COMPACT_DEFAULT_COMPACT_PCT;
}

void posix_maybe_compact_before_request(const agent_t *agent, cJSON *messages,
                                        const char *system_prompt)
{
   int context_window = posix_agent_effective_context_window(agent);
   int compact_pct = agent_effective_auto_compact_pct(agent);
   if (!messages || context_window <= 0 || compact_pct <= 0)
      return;

   session_compact_config_t scfg;
   memset(&scfg, 0, sizeof(scfg));
   scfg.compact_pct = compact_pct;
   /* session_compact stays a pure function of its inputs, so the derivation choice
    * is resolved here rather than read from global config inside the compactor. */
   scfg.from_record = config_compact_from_record();

   int estimated_tokens = posix_request_prompt_token_estimate(messages, system_prompt);
   if (session_compact_pressure(estimated_tokens, 0, context_window, &scfg) !=
       SESSION_PRESSURE_COMPACT)
      return;

   session_compact_result_t sc_result;
   if (session_compact(messages, &scfg, &sc_result) == 0 && sc_result.compacted)
      aimee_log(LOG_INFO, "agent",
                "session compacted before request: %d→%d messages (%d removed, %d repairs)",
                sc_result.messages_before, sc_result.messages_after, sc_result.messages_removed,
                sc_result.repairs);
}

void posix_track_anthropic_payload_rewrite(const delegate_driver_t *driver, const agent_t *agent,
                                           cJSON *messages, const char *system_prompt)
{
   driver_caps_t caps;
   delegate_get_caps(driver, agent, &caps);
   payload_rewrite_track_request(system_prompt, NULL,
                                 posix_request_prompt_token_estimate(messages, system_prompt),
                                 caps.context_limit);
}

/* Returns 1 if payload_rewrite policy says to skip the context rebuild. */
int posix_anthropic_context_refresh_deferred(const delegate_driver_t *driver, const agent_t *agent,
                                             cJSON *messages, const char *sys)
{
   const char *sid = session_id();
   char hash[17];
   payload_rewrite_prefix_hash(sys, NULL, hash, sizeof(hash));
   driver_caps_t caps;
   delegate_get_caps(driver, agent, &caps);
   payload_rewrite_decision_t dec;
   return payload_rewrite_should_defer(sid ? sid : "", hash,
                                       posix_request_prompt_token_estimate(messages, sys),
                                       caps.context_limit, &dec) == 0 &&
          dec.defer;
}

static const char *default_exec_instructions =
    "# Instructions\n"
    "- IMPORTANT: Always call tools to act. Never write shell commands as plain text.\n"
    "- Use the bash tool to run commands, including SSH to remote hosts.\n"
    "- For code discovery, use find_symbol, code_search, or aimee index commands before shell "
    "search. If a shell search is blocked by policy, follow the policy guidance and continue.\n"
    "- If find_symbol returns no results for a named artifact, always run rg in the exact "
    "worktree before reporting a symbol, file, or API as missing.\n"
    "- Aimee index, code_search, find_symbol, and search_memory are authoritative for discovery "
    "and prior context. Current source is authoritative for file contents: source packets, "
    "explicitly preloaded files, and read_file results from this delegate worktree override "
    "indexed snippets when they differ.\n"
    "- Use read_file to read, edit_file to change part of an existing file "
    "(old_string/new_string — you need not reproduce the whole file), and write_file to "
    "create a file or overwrite it wholesale.\n"
    "- Use list_files to explore directories.\n"
    "- When you have completed the task, respond with a final summary.\n"
    "- If you encounter an error, try to diagnose and fix it.\n"
    "- Do not ask for confirmation. Execute the task directly.\n";

int posix_build_owned_exec_context(const agent_t *agent, const agent_network_t *network,
                                   const char *role, const char *policy, int current_code_only,
                                   const char *task_evidence, aimee_message_t *out, char *error,
                                   size_t error_size)
{
   if (agent_build_exec_context_ir_checked(agent, network, role, policy, current_code_only, out,
                                           error, error_size) ||
       agent_exec_context_append_text(out, task_evidence, AIMEE_CTX_ORIGIN_MEMORY,
                                      AIMEE_CTX_AUTH_EVIDENCE))
      goto fail;
   if (!out->n_blocks)
   {
      const char *fallback =
          current_code_only
              ? "# Instructions\n"
                "- Use only current-checkout evidence: read_file, list_files, grep, git tools, "
                "and shell commands against this workspace.\n"
                "- Do not use Aimee memory, docs, index, search, notes, learning, or remote MCP "
                "tools.\n"
                "- When you have completed the task, respond with a final summary.\n"
              : default_exec_instructions;
      if (agent_exec_context_append_text(out, fallback, AIMEE_CTX_ORIGIN_PLATFORM,
                                         AIMEE_CTX_AUTH_POLICY))
         goto fail;
   }
   return 0;
fail:
   aimee_message_free(out);
   if (error && error_size && !error[0])
      snprintf(error, error_size, "cannot retain canonical host context");
   return -1;
}

static int agent_execute_with_tools_internal(const agent_t *agent, const agent_network_t *network,
                                             const char *role, const char *user_prompt,
                                             int max_tokens, double temperature,
                                             cJSON *initial_messages, cJSON **updated_messages,
                                             agent_result_t *out, const aimee_request_t *seed,
                                             aimee_response_t *canonical_out, int host_profile)
{
   const request_context_t *previous_context = request_context_get();
   int previous_script_origin = previous_context ? previous_context->operator_script_origin : 0;
   int previous = request_context_set_model_execution(1);
   aimee_response_t final = {0};
   int rc;
   agent_module_loop_scope_v1 module_loop_scope;
   int module_loop_prior_cancel;
   pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &module_loop_prior_cancel);
   agent_tools_module_loop_enter_v1(&module_loop_scope);
   pthread_cleanup_push(agent_tools_module_loop_leave_v1, &module_loop_scope);
   pthread_setcancelstate(module_loop_prior_cancel, NULL);
   rc = posix_agent_execute_with_tools_impl(agent, network, role, user_prompt, max_tokens,
                                            temperature, initial_messages, updated_messages, out,
                                            seed, &final, host_profile);
   pthread_cleanup_pop(1);
   if (!rc && out->success)
   {
      /* Native/nested owners may already retain their original response. */
      if (final.role || final.n_content || final.error_message)
      {
         aimee_response_free(&out->canonical_response);
         out->canonical_response = final;
         final = (aimee_response_t){0};
      }
      if (canonical_out && aimee_ir_response_clone(&out->canonical_response, canonical_out))
      {
         out->success = 0;
         snprintf(out->error, sizeof out->error, "cannot retain owned canonical execution output");
         aimee_ir_session_fail_capture();
         rc = AGENT_RC_CAPTURE_FAILED;
      }
   }
   aimee_response_free(&final);
   if (previous >= 0)
   {
      (void)request_context_set_model_execution(previous);
      (void)request_context_set_operator_script_origin(previous_script_origin);
   }
   return rc;
}

static int agent_execute_owned_request_with_tools(const agent_t *agent,
                                                  const agent_network_t *network, const char *role,
                                                  const aimee_request_t *request,
                                                  aimee_response_t *response, agent_result_t *out,
                                                  int host_profile);

int agent_execute_with_tools_for_role(const agent_t *agent, const agent_network_t *network,
                                      const char *role, const aimee_request_t *request,
                                      agent_result_t *out)
{
   aimee_response_t response = {0};
   int rc =
       agent_execute_owned_request_with_tools(agent, network, role, request, &response, out, 1);
   aimee_response_free(&response);
   return rc;
}

int agent_execute_session_with_tools(const agent_t *agent, const agent_network_t *network,
                                     const aimee_request_t *request, cJSON *initial_messages,
                                     cJSON **updated_messages, agent_result_t *out)
{
   if (updated_messages)
      *updated_messages = NULL;
   if (!agent || !out || !agent_request_with_tools_supported(request) || request->n_messages != 1 ||
       strcmp(request->messages[0].role, "user"))
      return AGENT_RC_CONTEXT_REFUSED;
   cJSON *messages = aimee_ir_history_clone(initial_messages);
   cJSON *input = aimee_ir_message_json(&request->messages[0]);
   if (!messages || !input || !cJSON_AddItemToArray(messages, input))
   {
      cJSON_Delete(input);
      cJSON_Delete(messages);
      return AGENT_RC_CONTEXT_REFUSED;
   }
   /* Routing gets a visible view; execution retains the full canonical request. */
   char query[4096];
   aimee_ir_last_user_text(request, query, sizeof query);
   aimee_response_t response = {0};
   int rc = agent_execute_with_tools_internal(
       agent, network, NULL, query[0] ? query : "Continue the admitted conversation.",
       request->has_max_tokens ? request->max_tokens : AGENT_DEFAULT_MAX_TOKENS,
       request->has_temperature ? request->temperature : 0.3, messages, updated_messages, out,
       request, &response, 1);
   aimee_response_free(&response);
   cJSON_Delete(messages);
   return rc;
}

static int agent_execute_owned_request_with_tools(const agent_t *agent,
                                                  const agent_network_t *network, const char *role,
                                                  const aimee_request_t *request,
                                                  aimee_response_t *response, agent_result_t *out,
                                                  int host_profile)
{
   if (!agent || !request || !response || !out)
      return -1;
   *response = (aimee_response_t){0};
   memset(out, 0, sizeof *out);
   /* Runs own the server catalog; unsupported client policy is explicit. */
   if (!agent_request_with_tools_supported(request) ||
       (!host_profile && !agent_request_controls_supported(agent, request)))
   {
      snprintf(out->error, sizeof out->error,
               "run request contains unsupported execution controls");
      return AGENT_RC_CONTEXT_REFUSED;
   }
   cJSON *messages = cJSON_CreateArray(), *updated = NULL;
   if (!messages)
      return -1;
   for (int i = 0; i < request->n_messages; i++)
   {
      cJSON *message = aimee_ir_message_json(&request->messages[i]);
      if (!message || !cJSON_AddItemToArray(messages, message))
      {
         cJSON_Delete(message);
         cJSON_Delete(messages);
         return -1;
      }
   }
   char query[4096];
   aimee_ir_last_user_text(request, query, sizeof query);
   int rc = agent_execute_with_tools_internal(
       agent, network, role, query[0] ? query : "Continue the admitted conversation.",
       request->has_max_tokens ? request->max_tokens : 0,
       request->has_temperature ? request->temperature : 0.3, messages, &updated, out, request,
       response, host_profile);
   if (!rc && (!updated || server_session_log_history_save(updated)))
   {
      out->success = 0;
      snprintf(out->error, sizeof out->error, "canonical run checkpoint failed");
      rc = AGENT_RC_CAPTURE_FAILED;
   }
   if (rc)
      aimee_response_free(response);
   cJSON_Delete(updated);
   cJSON_Delete(messages);
   return rc;
}

int agent_execute_request_with_tools(const agent_t *agent, const agent_network_t *network,
                                     const char *role, const aimee_request_t *request,
                                     aimee_response_t *response, agent_result_t *out)
{
   return agent_execute_owned_request_with_tools(agent, network, role, request, response, out, 0);
}
