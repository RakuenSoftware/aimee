/* server_compute_priv.h: private helpers shared between server_compute.c and
 * server_compute_handlers.c. */
#ifndef AIMEE_SERVER_COMPUTE_PRIV_H
#define AIMEE_SERVER_COMPUTE_PRIV_H 1

#include "server_compute_impl.h"
#include "db1_client/agent_jobs.h"

void server_compute_bind_session_creds(cJSON *req);
int server_compute_delegate_dispatch(server_ctx_t *ctx, compute_ctx_t *cctx);
int delegate_input_admit(compute_ctx_t *cctx, int external_text);

void compute_signal_background_job_done(void);
int compute_wait_for_background_job(int job_id, int timeout_ms, db1_agent_job_t *out);

#endif /* AIMEE_SERVER_COMPUTE_PRIV_H */
