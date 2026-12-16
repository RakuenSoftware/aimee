#ifndef AIMEE_SERVER_NATIVE_TOOLS_H
#define AIMEE_SERVER_NATIVE_TOOLS_H

#include "cJSON.h"
#include <stdint.h>

/* Default and hard-ceiling token budgets for the Native CLI Tool Bank (Slot 1
 * inside the 16,384-token total native envelope).
 *
 * The default "agent" profile condenses Aimee's CLI to 5 families / 14 verbs
 * (~275-450 tokens), so Slot 1 defaults to 512 tokens and gives ~1,024 tokens
 * back to the active conversation / runtime_read hop window. Callers requesting
 * broader profiles ("core" / "all" / explicit groups) may budget up to 2048. */
#define AIMEE_NATIVE_TOOLS_AGENT_DEFAULT_TOKENS 768
#define AIMEE_NATIVE_TOOLS_DEFAULT_TOKENS       1536
#define AIMEE_NATIVE_TOOLS_MAX_TOKENS           2048

/* Callback resolving the required capability bitmask for a CLI method (wired
 * to server_capability_for_method in aimee-server). */
typedef uint32_t (*server_native_tools_cap_fn)(const char *method);

/* Classify a CLI command's hybrid execution mode ("runtime_read" or
 * "passthrough") strictly from Aimee's capability policy. Returns
 * "runtime_read" only for side-effect-free read-only methods whose required
 * capabilities are a subset of CAPS_READ_ONLY; everything else returns
 * "passthrough". */
const char *server_native_tools_classify_execution(const char *method, const char *server_method,
                                                   server_native_tools_cap_fn cap_fn);

/* Build a deterministic EBNF/GBNF grammar string constraining `aimee_cli`
 * commands strictly to the projected `commands` array (for triggered/lazy
 * constrained decoding after `<tool_call>` / `<|tool_call>` in Radiance +
 * vLLM). Caller frees the returned string. Returns NULL on empty/invalid input. */
char *server_native_tools_grammar_ebnf(const cJSON *commands);

/* Project Aimee's CLI command catalogue (`cli_commands`, `cli_dispatch`, and
 * optional dynamic `registry_commands` from command_registry.h) into a compact,
 * SHA-256-digested, generation-stamped Native CLI Tool Bank bounded to
 * `limit_tokens <= 2048`.
 *
 * Request fields (all optional, req must be a JSON object):
 *   - profile: "agent" (default when tier/groups omitted), "core", or "all"
 *   - tier: "core" or "all" (legacy/explicit selector; implies profile=tier)
 *   - groups: string[] filter (implies full scan of those groups unless profile="agent")
 *   - limit_tokens: int in [1, 2048] (default 768 for "agent", 1536 otherwise)
 *   - include_passthrough: bool (default true)
 *   - include_grammar: bool (default true for "agent", false otherwise)
 *   - include_exemplars: bool (default true for "agent", false otherwise)
 *
 * Returns an owned cJSON response object on success (and sets *http_status_out
 * to 200), or NULL on error (setting *http_status_out to 400 on invalid
 * request, or 502 on conflicting/malformed source catalog).
 *
 * The caller retains ownership of all input cJSON trees. */
cJSON *server_native_tools_project(const cJSON *cli_commands, const cJSON *cli_dispatch,
                                   const cJSON *registry_commands, const cJSON *req,
                                   unsigned long generation, server_native_tools_cap_fn cap_fn,
                                   int *http_status_out);

#endif
