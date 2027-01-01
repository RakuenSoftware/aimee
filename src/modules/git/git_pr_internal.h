/* git_pr_internal.h: internal REST context and helpers shared between
 * git_pr_api.c and git_pr_failures.c. */
#ifndef AIMEE_GIT_PR_INTERNAL_H
#define AIMEE_GIT_PR_INTERNAL_H 1

#include "git_pr_api.h"

#include <stddef.h>

#define PR_TOKEN_MAX 4096
#define GH_ACCEPT    "Accept: application/vnd.github+json"

typedef struct
{
   char owner[128];
   char repo[128];
   char token[PR_TOKEN_MAX];
} gh_ctx_t;

void gh_wipe(void *p, size_t n);
int gh_host_is_github(const char *s, const char *e);
int gh_name_ok(const char *s, size_t n);
int gh_ctx_resolve_slug(const char *principal, const char *slug, gh_ctx_t *cx, char *err,
                        size_t errlen);
int gh_slug_from_repo_dir(const char *repo_dir, char *slug, size_t cap, char *err, size_t errlen);
void gh_ctx_done(gh_ctx_t *cx);
int gh_get(const gh_ctx_t *cx, const char *path, char **resp);
void gh_err(const char *resp, int status, const char *what, char *err, size_t errlen);
int gh_http_get_location(const char *url, const char *hdrs, char *location, size_t loc_cap,
                         char **body, int timeout_ms);
int gh_http_get_raw(const char *url, const char *hdrs, char **body, int timeout_ms);
int gh_query_param_ok(const char *s);

#endif /* AIMEE_GIT_PR_INTERNAL_H */
