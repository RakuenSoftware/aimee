/* server_ready.c: the readiness snapshot sampler behind GET /v1/ready.
 *
 * The route (server_http.c) must not perform dependency I/O — a wedged
 * dependency would otherwise stall the listener — so a background thread
 * samples each dependency and publishes an immutable snapshot the route can
 * read in O(1). The thread samples on demand, never on a timer: a readiness
 * request that finds the snapshot older than the sampling interval asks for a
 * new one. An idle server that nobody asks is asked nothing, so it asks its
 * dependencies nothing; one behind a healthcheck samples at most once an
 * interval, as before. This is also why the sampler lives here rather than
 * in server_http.c: it pulls the kb_client/db1 dependency closure that
 * server_http.c and its unit test deliberately stay free of.
 *
 * Dependencies sampled:
 *   db1  — db1_store_probe(). A cached, read-only round trip through the DB1
 *          module to its backing store. Module attachment alone can remain
 *          true after PostgreSQL becomes unavailable, so it is not readiness.
 *          The probe is cached for one second and runs off the request path,
 *          keeping dependency I/O away from both callers and the listener.
 *   kb   — kb_client_health(). One HTTP call to aimee-kb, off the request path.
 *   modules — required same-container process modules attached to the local bus.
 *
 * The retrieval contract additionally requires the KB schema/vector collection
 * and embedder advertised by KB health, plus a non-open E5a transport breaker.
 * This is readiness, not liveness: a recoverable dependency outage drains work
 * without asking the supervisor to restart a healthy server process.
 *
 * Fail-closed rules:
 *   - before the first sample completes, every dependency is `unknown` and the
 *     server is NOT ready (an unsampled server must never read as ready);
 *   - a snapshot older than the staleness bound degrades back to `unknown`, so
 *     a wedged sampler cannot leave a stale "ready" standing forever;
 *   - the roll-up is ready only when every dependency sampled `ok`.
 *
 * Tuning (env, so an operator can adjust without a rebuild; conservative
 * defaults chosen so the probe never becomes load):
 *   AIMEE_READY_INTERVAL_SECS  minimum snapshot age before a request triggers a
 *                              new sample (default 15, range 1..3600)
 *   AIMEE_READY_STALE_SECS     staleness bound  (default 60, range interval..86400)
 */
#include "server_http.h"
#include "kb_client.h"
#include "db1_client/db1.h"
#include "log.h"
#include "low_disk.h" /* AIMEE_MIN_FREE_BYTES */
#include <aimee/audit/obs_bus.h>
#include <aimee/delegates/module_api.h>
#include <aimee/git/module_api.h>
#include <aimee/learning/module_api.h>
#include "headers/memory_stage_contract.h"
#include <aimee/response-composition/module_api.h>
#include <aimee/routing/module_api.h>
#include <aimee/runtime-web/module_api.h>
#include <aimee/skills/module_api.h>
#include <aimee/tools/module_api.h>
#include <aimee/workspace/module_api.h>
#include <pthread.h>
#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/statvfs.h>

typedef enum
{
   DEP_UNKNOWN = 0,
   DEP_OK,
   DEP_DISABLED,
   DEP_FAIL
} dep_state_t;

typedef struct
{
   dep_state_t db1;
   dep_state_t kb;
   dep_state_t retrieval;
   dep_state_t modules;
   int audit_capacity_failed;
   int kb_disabled;
   char failed_boundary[32];
   char missing_module[32];
   char breaker_state[16];
   long long retry_after_ms;
   long long last_success_query_ms;
   char last_ingest_at[64];
   long sampled_at;           /* epoch seconds; 0 = never sampled */
   uint64_t slot_fingerprint; /* registry identity sampled with these dependencies */
} ready_snapshot_t;

static pthread_mutex_t g_ready_mtx = PTHREAD_MUTEX_INITIALIZER;
static ready_snapshot_t g_snap; /* guarded by g_ready_mtx */
/* The sampler sleeps on g_sample_wake until g_sample_wanted; each published
 * sample bumps g_sample_generation and signals g_sample_done. Guarded by
 * g_ready_mtx. The first sample is wanted at start. */
static pthread_cond_t g_sample_wake = PTHREAD_COND_INITIALIZER;
static pthread_cond_t g_sample_done = PTHREAD_COND_INITIALIZER;
static int g_sample_wanted = 1;
static unsigned long g_sample_generation;
/* How long a request whose snapshot is too old to answer from waits for the
 * sample it asked for. Bounded, so a wedged dependency costs a request this
 * much and then reads as unknown, never a stalled listener. */
#define READY_WAIT_MS 2000
static pthread_t g_ready_thread;
static int g_ready_thread_started;

#define READY_INTERVAL_DEFAULT 15
#define READY_STALE_DEFAULT    60

/* Parse a positive integer env override. Malformed input falls back to the
 * documented default and says so, rather than silently becoming zero (which is
 * what atoi() would do) — a mistyped interval should be visible, not turn into
 * a different policy nobody chose. */
static int env_int(const char *name, int dflt, int min, int max)
{
   const char *v = getenv(name);
   if (!v || !v[0])
      return dflt;

   errno = 0;
   char *end = NULL;
   long n = strtol(v, &end, 10);
   if (errno != 0 || !end || *end != '\0' || n < (long)min || n > (long)max)
   {
      LOG_ERROR("ready", "%s=\"%s\" is not an integer in [%d,%d]; using %d", name, v, min, max,
                dflt);
      return dflt;
   }
   return (int)n;
}

static int ready_interval_secs(void)
{
   return env_int("AIMEE_READY_INTERVAL_SECS", READY_INTERVAL_DEFAULT, 1, 3600);
}

static int ready_stale_secs(void)
{
   return env_int("AIMEE_READY_STALE_SECS", READY_STALE_DEFAULT, ready_interval_secs(), 86400);
}

static int env_switch_is(const char *value, int enabled)
{
   if (!value || !value[0])
      return 0;
   if (enabled)
      return strcasecmp(value, "1") == 0 || strcasecmp(value, "true") == 0 ||
             strcasecmp(value, "on") == 0 || strcasecmp(value, "yes") == 0;
   return strcasecmp(value, "0") == 0 || strcasecmp(value, "false") == 0 ||
          strcasecmp(value, "off") == 0 || strcasecmp(value, "no") == 0;
}

/* Keep readiness aligned with optional-modules-lib.sh. An explicit module
 * switch wins; otherwise runtime-web follows the browser UI switch. Invalid or
 * absent values preserve the image's default-on manifest entry. */
static int runtime_web_required(void)
{
   const char *module_intent = getenv("AIMEE_MODULE_RUNTIME_WEB");
   if (env_switch_is(module_intent, 1))
      return 1;
   if (env_switch_is(module_intent, 0))
      return 0;
   return !env_switch_is(getenv("AIMEE_RUNTIME_WEB_ENABLED"), 0);
}

static const char *dep_name(dep_state_t s)
{
   switch (s)
   {
   case DEP_OK:
      return "ok";
   case DEP_DISABLED:
      return "disabled";
   case DEP_FAIL:
      return "fail";
   default:
      return "unknown";
   }
}

static void json_escape(const char *src, char *dst, size_t cap)
{
   size_t used = 0;
   if (cap == 0)
      return;
   dst[0] = '\0';
   if (!src)
      return;
   for (const unsigned char *p = (const unsigned char *)src; *p && used + 1 < cap; p++)
   {
      const char *escape = NULL;
      char unicode[7];
      if (*p == '"')
         escape = "\\\"";
      else if (*p == '\\')
         escape = "\\\\";
      else if (*p < 0x20)
      {
         snprintf(unicode, sizeof(unicode), "\\u%04x", *p);
         escape = unicode;
      }
      if (escape)
      {
         size_t n = strlen(escape);
         if (used + n >= cap)
            break;
         memcpy(dst + used, escape, n);
         used += n;
      }
      else
         dst[used++] = (char)*p;
   }
   dst[used] = '\0';
}

/* Sample every dependency into a local snapshot, then publish it under the
 * lock in one assignment so a concurrent reader sees the previous snapshot or
 * this one, never a half-written mix. */
void server_ready_sample_now(void)
{
   ready_snapshot_t s;
   memset(&s, 0, sizeof(s));
   s.slot_fingerprint = obs_bus_slot_fingerprint();

   s.db1 = db1_store_probe() ? DEP_OK : DEP_FAIL;

   /* No configured KB is a supported standalone composition. Do not probe a
    * nonexistent service or label its shared-retrieval capabilities as failed. */
   s.kb_disabled = !kb_client_connection_configured();
   if (s.kb_disabled)
   {
      s.kb = DEP_DISABLED;
      s.retrieval = DEP_UNKNOWN;
      snprintf(s.breaker_state, sizeof(s.breaker_state), "disabled");
   }
   else
   {
      kb_health_t h;
      memset(&h, 0, sizeof(h));
      s.kb = (kb_client_health(&h) == 0 && h.process_ok) ? DEP_OK : DEP_FAIL;
      kb_client_dependency_health_t dependency;
      kb_client_dependency_health(&dependency);
      snprintf(s.breaker_state, sizeof(s.breaker_state), "%s", dependency.state);
      s.retry_after_ms = dependency.retry_after_ms;
      s.last_success_query_ms = dependency.last_success_ms;
      snprintf(s.last_ingest_at, sizeof(s.last_ingest_at), "%s", h.last_ingest_at);
      s.retrieval = (s.kb == DEP_OK && h.postgres_ok && h.knowledge_tables_ok && h.pgvec_ok &&
                     h.pgvec_collection_ok && h.embed_ok && strcmp(dependency.state, "open") != 0)
                        ? DEP_OK
                        : DEP_FAIL;
      const char *failed = s.kb != DEP_OK                          ? "kb_transport"
                           : !h.postgres_ok                        ? "kb_store"
                           : !h.knowledge_tables_ok                ? "kb_schema"
                           : !h.pgvec_ok                           ? "pgvector"
                           : !h.pgvec_collection_ok                ? "vector_collection"
                           : !h.embed_ok                           ? "embedder"
                           : strcmp(dependency.state, "open") == 0 ? "kb_breaker"
                                                                   : "";
      snprintf(s.failed_boundary, sizeof(s.failed_boundary), "%s", failed);
   }

   static const struct
   {
      uint32_t kind;
      const char *name;
   } required_modules[] = {
       {AIMEE_MEMORY_EVENT_RERANK, "memory"},
       {AIMEE_LEARNING_EVENT_OBSERVE, "learning"},
       {AIMEE_ROUTING_EVENT_KIND, "routing"},
       {AIMEE_DELEGATES_EVENT_INVOKE, "delegates"},
       {AIMEE_TOOLS_EVENT_DISPATCH, "tools"},
       {AIMEE_WORKSPACE_EVENT_ACCESS, "workspace"},
       {AIMEE_GIT_EVENT_OPERATION, "git"},
       {AIMEE_GIT_EVENT_REF_VALIDATE, "git"},
       {AIMEE_SKILLS_EVENT_CONTEXT, "skills"},
       {AIMEE_SKILLS_EVENT_TRIGGER, "skills"},
       {AIMEE_RESPONSE_EVENT_COMPOSE, "response-composition"},
       {AIMEE_RUNTIME_WEB_EVENT_CLASSIFY, "runtime-web"},
   };
   s.modules = DEP_OK;
   for (size_t i = 0; i < sizeof(required_modules) / sizeof(required_modules[0]); ++i)
   {
      if (required_modules[i].kind == AIMEE_RUNTIME_WEB_EVENT_CLASSIFY && !runtime_web_required())
         continue;
      if (obs_bus_module_available(required_modules[i].kind))
         continue;
      s.modules = DEP_FAIL;
      snprintf(s.missing_module, sizeof(s.missing_module), "%s", required_modules[i].name);
      break;
   }

   if (s.kb_disabled)
   {
      s.retrieval = (s.db1 == DEP_OK && s.modules == DEP_OK) ? DEP_OK : DEP_FAIL;
      snprintf(s.failed_boundary, sizeof(s.failed_boundary), "%s",
               s.db1 != DEP_OK       ? "local_store"
               : s.modules != DEP_OK ? "modules"
                                     : "");
   }

   const char *audit_home = getenv("AIMEE_HOME");
   if (audit_home && audit_home[0])
   {
      struct statvfs fs;
      if (statvfs(audit_home, &fs) != 0)
      {
         s.audit_capacity_failed = 1;
         snprintf(s.failed_boundary, sizeof(s.failed_boundary), "audit_capacity");
      }
      else
      {
         unsigned long long free_bytes = (unsigned long long)fs.f_bavail * fs.f_frsize;
         unsigned long long total_bytes = (unsigned long long)fs.f_blocks * fs.f_frsize;
         unsigned long long free_pct = total_bytes > 0 ? (free_bytes * 100ULL) / total_bytes : 100;
         s.audit_capacity_failed = free_bytes < AIMEE_MIN_FREE_BYTES;
         if (s.audit_capacity_failed)
            snprintf(s.failed_boundary, sizeof(s.failed_boundary), "audit_capacity");
         static time_t g_last_disk_warn = 0;
         time_t now_disk = time(NULL);
         if ((s.audit_capacity_failed || free_bytes < (5ULL << 30) || free_pct < 10) &&
             (g_last_disk_warn == 0 || now_disk - g_last_disk_warn >= 600))
         {
            g_last_disk_warn = now_disk;
            if (s.audit_capacity_failed)
               LOG_ERROR("disk",
                         "CRITICAL: %s has only %llu MiB free (%llu%% of %llu GiB); audit "
                         "capacity degraded",
                         audit_home, free_bytes >> 20, free_pct, total_bytes >> 30);
            else
               LOG_WARN("disk", "LOW DISK SPACE: %s has %llu MiB free (%llu%% of %llu GiB)",
                        audit_home, free_bytes >> 20, free_pct, total_bytes >> 30);
         }
      }
   }
   /* Dependency probes must all describe one registry generation. */
   s.sampled_at = s.slot_fingerprint == obs_bus_slot_fingerprint() ? (long)time(NULL) : 0;

   pthread_mutex_lock(&g_ready_mtx);
   g_snap = s;
   g_sample_generation++;
   pthread_cond_broadcast(&g_sample_done);
   pthread_mutex_unlock(&g_ready_mtx);
}

static void *ready_sampler_main(void *arg)
{
   (void)arg;
   for (;;)
   {
      pthread_mutex_lock(&g_ready_mtx);
      while (!g_sample_wanted)
         pthread_cond_wait(&g_sample_wake, &g_ready_mtx);
      g_sample_wanted = 0;
      pthread_mutex_unlock(&g_ready_mtx);
      server_ready_sample_now();
   }
   return NULL;
}

/* g_ready_mtx held. Ask for a new sample when the snapshot is older than the
 * interval; when it is too old to answer from at all, wait (bounded) for it. */
static void sample_if_due_locked(uint64_t fingerprint)
{
   long now = (long)time(NULL);
   long age = g_snap.sampled_at > 0 && g_snap.slot_fingerprint == fingerprint
                  ? now - g_snap.sampled_at
                  : -1;
   if (age >= 0 && age < ready_interval_secs())
      return;
   if (!g_ready_thread_started)
      return; /* no sampler to ask; the snapshot can only go stale */
   g_sample_wanted = 1;
   pthread_cond_signal(&g_sample_wake);
   if (age >= 0 && age <= ready_stale_secs())
      return; /* still answerable; the new sample lands behind this request */
   unsigned long generation = g_sample_generation;
   struct timespec until;
   clock_gettime(CLOCK_REALTIME, &until);
   until.tv_sec += READY_WAIT_MS / 1000;
   until.tv_nsec += (long)(READY_WAIT_MS % 1000) * 1000000L;
   if (until.tv_nsec >= 1000000000L)
   {
      until.tv_sec++;
      until.tv_nsec -= 1000000000L;
   }
   while (g_sample_generation == generation &&
          pthread_cond_timedwait(&g_sample_done, &g_ready_mtx, &until) == 0)
      ;
}

/* The readiness decision, as a pure function of a snapshot and a clock: no
 * globals, no locks, no I/O. Split out so staleness and roll-up behavior can be
 * tested deterministically by passing a `now` rather than sleeping past a real
 * interval. `db1_ok`/`kb_ok` are 1 ok, 0 fail, -1 unknown/not-sampled. */
int server_ready_render(int db1_ok, int kb_ok, const server_ready_diagnostics_t *diagnostics,
                        long sampled_at, long now, int stale_secs, char *resp, int cap)
{
   dep_state_t db1 = (db1_ok > 0) ? DEP_OK : (db1_ok == 0 ? DEP_FAIL : DEP_UNKNOWN);
   dep_state_t kb = (kb_ok > 0) ? DEP_OK : (kb_ok == 0 ? DEP_FAIL : DEP_UNKNOWN);
   int retrieval_ok = diagnostics ? diagnostics->retrieval_ok : -1;
   dep_state_t retrieval =
       (retrieval_ok > 0) ? DEP_OK : (retrieval_ok == 0 ? DEP_FAIL : DEP_UNKNOWN);
   int modules_ok = diagnostics ? diagnostics->modules_ok : -1;
   dep_state_t modules = (modules_ok > 0) ? DEP_OK : (modules_ok == 0 ? DEP_FAIL : DEP_UNKNOWN);

   if (diagnostics && diagnostics->kb_disabled)
      kb = DEP_DISABLED;

   long age = (sampled_at > 0) ? (now - sampled_at) : -1;

   /* Never sampled, or too old to trust — including a snapshot stamped in the
    * future, which means the clock moved and the age is meaningless. Degrade to
    * unknown so a wedged sampler cannot keep advertising a stale "ready". */
   int stale = (sampled_at <= 0) || (age < 0) || (age > (long)stale_secs);
   if (stale)
   {
      db1 = DEP_UNKNOWN;
      kb = DEP_UNKNOWN;
      retrieval = DEP_UNKNOWN;
      modules = DEP_UNKNOWN;
   }

   int ready = (db1 == DEP_OK && (kb == DEP_OK || kb == DEP_DISABLED) &&
                (retrieval == DEP_OK || retrieval == DEP_DISABLED) && modules == DEP_OK &&
                !(diagnostics && diagnostics->audit_capacity_failed));
   const char *status = ready ? "ok" : (stale ? "unknown" : "degraded");

   if (stale && (sampled_at <= 0 || age < 0))
      snprintf(resp, (size_t)cap,
               "{\"ready\":false,\"status\":\"unknown\",\"service\":\"aimee-server\","
               "\"sampled_at\":null,\"age_seconds\":null,"
               "\"dependencies\":{\"db1\":\"unknown\",\"kb\":\"unknown\","
               "\"retrieval\":\"unknown\",\"modules\":\"unknown\"},"
               "\"diagnostics\":{\"breaker_state\":\"unknown\","
               "\"failed_boundary\":\"unknown\",\"retry_after_ms\":0,"
               "\"last_success_query_ms\":0,\"last_ingest_at\":\"\","
               "\"missing_module\":\"unknown\"}}");
   else
   {
      char escaped_boundary[64];
      char escaped_breaker[64];
      char escaped_ingest[256];
      char escaped_module[64];
      json_escape(diagnostics ? diagnostics->failed_boundary : NULL, escaped_boundary,
                  sizeof(escaped_boundary));
      json_escape(diagnostics ? diagnostics->breaker_state : NULL, escaped_breaker,
                  sizeof(escaped_breaker));
      json_escape(diagnostics ? diagnostics->last_ingest_at : NULL, escaped_ingest,
                  sizeof(escaped_ingest));
      json_escape(diagnostics ? diagnostics->missing_module : NULL, escaped_module,
                  sizeof(escaped_module));
      snprintf(resp, (size_t)cap,
               "{\"ready\":%s,\"status\":\"%s\",\"service\":\"aimee-server\","
               "\"sampled_at\":%ld,\"age_seconds\":%ld,"
               "\"dependencies\":{\"db1\":\"%s\",\"kb\":\"%s\",\"retrieval\":\"%s\","
               "\"modules\":\"%s\"},"
               "\"diagnostics\":{\"failed_boundary\":\"%s\",\"breaker_state\":\"%s\","
               "\"retry_after_ms\":%lld,"
               "\"last_success_query_ms\":%lld,\"last_ingest_at\":\"%s\","
               "\"missing_module\":\"%s\"}}",
               ready ? "true" : "false", status, sampled_at, age, dep_name(db1), dep_name(kb),
               dep_name(retrieval), dep_name(modules), escaped_boundary, escaped_breaker,
               diagnostics ? diagnostics->retry_after_ms : 0,
               diagnostics ? diagnostics->last_success_query_ms : 0, escaped_ingest,
               escaped_module);
   }

   return ready ? 200 : 503;
}

/* Serve the snapshot. Performs no I/O: it may ask the sampler for a new one
 * and wait a bounded time for it, then a locked copy and a pure render. */
static int ready_provider(char *resp, int cap)
{
   uint64_t fingerprint = obs_bus_slot_fingerprint();
   pthread_mutex_lock(&g_ready_mtx);
   sample_if_due_locked(fingerprint);
   ready_snapshot_t s = g_snap;
   pthread_mutex_unlock(&g_ready_mtx);
   /* Also catch replacement during the bounded sampler wait or copy. */
   if (s.slot_fingerprint != obs_bus_slot_fingerprint())
      s.sampled_at = 0;

   int db1_ok = (s.db1 == DEP_UNKNOWN) ? -1 : (s.db1 == DEP_OK);
   int kb_ok = (s.kb == DEP_UNKNOWN) ? -1 : (s.kb == DEP_OK);
   server_ready_diagnostics_t diagnostics = {
       .kb_disabled = s.kb_disabled,
       .retrieval_ok = (s.retrieval == DEP_UNKNOWN) ? -1 : (s.retrieval == DEP_OK),
       .modules_ok = (s.modules == DEP_UNKNOWN) ? -1 : (s.modules == DEP_OK),
       .audit_capacity_failed = s.audit_capacity_failed,
       .failed_boundary = s.failed_boundary,
       .missing_module = s.missing_module,
       .breaker_state = s.breaker_state,
       .retry_after_ms = s.retry_after_ms,
       .last_success_query_ms = s.last_success_query_ms,
       .last_ingest_at = s.last_ingest_at,
   };

   return server_ready_render(db1_ok, kb_ok, &diagnostics, s.sampled_at, (long)time(NULL),
                              ready_stale_secs(), resp, cap);
}

int server_ready_summary(char *boundary, size_t n)
{
   char body[4096];
   int ready = ready_provider(body, (int)sizeof body) == 200;
   if (boundary && n)
   {
      pthread_mutex_lock(&g_ready_mtx);
      const char *failed = g_snap.failed_boundary[0] ? g_snap.failed_boundary
                           : ready                   ? ""
                                                     : "unknown";
      snprintf(boundary, n, "%s", failed);
      pthread_mutex_unlock(&g_ready_mtx);
   }
   return ready;
}

/* Start the sampler and register the provider. The first sample is taken by the
 * background thread, NOT here: kb_client_health() is an HTTP call, and doing it
 * synchronously on the startup path would let an unreachable or slow aimee-kb
 * delay — or wedge — server startup. That would contradict the whole point of
 * sampling off the request path. The cost is that readiness reads `unknown`
 * (503) until the first sample lands, which is the correct fail-closed answer
 * for a server that genuinely has not checked yet. */
void server_ready_register(void)
{
   if (!g_ready_thread_started)
   {
      if (pthread_create(&g_ready_thread, NULL, ready_sampler_main, NULL) == 0)
      {
         pthread_detach(g_ready_thread);
         g_ready_thread_started = 1;
      }
      else
      {
         /* No sampler means the snapshot can only go stale. Leaving the
          * provider registered would then answer `unknown`/503 forever, which
          * is the correct fail-closed answer, but say so rather than fail
          * silently. */
         LOG_ERROR("ready", "readiness sampler thread failed to start");
      }
   }

   server_http_set_ready_provider(ready_provider);
}
