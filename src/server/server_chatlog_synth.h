#ifndef AIMEE_SERVER_CHATLOG_SYNTH_H
#define AIMEE_SERVER_CHATLOG_SYNTH_H

#include "cJSON.h"
#include <stddef.h>

/* Whole-session chatlog synthesis into long-term L3 memories (which in turn
 * trigger aims-memory's built-in typed-fact and ontology pipeline when
 * SYNTHESIS_ENDPOINT is configured).
 *
 * Design invariants:
 * - Zero chunking: every session is synthesized intact as one coherent
 *   conversation (human turns + final assistant replies; tool dumps, thinking
 *   traces, attachments, and harness wrappers are discarded).
 * - Concurrency = 1: a single idle background worker uses at most one slot on
 *   the configured SYNTHESIS_ENDPOINT (e.g. Qwen4 256k).
 * - Idle-only when queue is empty: never wakes a sleeping inference host when
 *   there is no work pending. */

void server_chatlog_synth_init(void);
void server_chatlog_synth_shutdown(void);

/* Record a completed human turn from live /v1/messages or /v1/chat/completions
 * traffic into $AIMEE_HOME/chatlogs/<session_id>.jsonl. Noise/harness turns
 * are silently ignored. Non-blocking best-effort. */
void server_chatlog_synth_record_turn(const char *session_id, const char *project,
                                      const char *user_text, const char *assistant_text);

/* HTTP handler for POST /v1/memory/synthesize-chatlog (status or enqueue). */
int server_chatlog_synth_handle_http(const char *body, char *resp, int cap);

/* Pure helpers exposed for unit tests. */
int server_chatlog_synth_is_noise(const char *text);
char *server_chatlog_synth_render_turns(const cJSON *turns, const char *project, size_t max_bytes,
                                        int *turns_kept_out);
cJSON *server_chatlog_synth_parse_output(const char *llm_content);

#endif
