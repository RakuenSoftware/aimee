/* cli_attention_guard.h: P3 attention-weighted destructive guard (§D/§E).
 *
 * A PreToolUse hook (`aimee attention-guard`) that keeps a compact per-session
 * attention log — which files the session has read/edited, decayed by recency —
 * and HARD-BLOCKS a destructive operation (rm -rf, truncate, shred, `: > file`, …)
 * on a file the session has paid real attention to. It also enforces the
 * opt-in raw-scan cap (`ingress_max_raw_scans`), external agent-memory guard
 * (`require_aimee_memory`), and discovery gate (`attn_discovery_gate`).
 */
#ifndef DEC_CLI_ATTENTION_GUARD_H
#define DEC_CLI_ATTENTION_GUARD_H 1

#include <stddef.h>
typedef struct cJSON cJSON;

const char *attn_tool_cwd(const char *cwd, const cJSON *input);

/* Op class for a tool call. */
typedef enum
{
   ATTN_OP_READ = 0,    /* read / non-destructive — accrue attention only */
   ATTN_OP_SOFT = 1,    /* edit/write/overwrite/rm (non-recursive) */
   ATTN_OP_HARD = 2,    /* rm -rf, truncate, shred, dd, mkfs, `: > f` — blockable */
   ATTN_OP_RAW_SCAN = 3 /* recursive raw grep/read; nudge toward Aimee tools */
} attn_op_t;

/* One recorded action against a path. */
typedef struct
{
   const char *path;
   int weight; /* kind weight: edit=8, read=2, … */
   long ts;    /* unix seconds */
} attn_record_t;

/* Recency-decayed attention score for `path`: sum of weight * 2^(-age_hours)
 * over records matching `path`. Pure. */
double attn_score(const attn_record_t *recs, int n, const char *path, long now_ts);

/* The attention threshold at/above which a path counts as "high attention"
 * (one edit, or two reads, within the hour). */
#define ATTN_HIGH_THRESHOLD 2.0

/* Classify a tool call. `bash_cmd` is the command string for the Bash tool (may
 * be NULL for non-Bash tools). Pure. */
attn_op_t attn_classify(const char *tool_name, const char *bash_cmd);

/* True when the tool call is a raw recursive exploration attempt that should use
 * Aimee's indexed tools first. Pure. */
int attn_is_raw_scan(const char *tool_name, const char *bash_cmd);

/* The attention weight to record for a tool call of the given class. Pure. */
int attn_weight_for(attn_op_t op);

/* Positive filesystem evidence for a hook forwarded to a remote server. */
int attn_tool_in_non_git_workspace(const char *cwd, const char *tool, const cJSON *input);

/* External-memory decision (pure, testable). Returns 1 to BLOCK a tool call
 * that would WRITE an external file-based agent-memory store
 * (~/.claude/projects/<slug>/memory/...): a mutating file tool whose target
 * resolves into the store, or a Bash command that names the store with write
 * intent (redirect, in-place editor, file tool, or interpreter). Reads are
 * never blocked. Durable memories belong in aimee's memory system
 * (`aimee memory store`). Enforced by handle_attention_guard unless aimee.yaml
 * sets `require_aimee_memory: false` (default ON; no env-var bypass). */
int attn_external_memory_blocked(attn_op_t op, const char *tool_name, const char *file_path,
                                 const char *bash_cmd, const char *cwd);

/* Enforce the generated client's effective Aimee discovery transport before its
 * first ordinary tool call. The integration stamps AIMEE_HOOK_TRANSPORT=cli or
 * =mcp into the hook command only when it has successfully registered that
 * surface; an unstamped/legacy hook is left unchanged. A successful discovery
 * attempt is remembered per host session. Returns 2 to deny and fills `reason`,
 * otherwise 0. */
int attn_discovery_gate(const char *tool_name, const char *command, const char *session_id,
                        char *reason, size_t reason_len);

/* `aimee attention-guard` PreToolUse-hook entry. Reads the host hook JSON from
 * stdin, updates the per-session attention log, and returns the hook exit code
 * (2 = block, 0 = allow). */
int handle_attention_guard(void);

#endif /* DEC_CLI_ATTENTION_GUARD_H */
