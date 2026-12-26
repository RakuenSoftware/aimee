#ifndef AIMEE_SERVER_HTTP_ROUTES_MGMT_H
#define AIMEE_SERVER_HTTP_ROUTES_MGMT_H

#include "server_http_internal.h"

int rh_management_action(const route_req_t *rq, char *resp, int cap);
int rh_management_read_agents(const route_req_t *rq, char *resp, int cap);
int rh_management_read_config(const route_req_t *rq, char *resp, int cap);
int rh_management_challenge(const route_req_t *rq, char *resp, int cap);
int rh_management_action_challenge(const route_req_t *rq, char *resp, int cap);
int rh_management_read_challenge(const route_req_t *rq, char *resp, int cap);
int rh_management_read_config_challenge(const route_req_t *rq, char *resp, int cap);
int rh_management_health(const route_req_t *rq, char *resp, int cap);

#endif /* AIMEE_SERVER_HTTP_ROUTES_MGMT_H */
