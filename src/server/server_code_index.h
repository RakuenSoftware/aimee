#ifndef AIMEE_SERVER_CODE_INDEX_H
#define AIMEE_SERVER_CODE_INDEX_H
void server_code_index_start(void);
void server_code_index_stop(void);
/* Scan the workspace now rather than at the next minute, as after a clone. */
void server_code_index_wake(void);
#endif
