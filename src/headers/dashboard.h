#ifndef DEC_DASHBOARD_H
#define DEC_DASHBOARD_H 1

#include "aimee_features.h"
#include <stddef.h>

#define CORS_ORIGIN_LEN  256
#define CORS_MAX_ORIGINS 32

/* Dashboard JSON API handlers (return malloc'd JSON strings, caller frees) */
char *api_delegations(void);
char *api_metrics(void);
char *api_vector_status(void);
char *api_traces(void);
char *api_memory_stats(void);
char *api_plans(void);
char *api_logs(void);
char *api_dashboard_reminders(void);
char *api_dashboard_recall(void);
char *api_dashboard_directives(void);
char *api_token_audit(void);
char *api_doctor(void);

#endif /* DEC_DASHBOARD_H */
