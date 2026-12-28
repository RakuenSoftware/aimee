/* posix_agent_runtime_priv.h: private helpers shared between posix_agent_runtime.c
 * and posix_agent_runtime_helpers.c. */
#ifndef AIMEE_POSIX_AGENT_RUNTIME_PRIV_H
#define AIMEE_POSIX_AGENT_RUNTIME_PRIV_H 1

#include <aimee/delegates/delegate_driver.h>
#include <aimee/ir/aimee_ir.h>
#include "agent.h"
#include "cJSON.h"
#include <stddef.h>

void posix_delegate_response_release(aimee_response_t *response, char *text, char **arguments,
                                     int count);
void posix_delegate_capture_stop(agent_result_t *out, int *failed);
int posix_delegate_append_response(cJSON *messages, const aimee_response_t *response);
int posix_delegate_append_tool_result_source(cJSON *messages, const char *id, const char *text,
                                             int failed, const cJSON *source);
int posix_delegate_append_tool_result(cJSON *messages, const char *id, const char *text,
                                      int failed);
int posix_delegate_reject_final_native_calls(cJSON *messages, aimee_response_t *response);
void posix_finish_final_tool_violation(agent_result_t *out, const char *attempted_tool);
int posix_agent_allows_json_content_rescue(const agent_t *agent);
int posix_agent_should_inject_respond_tool(const agent_t *agent, const char *role);
int posix_agent_progress_tool_is_mutation(const char *name);
void posix_agent_progress_retrieval(const char *name, const char *arguments, char *target,
                                    size_t target_sz, int *range_start, int *range_end,
                                    int *has_range);
int posix_agent_bootstrap_repository_evidence(const aimee_request_t *catalog, cJSON *messages,
                                              int turn, int timeout_ms, char *last_tool_name,
                                              size_t last_tool_name_n, char *last_tool_result,
                                              size_t last_tool_result_n);
int posix_request_prompt_token_estimate(cJSON *messages, const char *system_prompt);
int posix_agent_effective_context_window(const agent_t *agent);
void posix_maybe_compact_before_request(const agent_t *agent, cJSON *messages,
                                        const char *system_prompt);
void posix_track_anthropic_payload_rewrite(const delegate_driver_t *driver, const agent_t *agent,
                                           cJSON *messages, const char *system_prompt);
int posix_anthropic_context_refresh_deferred(const delegate_driver_t *driver, const agent_t *agent,
                                             cJSON *messages, const char *sys);
int posix_build_owned_exec_context(const agent_t *agent, const agent_network_t *network,
                                   const char *role, const char *policy, int current_code_only,
                                   const char *task_evidence, aimee_message_t *out, char *error,
                                   size_t error_size);

int posix_agent_execute_with_tools_impl(const agent_t *agent, const agent_network_t *network,
                                        const char *role, const char *user_prompt, int max_tokens,
                                        double temperature, cJSON *initial_messages,
                                        cJSON **updated_messages, agent_result_t *out,
                                        const aimee_request_t *seed,
                                        aimee_response_t *canonical_out, int host_profile);

#endif /* AIMEE_POSIX_AGENT_RUNTIME_PRIV_H */
