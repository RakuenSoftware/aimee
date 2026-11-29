/* cli_local_index.h: DB-free local per-repo code index against the current
 * working tree. Stored under ~/.cache/aimee/code-index/<repo-hash>.json so
 * agents query the exact checked-out/edited tree locally without hitting
 * remote server memory or network timeouts. */
#ifndef CLI_LOCAL_INDEX_H
#define CLI_LOCAL_INDEX_H

#include <stddef.h>

/* Handle `aimee index <subcmd> [args...]` locally against the current working
 * tree. Returns:
 *   >= 0 : command was handled locally; return value is the CLI exit code.
 *   -1   : caller should fall through to remote /v1 routing (e.g. `--remote`,
 *          `--scope all`, or a subcommand that requires server/MCP execution). */
int cli_local_index_dispatch(int sub_argc, char **sub_argv, int json_output);

/* Validate that `abs_root` is eligible for remote default-branch indexing;
 * prints a skip notice (unless `quiet` is non-zero) and returns -1 if not. */
int cli_local_index_check_remote_eligible(const char *abs_root, char *ref_out, size_t ref_cap,
                                          char *branch_out, size_t branch_cap, int quiet);

#endif /* CLI_LOCAL_INDEX_H */
