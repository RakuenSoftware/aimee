/* git_pr_api_stub.c: no-op stub of the in-process GitHub REST open-PR for tests
 * that link git_ops.o (whose "pr" op calls git_pr_create_via_api) but exercise
 * only op routing, not real PR creation — so they need not pull in the HTTP
 * client / TLS stack. The real object (server/git_pr_api.o) is linked by binaries
 * that need real behaviour and must NOT also link this TU. */
#include "modules/git/git_pr_api.h"
#include "tests/support/git_pr_api_stub.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* The no-checkout variant mcp_git_pr.c's create action calls after resolving the
 * slug through the workspace runner. Refuses like the wrapper below: these
 * binaries assert on routing and validation, never on a created PR. */
int git_pr_create_via_api_slug(const char *principal, const char *slug, const char *head,
                               const char *base, const char *title, const char *body, int draft,
                               char *out, size_t out_cap, char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)head;
   (void)base;
   (void)title;
   (void)body;
   (void)draft;
   if (out && out_cap)
      out[0] = '\0';
   if (err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return -1;
}

/* The edit action's PATCH and the list action's read. Same contract as the rest:
 * these binaries assert on routing and validation, never on a real forge call. */
int git_pr_edit_via_api_slug(const char *principal, const char *slug, int number, const char *title,
                             const char *body, const char *base, char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)number;
   (void)title;
   (void)body;
   (void)base;
   if (err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return -1;
}

/* The update_branch action's forge call. Refuses like the ops above: these
 * binaries assert on routing and validation, never on a real branch update. */
int git_pr_update_branch_via_api_slug(const char *principal, const char *slug, int number,
                                      const char *expected_head_sha, char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)number;
   (void)expected_head_sha;
   if (err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return -1;
}

int git_pr_merge_via_api_slug_ex(const char *principal, const char *slug, int number,
                                 const char *merge_method, const char *expected_head_sha,
                                 char *out_sha, size_t out_sha_cap, char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)number;
   (void)merge_method;
   (void)expected_head_sha;
   if (out_sha && out_sha_cap)
      out_sha[0] = '\0';
   if (err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return -1;
}

/* The merge action's CI gate. Only the forge READ is stubbed: the ruling it feeds
 * (git_pr_ci_permits_merge) is pure and is linked for real from git_pr_ci_grade.o,
 * so these binaries assert against the real merge policy rather than a convenient
 * one. A test names the verdict the forge would have returned and the gate then
 * decides for itself.
 *
 * ERROR by default -- the honest verdict for "never asked the forge" -- so a gate
 * that must fail closed proves it without any setup. */
static git_pr_ci_t stub_ci_verdict = GIT_PR_CI_ERROR;

void git_pr_api_stub_set_ci(git_pr_ci_t verdict)
{
   stub_ci_verdict = verdict;
}

int git_pr_failures_via_api(const char *principal, const char *repo_dir, int number, int max,
                            int include_logs, size_t log_tail_bytes, git_pr_failure_t *rows,
                            int *count, char *err, size_t errlen)
{
   (void)principal;
   (void)repo_dir;
   (void)number;
   (void)max;
   (void)include_logs;
   (void)log_tail_bytes;
   (void)rows;
   if (count)
      *count = 0;
   if (err && errlen)
      err[0] = '\0';
   return -1;
}

git_pr_ci_t git_pr_ci_via_api_slug(const char *principal, const char *slug, int number, char *err,
                                   size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)number;
   /* Mirrors the real one: err is cleared up front and only carries a reason when
    * the read itself failed, so a PENDING verdict does not arrive with a spurious
    * detail string attached to it. */
   if (err && errlen)
      err[0] = '\0';
   if (stub_ci_verdict == GIT_PR_CI_ERROR && err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return stub_ci_verdict;
}

int git_pr_checks_via_api_slug(const char *principal, const char *slug, int number, int max,
                               git_pr_check_t *out, int *count, char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)number;
   (void)max;
   (void)out;
   if (count)
      *count = 0;
   if (err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return -1;
}

int git_pr_failures_via_api_slug(const char *principal, const char *slug, int number, int max,
                                 int logs_for, long tail_bytes, git_pr_failure_t *out, int *count,
                                 char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)number;
   (void)max;
   (void)logs_for;
   (void)tail_bytes;
   (void)out;
   if (count)
      *count = 0;
   if (err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return -1;
}

void git_pr_failures_free(git_pr_failure_t *rows, int count)
{
   (void)rows;
   (void)count;
}

int git_pr_job_logs_via_api_slug(const char *principal, const char *slug, long long job_id,
                                 long tail_bytes, char **out_log, char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)job_id;
   (void)tail_bytes;
   if (out_log)
      *out_log = NULL;
   if (err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return -1;
}

int git_actions_parse_url(const char *url, char *slug, size_t slug_cap, long long *run_id_out,
                          long long *job_id_out)
{
   (void)url;
   if (slug && slug_cap)
      slug[0] = '\0';
   if (run_id_out)
      *run_id_out = 0;
   if (job_id_out)
      *job_id_out = 0;
   return -1;
}

int git_actions_list_runs_via_api_slug(const char *principal, const char *slug,
                                       const char *workflow, const char *branch, const char *event,
                                       const char *status_filter, int limit, char **out_text,
                                       char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)workflow;
   (void)branch;
   (void)event;
   (void)status_filter;
   (void)limit;
   if (out_text)
      *out_text = NULL;
   if (err && errlen)
      snprintf(err, errlen, "actions api unavailable (stub)");
   return -1;
}

int git_actions_list_jobs_via_api_slug(const char *principal, const char *slug, long long run_id,
                                       char **out_text, char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)run_id;
   if (out_text)
      *out_text = NULL;
   if (err && errlen)
      snprintf(err, errlen, "actions api unavailable (stub)");
   return -1;
}

int git_actions_rerun_via_api_slug(const char *principal, const char *slug, long long run_id,
                                   int failed_only, char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)run_id;
   (void)failed_only;
   if (err && errlen)
      snprintf(err, errlen, "actions api unavailable (stub)");
   return -1;
}

int git_actions_dispatch_via_api_slug(const char *principal, const char *slug, const char *workflow,
                                      const char *ref, const char *inputs_json, char *err,
                                      size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)workflow;
   (void)ref;
   (void)inputs_json;
   if (err && errlen)
      snprintf(err, errlen, "actions api unavailable (stub)");
   return -1;
}

int git_pr_list_open_via_api_slug(const char *principal, const char *slug, int limit,
                                  git_pr_list_item_t *out, int *count, char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)limit;
   (void)out;
   if (count)
      *count = 0;
   if (err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return -1;
}

/* The view action's read, for the same reason: routing and validation only. */
int git_pr_info_via_api_slug(const char *principal, const char *slug, int number,
                             git_pr_info_t *out, char *err, size_t errlen)
{
   (void)principal;
   (void)slug;
   (void)number;
   if (out)
      memset(out, 0, sizeof(*out));
   if (err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return -1;
}

int git_pr_create_via_api(const char *principal, const char *repo_dir, const char *title,
                          const char *body, char *out, size_t out_cap, char *err, size_t errlen)
{
   (void)principal;
   (void)repo_dir;
   (void)title;
   (void)body;
   if (out && out_cap)
      out[0] = '\0';
   if (err && errlen)
      snprintf(err, errlen, "pr api unavailable (stub)");
   return -1;
}
