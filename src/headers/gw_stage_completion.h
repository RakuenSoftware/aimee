/* Canonical completion-quality response intervention.
 *
 * Operates purely at Aimee's canonical IR gateway (covering OpenAI Chat,
 * OpenAI Responses, and Anthropic Messages) with zero TUI plugins or client
 * hooks. When a model attempts to finish with a text-only response while
 * transcript evidence proves the task is unfinished, Aimee appends an inert
 * call to a caller-declared shell tool so the TUI's own tool loop continues
 * automatically, and injects failure-specific `<aimee-completion-policy>`
 * instructions on the next turn. */
#ifndef DEC_GW_STAGE_COMPLETION_H
#define DEC_GW_STAGE_COMPLETION_H 1

#include <aimee/ir/aimee_ir.h>
#include <stddef.h>

/* Go response-composition module evaluator callback (registered by aimee-server).
 * Consumes a JSON CompletionRequest payload and returns a heap-allocated JSON
 * CompletionResponse string (caller frees), or NULL on transport error. */
typedef char *(*gw_completion_evaluator_fn)(const char *request_json, size_t request_len);

/* Register (or clear with NULL) the response-composition completion evaluator. */
void gw_completion_register_evaluator(gw_completion_evaluator_fn fn);

/* Optional independent completion judge callback (registered by aimee-server).
 * Invoked only on actionable turns after fast deterministic checks pass, and
 * at most once per user request.
 * Return:
 *   0  -> complete (allow the final response through)
 *   1  -> incomplete (fill gaps_out with concrete missing deliverables)
 *  <0  -> verifier unavailable (soft-allow) */
typedef int (*gw_completion_judge_fn)(const char *user_goal, const char *transcript_summary,
                                      const char *assistant_response, char *gaps_out,
                                      size_t gaps_sz, void *ud);

/* Register (or clear with NULL) the server-side independent completion judge. */
void gw_completion_set_judge(gw_completion_judge_fn fn, void *ud);

/* True when the request represents an active task/repair with a caller-owned
 * shell tool and remaining bounded completion budget (respecting both max
 * continuations and the no-progress circuit breaker). Streaming ingresses use
 * this to decide whether a response must be buffered before applying this stage. */
int gw_ir_response_completion_armed(const aimee_request_t *request);

/* Preserve original content (including thinking signatures) and append an inert
 * shell call when a final answer stops before completing the task (confirmed
 * deferred sibling defects, open todo items, unfixed failing build/test results,
 * leftover TODO/placeholder stubs in edits, skipped post-edit verification,
 * premature punt/plan prose, or independent judge gaps).
 * Returns 1 on intervention, 0 when inapplicable, -1 on allocation failure. */
int gw_ir_response_run_completion(aimee_response_t *response, const aimee_request_t *request);

/* Allocated provider instructions, or NULL when inapplicable. */
char *gw_ir_request_tool_system_prompt(const aimee_request_t *request, const char *base);
char *gw_ir_request_completion_system_prompt(const aimee_request_t *request, const char *base);

#define AIMEE_COMPLETION_CALL_PREFIX "call_aimee_completion_"
#endif
