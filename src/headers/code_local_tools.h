/* code_local_tools.h: the code-intelligence tools answered from the local code
 * index of a checkout (code_local_index.h).
 *
 * An agent working in a checkout asks about the code there, so these tools run
 * where the checkout is, not on the server: find_symbol, and index's find_callers,
 * structure, span, blast_radius, preview, hybrid and investigate (also callable by
 * their own names). The server answers only what is about memory: scope=all,
 * another project, and the index graph analytics over default branches. */
#ifndef AIMEE_CODE_LOCAL_TOOLS_H
#define AIMEE_CODE_LOCAL_TOOLS_H 1

#include "cJSON.h"

/* Answer `tool` with `args` from the local index of the checkout containing
 * `cwd`. Returns an MCP tool result ({content:[{type:"text",text}], isError?})
 * the caller owns, or NULL when the call belongs to the server (scope=all,
 * another project, a command the local index does not serve, or no checkout). */
cJSON *code_local_tool_call(const char *tool, const cJSON *args, const char *cwd);

/* Run ast-grep locally against `path` (resolved relative to `cwd` when
 * relative, or `cwd` when NULL/empty) if a verified ast-grep binary is
 * installed on this machine and the target path exists locally. Returns 1 when
 * executed locally (caller frees *text_out), or 0 to let the caller fall back
 * to the server. */
int code_local_ast_grep_exec(const char *pattern, const char *lang, const char *path,
                             const char *cwd, char **text_out, int *is_error_out);

#endif /* AIMEE_CODE_LOCAL_TOOLS_H */
