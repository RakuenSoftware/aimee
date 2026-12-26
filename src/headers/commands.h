#ifndef DEC_COMMANDS_H
#define DEC_COMMANDS_H 1

#include <stdio.h>
#include "aimee.h"

/* Subcommand dispatch table entry. Handlers receive the app context only. */
typedef struct
{
   const char *name;
   const char *help;
   void (*handler)(app_ctx_t *ctx, int argc, char **argv);
} subcmd_t;

/* Look up and call a subcommand handler. Returns 0 on match, -1 if not found. */
int subcmd_dispatch(const subcmd_t *table, const char *name, app_ctx_t *ctx, int argc, char **argv);

/* Advisory session lifecycle hook; server-owned implementation. */
void ensure_mcp_json(const char *dir);
void ensure_client_integrations(void);

/* client_integrations.c */
void ensure_claude_code_trust(const char *dir);

/* Stack detection for aimee init */
typedef struct
{
   const char *name;
   const char *build_cmd;
   const char *test_cmd;
} stack_info_t;

#define MAX_DETECTED_STACKS 8

/* Probe dir for known technology stacks. Returns number of stacks found (0..MAX_DETECTED_STACKS).
 */
int detect_project_stacks(const char *dir, stack_info_t out[], int max_stacks);

/* Write .aimee-rules template for dir. Returns 0 on success, 1 if already exists, -1 on error. */
int write_aimee_rules_file(const char *dir, const stack_info_t *stacks, int count);

/* cli_workspace_serve.c: client-side detached-workspace runner serve loop. */
int cmd_workspace_serve(const char *workspace_id);

/* cmd_index.c */
void cmd_index(app_ctx_t *ctx, int argc, char **argv);

/* JSON accessors reused by MCP and dashboard surfaces. Caller owns
 * the returned cJSON object and must cJSON_Delete() it. */
struct cJSON;
struct cJSON *identity_charter_json(void);
struct cJSON *identity_local_operator_json(void);
struct cJSON *identity_working_profile_json(void);
/* Pure snapshot diff. Caller owns both inputs and the returned
 * report. See cmd_identity.c for the shape. */
struct cJSON *identity_diff_report(struct cJSON *snap_a, struct cJSON *snap_b,
                                   double flip_threshold);
/* Pure snapshot builder; caller owns the returned cJSON. */
struct cJSON *identity_snapshot_build(void);

/* cmd_hooks.c */
void cmd_hooks(app_ctx_t *ctx, int argc, char **argv);
/* Shared body of session-start. CLI uses stdin/stdout; server RPC reads the
 * hook payload off the wire and writes into an open_memstream so it can echo
 * the captured brief back to the thin client. */
void session_start_emit(app_ctx_t *ctx, const char *hook_input, FILE *out);
/* Workspace-independent brief for the remote thin-client SessionStart path
 * (session.brief_assemble). Side-effect-free: build_session_context only, none
 * of session_start_emit's worktree/state/reindex work. */
void session_brief_emit(FILE *out);

/* describe_read: read project description file. Caller owns returned string (or NULL). */
char *describe_read(const char *project_name);

/* Command table (defined in cmd_table.c) */
extern const command_t commands[];

/* Build aimee capabilities reference text. Caller owns the returned string. */
char *build_capabilities_text(void);

int cmd_profile_run(int argc, char **argv, int json_output);

#endif
