#ifndef DEC_DB1_CHATLOG_TURNS_H
#define DEC_DB1_CHATLOG_TURNS_H 1

#include <stddef.h>

#define AIMEE_DB1_OP_CHATLOG_TURN_APPEND       66u
#define AIMEE_DB1_OP_CHATLOG_SESSION_PICK_IDLE 67u
#define AIMEE_DB1_OP_CHATLOG_SESSION_DELETE    68u

#ifdef __cplusplus
extern "C"
{
#endif

   /* Durable PostgreSQL chatlog turn storage (persists turns even when the
    * memory module is offline so synthesis can mine them after recovery). */
   int db1_chatlog_turn_append(const char *session_id, const char *project, const char *account,
                               const char *principal, const char *user_text,
                               const char *assistant_text);
   /* Pick the oldest session idle for at least idle_secs. Returns 0 found
    * (caller frees *turns_json_out), 1 none idle, -1 error/unavailable. */
   int db1_chatlog_session_pick_idle(int idle_secs, char *session_out, size_t session_cap,
                                     char **turns_json_out);
   int db1_chatlog_session_delete(const char *session_id);

#ifdef __cplusplus
}
#endif

#endif /* DEC_DB1_CHATLOG_TURNS_H */
