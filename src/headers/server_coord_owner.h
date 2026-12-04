/* server_coord_owner.h: the attested caller a coord job's tasks run for.
 *
 * Coord tasks run later, on the dispatcher's thread and possibly after a server
 * restart, so the launching request's context is gone by then. Without an owner
 * a task has no session to capture and every governed tool it calls is refused. */
#ifndef DEC_SERVER_COORD_OWNER_H
#define DEC_SERVER_COORD_OWNER_H 1

/* Record the current request's attested owner for job_id. Call after creating
 * the job and before adding its tasks, so no task can be claimed without it.
 * 0 when saved or when the request has no attested owner; -1 on a store error. */
int server_coord_owner_save(int job_id);

/* Install job_id's owner as this thread's request context (cleared first).
 * 1 bound, 0 the job has none, -1 the store did not answer or the row is bad. */
int server_coord_owner_bind(int job_id);

/* Clear what server_coord_owner_bind installed. */
void server_coord_owner_unbind(void);

#endif
