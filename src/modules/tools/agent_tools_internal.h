/* posix/agent_tools_internal.h: helpers shared between the POSIX tool
 * implementations (agent_tools.c) and the tool dispatcher
 * (agent_tools_dispatch.c). Not a public API. */
#ifndef DEC_POSIX_AGENT_TOOLS_INTERNAL_H
#define DEC_POSIX_AGENT_TOOLS_INTERNAL_H 1

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "slop_detect.h"
#include <aimee/tools/agent_tools.h>

struct cJSON;
int agent_tools_classification(const char *name);
/* Takes ownership of admitted_arguments when non-NULL. */

char *agent_tools_dispatch_ir_owned(const char *name, int timeout_ms, int *is_error,
                                    struct cJSON *admitted_arguments);

/* Parse native exec outcome at its tool-owner entry boundary. Borrowed static
 * verdict/reason are returned only for a classified failure. */
/* Private per-dispatch classified outcome; owned alongside the effect slot so
 * a synchronous nested producer cannot overwrite the outer completion. */
typedef struct
{
   const char *verdict, *reason, *mode;
   int explicit_verdict;
} agent_tools_dispatch_outcome_t;
extern _Thread_local agent_tools_dispatch_outcome_t agent_tools_dispatch_outcome;
void td_outcome_reset(void);
void td_outcome_set(const char *verdict, const char *reason);
int agent_tools_effect_exec_failure(const char *result, const char **verdict, const char **reason);
void agent_tools_effect_reset(void);
int agent_tools_effect_admit(const char *name, struct cJSON **args, const char *cwd,
                             const char *sid, int classification);
char *agent_tools_effect_receipt(const char *verdict, char *result, int *is_error);
int agent_tools_effect_classification(const char *name, int (*classifier)(const char *, int *));
int agent_tools_effect_mcp_failure_is_timeout(const char *error);
void agent_tools_effect_propose(const char *name, struct cJSON *args, int classification);
int agent_tools_effect_validate_and_execute(const char *name, struct cJSON *args,
                                            int classification);
int agent_tools_effect_postcondition_pending(void);
int agent_tools_effect_result_claims_success(const char *result);
int agent_tools_effect_verify_file_postcondition(const char *name, struct cJSON *args,
                                                 const char *dispatch_cwd);
void agent_tools_effect_record_postcondition(int passed, const char *detail);
void agent_tools_effect_finish(const char *verdict, const char *reason);

static inline int agent_tools_cmd_refers_to_readonly_root(const char *cmd, const char *ro,
                                                          const char *rw)
{
   if (!cmd || !ro || !ro[0])
      return 0;

   size_t ro_len = strlen(ro);
   size_t rw_len = rw ? strlen(rw) : 0;
   for (const char *p = cmd; (p = strstr(p, ro)); p++)
   {
      int before_ok = (p == cmd) || p[-1] == '\'' || p[-1] == '"' || p[-1] == '=' || p[-1] == ':' ||
                      p[-1] == ',' || p[-1] == '(' || p[-1] == '[' || p[-1] == '{' ||
                      p[-1] == '<' || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '\n';
      int after_ok = p[ro_len] == '/' || p[ro_len] == '\'' || p[ro_len] == '"' ||
                     p[ro_len] == ':' || p[ro_len] == ',' || p[ro_len] == ')' || p[ro_len] == ']' ||
                     p[ro_len] == '}' || p[ro_len] == '>' || p[ro_len] == ' ' ||
                     p[ro_len] == '\t' || p[ro_len] == '\n' || p[ro_len] == '\0';
      int under_rw =
          rw_len && strncmp(p, rw, rw_len) == 0 && (p[rw_len] == '/' || p[rw_len] == '\0');
      if (before_ok && after_ok && !under_rw)
         return 1;
   }
   return 0;
}

/* Record a write to `path` in the current turn's file_snapshot, if any.
 * Returns the snapshot id on success, 0 if no snapshot is active. */
int64_t auto_snapshot_record(const char *path);

/* Append a markdown-formatted slop advisory to `result` and return the
 * combined string. Caller owns the returned buffer; `result` may be NULL.
 * When `slop` is empty, returns a copy of `result` unchanged. */
char *append_write_slop_advisory(const char *result, const slop_finding_t *slop, int nslop);

/* Resolve `path` against the current thread's run cwd: absolute paths pass
 * through, relative paths are prefixed with run_cmd_get_cwd() into `buf`.
 * Returns `path` or `buf`. Defined in agent_tools.c. */
const char *path_in_thread_cwd(const char *path, char *buf, size_t buf_len);

/* Execute argv via the active workspace provider (defined in agent_tools.c). */
int agent_tools_ws_exec(const char *const *argv, char **output, size_t max_bytes);

/* Read a bounded (<= 8 MiB) file via the active workspace provider for edit
 * tools. Returns NULL on success (setting *content_out and *len_out), or a
 * malloc'd error string on failure. Defined in agent_tools_dispatch.c. */
char *agent_tools_ws_read_editable(const char *actual_path, char **content_out, size_t *len_out);

/* Format a fail-open structural blast-radius advisory for `abs_path` into `out`.
 * Returns non-zero if an advisory was written. Defined in agent_tools_dispatch.c. */
int agent_tools_format_blast_radius_advisory(const char *abs_path, char *out, size_t out_cap);

/* Workflow/notes/background/diagnose dispatch handlers (agent_tools_workflow_handlers.c). */
char *td_create_note(struct cJSON *args, const char *name, const char *dispatch_cwd,
                     const char *dispatch_sid, int timeout_ms);
char *td_list_notes(struct cJSON *args, const char *name, const char *dispatch_cwd,
                    const char *dispatch_sid, int timeout_ms);
char *td_search_notes(struct cJSON *args, const char *name, const char *dispatch_cwd,
                      const char *dispatch_sid, int timeout_ms);
char *td_run_background_process(struct cJSON *args, const char *name, const char *dispatch_cwd,
                                const char *dispatch_sid, int timeout_ms);
char *td_get_background_output(struct cJSON *args, const char *name, const char *dispatch_cwd,
                               const char *dispatch_sid, int timeout_ms);
char *td_kill_background_process(struct cJSON *args, const char *name, const char *dispatch_cwd,
                                 const char *dispatch_sid, int timeout_ms);
char *td_list_background_processes(struct cJSON *args, const char *name, const char *dispatch_cwd,
                                   const char *dispatch_sid, int timeout_ms);
char *td_clarify_start(struct cJSON *args, const char *name, const char *dispatch_cwd,
                       const char *dispatch_sid, int timeout_ms);
char *td_clarify_answer(struct cJSON *args, const char *name, const char *dispatch_cwd,
                        const char *dispatch_sid, int timeout_ms);
char *td_diagnose_start(struct cJSON *args, const char *name, const char *dispatch_cwd,
                        const char *dispatch_sid, int timeout_ms);
char *td_diagnose_observe(struct cJSON *args, const char *name, const char *dispatch_cwd,
                          const char *dispatch_sid, int timeout_ms);
char *td_diagnose_evidence(struct cJSON *args, const char *name, const char *dispatch_cwd,
                           const char *dispatch_sid, int timeout_ms);
char *td_diagnose_status(struct cJSON *args, const char *name, const char *dispatch_cwd,
                         const char *dispatch_sid, int timeout_ms);

#endif /* DEC_POSIX_AGENT_TOOLS_INTERNAL_H */
