#ifndef AIMEE_SERVER_NATIVE_PRIMITIVE_H
#define AIMEE_SERVER_NATIVE_PRIMITIVE_H

#include "cJSON.h"
#include <string.h>

/* Return 1 when `text` is an ephemeral harness/control payload or goal-evaluator
 * verdict JSON that must never be ingested into memory or surfaced in recall
 * (e.g. Claude Code <task-notification>, <system-reminder>, Aimee's own
 * <memory_data>/<approved_procedures> envelopes, or {"verdict":...} JSON). */
static inline int server_memory_text_is_ephemeral(const char *text)
{
   if (!text || !text[0])
      return 0;
   if (strstr(text, "<memory_data") != NULL || strstr(text, "<approved_procedures") != NULL ||
       strstr(text, "<task-notification") != NULL || strstr(text, "<system-reminder") != NULL ||
       strstr(text, "<command-message") != NULL || strstr(text, "<local-command-stdout") != NULL ||
       strstr(text, "<user-prompt-submit-hook") != NULL ||
       strstr(text, "<untrusted_objective") != NULL || strstr(text, "<background-result") != NULL ||
       strstr(text, "<system-update") != NULL ||
       strstr(text, "You are a subagent spawned by another session.") != NULL)
      return 1;
   if (strstr(text, "{\"verdict\":") != NULL)
      return 1;
   if (strstr(text, "\"verdict\"") != NULL &&
       (strstr(text, "\"next_step\"") != NULL || strstr(text, "\"reason\"") != NULL))
      return 1;
   return 0;
}

/* Project authorized recall into unique source rows. Returns an owned array,
 * bounded to 32 records, or NULL when the view is incomplete or conflicting.
 * The caller retains recall; no storage or authorization is performed here. */
cJSON *server_native_primitive_rows(const cJSON *recall);

/* Extract native-primitive rows from a recall/search envelope: accepts either
 * an object containing `recall` ({identity, preferences, active_context,
 * open_commitments}) or a flat `records` / `facts` array whose entries carry
 * valid `version` + `content`. Returns NULL if malformed or conflicting. */
cJSON *server_native_primitive_rows_from_envelope(const cJSON *envelope);

/* Merge two validated row arrays (e.g. personal + general/peer KB) in order,
 * deduplicating identical (owner_id, record_id) pairs, rejecting conflicting
 * revisions or content, and capping the combined result at 32 entries.
 * `secondary_rows` may be NULL (graceful degrade to primary-only). */
cJSON *server_native_primitive_merge_rows(const cJSON *primary_rows, const cJSON *secondary_rows);

/* Filter a validated row array in place: unconditionally drops ephemeral
 * harness/verdict payloads (<task-notification>, <system-reminder>,
 * {"verdict":...}), and when `project` is non-empty excludes records explicitly
 * scoped or tagged for a different project (via `scope.project`,
 * `attributes.project`, or a leading `[project]` bracket tag in `key`/`content`)
 * as well as untagged `turn:*` episode rows whose project provenance is unknown.
 * General untagged non-turn user records and records matching `project`
 * (case-insensitive) are kept. */
void server_native_primitive_filter_project(cJSON *rows, const char *project);

/* Apply `server_native_primitive_filter_project` across a recall envelope
 * (`recall.{identity,preferences,active_context,open_commitments}` and/or flat
 * `records`/`facts` arrays) in place. */
void server_native_primitive_filter_recall_envelope(cJSON *envelope, const char *project);

/* Maximum token budget reserved at the front of a native memory bank for
 * active persona + role instructions. */
#define AIMEE_NATIVE_INSTRUCTIONS_MAX_TOKENS 4096

/* Compose and budget prioritized persona + optional role instructions for a
 * native memory bank, capped to min(limit_tokens, 4096) tokens (4 bytes/token,
 * UTF-8 boundary safe). Sets *tokens_used_out (when non-NULL) to the estimated
 * tokens consumed. Returns a heap-allocated string (caller frees), or NULL if
 * both inputs are empty or limit_tokens <= 0. */
char *server_native_primitive_budget_instructions(const char *persona_text, const char *role_text,
                                                  int limit_tokens, int *tokens_used_out);

/* Automatically ingest a completed user/chat turn into local memory (embedded
 * via the configured embedder, e.g. bekko-a25m; no LLM required). When
 * `project` is non-empty, prefixes `[<project>] ` so recall stays scoped to
 * that project. Returns 1 when stored, 0 when skipped (disabled, noise/short,
 * slash command, ephemeral harness/verdict payload, or duplicate in the recent
 * dedup ring). Non-fatal. */
int server_memory_ingest_turn_scoped(const char *source, const char *session_id,
                                     const char *project, const char *user_text,
                                     const char *assistant_text);
int server_memory_ingest_turn(const char *source, const char *session_id, const char *user_text,
                              const char *assistant_text);
void server_memory_ingest_set_enabled_override(int override_state);
void server_memory_ingest_reset_dedup_for_test(void);
void server_memory_ingest_set_retention_for_test(size_t max_retained, size_t prune_interval);

#endif
