/* git_pr_failures.c: PR check failure inspection, job log tailing, and GitHub
 * Actions URL parsing split out of git_pr_api.c. */
#define _GNU_SOURCE 1
#include "git_pr_internal.h"

#include "cJSON.h"
#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- Why a check failed --- */

/* A check run's details_url ends ".../actions/runs/<run>/job/<job>"; the job id is
 * the only handle the steps and log endpoints take, and reading it from the URL
 * we already have avoids listing every job in the run to match by name. */
static long long gh_job_id_from_details_url(const char *url)
{
   if (!url || !url[0])
      return 0;
   const char *seg = strstr(url, "/job/");
   if (!seg)
      return 0;
   seg += 5;
   char *end = NULL;
   long long id = strtoll(seg, &end, 10);
   if (end == seg || id <= 0)
      return 0;
   return id;
}

/* First failed step of a job: the name, and the 1-based position. For a step the
 * workflow did not name, the forge reports the command line, which is exactly what
 * a caller needs in order to run the same gate locally. */
static void gh_failed_step(const gh_ctx_t *cx, long long job_id, char *name, size_t name_cap,
                           int *number)
{
   name[0] = '\0';
   *number = 0;
   char path[96];
   snprintf(path, sizeof(path), "actions/jobs/%lld", job_id);
   char *resp = NULL;
   int st = gh_get(cx, path, &resp);
   if (st < 200 || st >= 300 || !resp)
   {
      free(resp);
      return;
   }
   cJSON *j = cJSON_Parse(resp);
   free(resp);
   const cJSON *steps = j ? cJSON_GetObjectItem(j, "steps") : NULL;
   const cJSON *s = NULL;
   cJSON_ArrayForEach(s, steps)
   {
      const cJSON *concl = cJSON_GetObjectItem(s, "conclusion");
      if (!cJSON_IsString(concl) || !concl->valuestring)
         continue;
      if (strcmp(concl->valuestring, "failure") != 0 &&
          strcmp(concl->valuestring, "timed_out") != 0)
         continue;
      const cJSON *nm = cJSON_GetObjectItem(s, "name");
      const cJSON *num = cJSON_GetObjectItem(s, "number");
      if (cJSON_IsString(nm) && nm->valuestring)
         snprintf(name, name_cap, "%s", nm->valuestring);
      if (cJSON_IsNumber(num))
         *number = num->valueint;
      break; /* the first failure is the cause; later ones are usually fallout */
   }
   cJSON_Delete(j);
}

/* Logs share one budget for the whole call. The reply goes back through the
 * server's loopback relay, which gives up after 30 s and hands the CLI a cut-off
 * reply ("rpc response too large or malformed"). With a 20 s timeout on each of a
 * log's two requests, one slow log took the whole answer down: count=2 on PR
 * #3064 ran 52 s (2026-10-27). A log the budget cannot cover reports as
 * unavailable; the job and its failed step still come back. */
#define GH_LOG_BUDGET_MS 20000
#define GH_LOG_MIN_MS    1000

static int gh_log_timeout_ms(long long deadline_ms)
{
   long long left = deadline_ms - util_now_ms();
   if (left < GH_LOG_MIN_MS)
      return 0;
   return left > 10000 ? 10000 : (int)left;
}

/* The window read ahead of the failing step's end, in multiples of tail_bytes. */
#define GH_LOG_WINDOW_FACTOR 16

/* Cut a fetched log down to the `tail_bytes` that explain the failure, in place.
 *
 * The end of a job log is not where its error is. After the failed step come the
 * post-job steps (checkout cleanup, service-container logs), and on PR #3064
 * (2026-10-27) they filled the whole 6000-byte tail, so three failing jobs showed
 * only Postgres teardown. The failed step ends at the runner's last "##[error]"
 * line; the tail is taken from there. Blob storage may also ignore Range and send
 * the whole log (1.9 MB for those eight jobs, which overran the relay), so the
 * size is bounded here rather than trusted to the request. */
static char *gh_log_keep_tail(char *body, long tail_bytes)
{
   char *end = body + strlen(body);
   for (char *p = strstr(body, "##[error]"); p; p = strstr(p + 1, "##[error]"))
   {
      char *nl = strchr(p, '\n');
      end = nl ? nl + 1 : body + strlen(body);
   }
   *end = '\0';
   size_t len = (size_t)(end - body);
   if (len > (size_t)tail_bytes)
      memmove(body, end - tail_bytes, (size_t)tail_bytes + 1);
   return body;
}

/* The last `tail_bytes` of a job's log.
 *
 * Two requests, deliberately. The forge's log endpoint answers 302 to pre-signed
 * blob storage, so the redirect is followed HERE rather than in the HTTP layer:
 * the second request must carry the Range header but must NOT carry the
 * Authorization header, because that would hand the forge token to a third-party
 * host. Range asks for the tail so a multi-megabyte log costs one small read, and
 * the tail is where the error is. Returns malloc'd text, or NULL. */
static char *gh_job_log_tail(const gh_ctx_t *cx, long long job_id, long tail_bytes,
                             long long deadline_ms)
{
   int timeout_ms = gh_log_timeout_ms(deadline_ms);
   if (tail_bytes <= 0 || timeout_ms <= 0)
      return NULL;

   char url[512];
   if ((size_t)snprintf(url, sizeof(url),
                        "https://api.github.com/repos/%s/%s/actions/jobs/%lld/logs", cx->owner,
                        cx->repo, job_id) >= sizeof(url))
      return NULL;
   char hdrs[480];
   if ((size_t)snprintf(hdrs, sizeof(hdrs), "Authorization: Bearer %s\n" GH_ACCEPT, cx->token) >=
       sizeof(hdrs))
      return NULL;

   char location[1024] = "";
   char *body = NULL;
   int st = gh_http_get_location(url, hdrs, location, sizeof(location), &body, timeout_ms);
   gh_wipe(hdrs, sizeof(hdrs));

   /* Some deployments answer the log inline instead of redirecting. */
   if (st >= 200 && st < 300 && body && body[0])
      return gh_log_keep_tail(body, tail_bytes);
   free(body);
   body = NULL;
   if (st < 300 || st >= 400 || !location[0])
      return NULL;

   /* Signed URL: Range only. No Authorization — see above. */
   char range[64];
   snprintf(range, sizeof(range), "Range: bytes=-%ld", tail_bytes * GH_LOG_WINDOW_FACTOR);
   timeout_ms = gh_log_timeout_ms(deadline_ms);
   int st2 = timeout_ms > 0 ? gh_http_get_raw(location, range, &body, timeout_ms) : -1;
   gh_wipe(location, sizeof(location));
   if ((st2 != 200 && st2 != 206) || !body)
   {
      free(body);
      return NULL;
   }
   return gh_log_keep_tail(body, tail_bytes);
}

int git_pr_failures_via_api(const char *principal, const char *repo_dir, int number, int max,
                            int include_logs, size_t log_tail_bytes, git_pr_failure_t *rows,
                            int *count, char *err, size_t errlen)
{
   char slug[264];
   if (gh_slug_from_repo_dir(repo_dir, slug, sizeof(slug), err, errlen) != 0)
      return -1;
   return git_pr_failures_via_api_slug(principal, slug, number, max, include_logs,
                                       (long)log_tail_bytes, rows, count, err, errlen);
}

int git_pr_failures_via_api_slug(const char *principal, const char *slug, int number, int max,
                                 int logs_for, long tail_bytes, git_pr_failure_t *out, int *count,
                                 char *err, size_t errlen)
{
   if (err && errlen)
      err[0] = '\0';
   if (count)
      *count = 0;
   if (!out || !count || max <= 0 || number <= 0)
   {
      snprintf(err, errlen, "invalid PR failures request");
      return -1;
   }

   git_pr_info_t info;
   if (git_pr_info_via_api_slug(principal, slug, number, &info, err, errlen) != 0)
      return -1;
   if (!info.head_sha[0])
   {
      snprintf(err, errlen, "pull request has no head commit");
      return -1;
   }

   gh_ctx_t cx;
   if (gh_ctx_resolve_slug(principal, slug, &cx, err, errlen) != 0)
      return -1;

   char path[160];
   snprintf(path, sizeof(path), "commits/%s/check-runs?per_page=100", info.head_sha);
   char *resp = NULL;
   int st = gh_get(&cx, path, &resp);
   if (st < 200 || st >= 300 || !resp)
   {
      gh_err(resp, st, "pr failures", err, errlen);
      free(resp);
      gh_ctx_done(&cx);
      return -1;
   }
   cJSON *j = cJSON_Parse(resp);
   free(resp);
   const cJSON *runs = j ? cJSON_GetObjectItem(j, "check_runs") : NULL;
   if (!cJSON_IsArray(runs))
   {
      cJSON_Delete(j);
      gh_ctx_done(&cx);
      snprintf(err, errlen, "github API: unparseable check runs");
      return -1;
   }

   int n = 0;
   const long long log_deadline_ms = util_now_ms() + GH_LOG_BUDGET_MS;
   const cJSON *r = NULL;
   cJSON_ArrayForEach(r, runs)
   {
      if (n >= max)
         break;
      const cJSON *concl = cJSON_GetObjectItem(r, "conclusion");
      if (!cJSON_IsString(concl) || !concl->valuestring)
         continue;
      const char *c = concl->valuestring;
      /* Only states a caller can act on. `cancelled` and `skipped` usually mean
       * another job failed first, and `neutral` is not a failure. */
      if (strcmp(c, "failure") != 0 && strcmp(c, "timed_out") != 0 &&
          strcmp(c, "action_required") != 0)
         continue;

      const cJSON *name = cJSON_GetObjectItem(r, "name");
      const cJSON *url = cJSON_GetObjectItem(r, "details_url");
      git_pr_failure_t *row = &out[n];
      memset(row, 0, sizeof(*row));
      snprintf(row->conclusion, sizeof(row->conclusion), "%s", c);
      if (cJSON_IsString(name) && name->valuestring)
         snprintf(row->name, sizeof(row->name), "%s", name->valuestring);
      if (cJSON_IsString(url) && url->valuestring)
         snprintf(row->url, sizeof(row->url), "%s", url->valuestring);

      long long job_id = gh_job_id_from_details_url(row->url);
      if (job_id > 0)
      {
         gh_failed_step(&cx, job_id, row->failed_step, sizeof(row->failed_step),
                        &row->failed_step_number);
         if (n < logs_for)
            row->log_tail = gh_job_log_tail(&cx, job_id, tail_bytes, log_deadline_ms);
      }
      n++;
   }
   cJSON_Delete(j);
   gh_ctx_done(&cx);
   *count = n;
   return 0;
}

void git_pr_failures_free(git_pr_failure_t *rows, int count)
{
   if (!rows)
      return;
   for (int i = 0; i < count; i++)
   {
      free(rows[i].log_tail);
      rows[i].log_tail = NULL;
   }
}

#define GH_JOB_LOG_MAX_TAIL_BYTES 262144L

int git_pr_job_logs_via_api_slug(const char *principal, const char *slug, long long job_id,
                                 long tail_bytes, char **out_log, char *err, size_t errlen)
{
   if (err && errlen)
      err[0] = '\0';
   if (out_log)
      *out_log = NULL;
   if (!out_log || job_id <= 0 || tail_bytes <= 0)
   {
      snprintf(err, errlen, "invalid job logs request");
      return -1;
   }
   if (tail_bytes > GH_JOB_LOG_MAX_TAIL_BYTES)
      tail_bytes = GH_JOB_LOG_MAX_TAIL_BYTES;

   gh_ctx_t cx;
   if (gh_ctx_resolve_slug(principal, slug, &cx, err, errlen) != 0)
      return -1;

   const long long log_deadline_ms = util_now_ms() + GH_LOG_BUDGET_MS;
   char *log = gh_job_log_tail(&cx, job_id, tail_bytes, log_deadline_ms);
   gh_ctx_done(&cx);
   if (!log)
   {
      snprintf(err, errlen, "job %lld log unavailable", job_id);
      return -1;
   }
   *out_log = log;
   return 0;
}

int gh_query_param_ok(const char *s)
{
   if (!s || !s[0])
      return 0;
   for (const unsigned char *p = (const unsigned char *)s; *p; p++)
      if (!isalnum(*p) && *p != '-' && *p != '_' && *p != '.' && *p != '/')
         return 0;
   return 1;
}

static int gh_parse_pos_ll(const char *s, size_t n, long long *out)
{
   if (!s || n == 0 || n > 19)
      return -1;
   long long val = 0;
   for (size_t i = 0; i < n; i++)
   {
      if (!isdigit((unsigned char)s[i]))
         return -1;
      val = val * 10 + (s[i] - '0');
   }
   if (val <= 0)
      return -1;
   *out = val;
   return 0;
}

int git_actions_parse_url(const char *url, char *slug, size_t slug_cap, long long *run_id_out,
                          long long *job_id_out)
{
   if (slug && slug_cap)
      slug[0] = '\0';
   if (run_id_out)
      *run_id_out = 0;
   if (job_id_out)
      *job_id_out = 0;
   if (!url || !url[0])
      return -1;
   const char *scheme = strstr(url, "://");
   if (!scheme)
      return -1;
   const char *host = scheme + 3;
   const char *hend = host;
   while (*hend && *hend != '/' && *hend != ':' && *hend != '?' && *hend != '#')
      hend++;
   if (!gh_host_is_github(host, hend) || *hend != '/')
      return -1;
   const char *p = hend + 1;
   const char *sl1 = strchr(p, '/');
   if (!sl1 || !gh_name_ok(p, (size_t)(sl1 - p)))
      return -1;
   const char *repo_start = sl1 + 1;
   const char *sl2 = strchr(repo_start, '/');
   if (!sl2 || !gh_name_ok(repo_start, (size_t)(sl2 - repo_start)))
      return -1;
   if (slug && slug_cap)
   {
      size_t ol = (size_t)(sl1 - p);
      size_t rl = (size_t)(sl2 - repo_start);
      if (ol + 1 + rl >= slug_cap)
         return -1;
      memcpy(slug, p, ol);
      slug[ol] = '/';
      memcpy(slug + ol + 1, repo_start, rl);
      slug[ol + 1 + rl] = '\0';
   }
   const char *rest = sl2 + 1;
   if (strncmp(rest, "actions/runs/", 13) == 0)
   {
      const char *rs = rest + 13;
      const char *re = rs;
      while (*re && *re != '/' && *re != '?' && *re != '#')
         re++;
      long long rid = 0;
      if (gh_parse_pos_ll(rs, (size_t)(re - rs), &rid) != 0)
         return -1;
      if (run_id_out)
         *run_id_out = rid;
      if (strncmp(re, "/job/", 5) == 0 || strncmp(re, "/jobs/", 6) == 0)
      {
         const char *js = re + (re[4] == 's' ? 6 : 5);
         const char *je = js;
         while (*je && *je != '/' && *je != '?' && *je != '#')
            je++;
         long long jid = 0;
         if (gh_parse_pos_ll(js, (size_t)(je - js), &jid) != 0)
            return -1;
         if (job_id_out)
            *job_id_out = jid;
      }
      return 0;
   }
   if (strcmp(rest, "actions") == 0 || strncmp(rest, "actions?", 8) == 0 ||
       strncmp(rest, "actions/", 8) == 0)
      return 0;
   return -1;
}
