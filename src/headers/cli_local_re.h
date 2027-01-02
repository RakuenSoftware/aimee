/* cli_local_re.h: run `aimee re <verb>` and MCP `re` locally on the thin client
 * against client-local files (same pattern as cli_local_index.h for code trees),
 * avoiding remote upload limits and round-trips. Falls back to the remote server
 * when `--remote` / `remote=true` is requested or no local RE binary is installed. */
#ifndef AIMEE_CLI_LOCAL_RE_H
#define AIMEE_CLI_LOCAL_RE_H 1

#include <stddef.h>

struct cJSON;

/* Locate the local reverse-engineering executable (AIMEE_RE_LOCAL_BIN, sibling
 * of the running `aimee` binary, or libexec/aimee-modules). Returns 1 on match
 * (writing path to out[cap]) or 0 when unavailable. */
int cli_local_re_find_binary(char *out, size_t cap);

/* Execute `aimee re <sub_argv...>` locally when a local RE binary is installed
 * and `--remote` was not requested. Returns exit code >= 0 when handled locally,
 * or -1 to fall through to remote /v1 dispatch. */
int cli_local_re_dispatch(int sub_argc, char **sub_argv, int json_output);

/* Execute an MCP `re` (or `call_tool` targeting `re`) call locally when a local
 * RE binary is installed and `remote: true` was not requested. Returns a newly
 * allocated MCP result object, or NULL to fall through to remote dispatch. */
struct cJSON *cli_local_re_mcp_call(const char *tool, const struct cJSON *args, const char *cwd);

#endif /* AIMEE_CLI_LOCAL_RE_H */
