#ifndef AIMEE_SERVER_NATIVE_PRIMITIVE_H
#define AIMEE_SERVER_NATIVE_PRIMITIVE_H

#include "cJSON.h"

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

/* Automatically ingest a completed user/chat turn into local memory (embedded
 * via the configured embedder, e.g. bekko-a25m; no LLM required). Returns 1
 * when stored, 0 when skipped (disabled, noise/short, slash command, or
 * duplicate in the recent dedup ring). Non-fatal. */
int server_memory_ingest_turn(const char *source, const char *session_id, const char *user_text,
                              const char *assistant_text);
void server_memory_ingest_set_enabled_override(int override_state);
void server_memory_ingest_reset_dedup_for_test(void);

#endif
