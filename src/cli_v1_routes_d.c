/* ===================================================================
 * /v1 thin-client routing: route CLI subcommands through the server's native /v1 HTTP endpoints.
 * Unported commands fail in cli_main before reaching the server.
 * =================================================================== */

#include "cli_v1_routes_internal.h"
#include "mirror_sync_wire.h"
#include "json_wire.h"
#include <stdint.h> /* uint64_t: the manifest cache key must be 64-bit on LLP64 too */
#include "platform_path.h"
#include "platform_random.h"
#include "cli_client.h"
#define V1_PROTOCOL_VERSION 1
#include "util.h"         /* safe_exec_capture (workspace.mirror-sync ships the client diff) */
#include "aimee_client.h" /* aimee_client_request: transport-agnostic /v1 client (Windows path) */
#include "code_collect.h" /* code_collect_files + code_collect_discover_repos (thin-client push) */
#include "kb_index_timeouts.h"
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#if !defined(_WIN32) && !defined(_WIN64)
#include "aimee_home.h"
#include <dirent.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif /* !_WIN32 (preamble guard) */

/* config.deploy_env prints the env text and NOTHING else -- no banner, no quotes,
 * no trailing JSON. Its only caller is a shell wrapper, `eval "$(aimee config
 * deploy-env)"`, so any decoration becomes a shell command. The generic JSON
 * fallback would emit the whole envelope, which eval would then try to run. */
static void pt_print_deploy_env(const char *method, cJSON *resp)
{
   (void)method;
   cJSON *env = cJSON_GetObjectItemCaseSensitive(resp, "env");
   if (cJSON_IsString(env) && env->valuestring)
      fputs(env->valuestring, stdout);
}

typedef void (*pt_print_fn)(const char *method, cJSON *resp);
static const struct
{
   const char *method;
   pt_print_fn fn;
} pt_print_table[] = {
    {"config.deploy_env", pt_print_deploy_env},
    {"roundtable.review", pt_print_roundtable_review},
    {"audit.verify", pt_print_audit},
    {"audit.checkpoint", pt_print_audit},
    {"audit.seal", pt_print_audit},
    {"audit.snapshot", pt_print_audit},
    {"init.run", pt_print_init_run},
    {"rules.generate", pt_print_rules_generate},
    {"kb.grant.set", pt_print_grant_set},
    {"kb.grant.revoke", pt_print_grant_revoke},
    /* show is list filtered to one subject and shares its row shape, so it shares
     * the printer too; they are distinct methods only so the marshaller can require
     * show's --subject. */
    {"kb.grant.list", pt_print_grant_list},
    {"kb.grant.show", pt_print_grant_list},
    {"skill.list", pt_print_skill_list},
    {"skill.show", pt_print_skill_show},
    {"git.verify", pt_print_git_verify},
    /* Every git command returns MCP content blocks, the same shape verify does. */
    {"git.cli", pt_print_git_verify},
    {"tool.call", pt_print_git_verify},
    {"index.ast_grep", pt_print_git_verify},
    {"get_help", pt_print_get_help},
    {"server.health", pt_print_server_health},
    {"session.list", pt_print_session_list},
    {"session.get", pt_print_session_get},
    {"session.close", pt_print_session_close},
    {"session.brief", pt_print_session_brief},
    {"session.attach", pt_print_session_attach},
    {"session.detach", pt_print_session_detach},
    {"session.presence", pt_print_session_presence},
    {"trajectory.export", pt_print_trajectory_export},
    {"trajectory.batch", pt_print_trajectory_batch},
    {"insights.overview", pt_print_insights_overview},
    {"worktree.gc", pt_print_worktree_gc},
    {"rules.delete", pt_print_rules_delete},
    {"memory.search", pt_print_memory_search},
    {"memory.store", pt_print_memory_store},
    {"memory.list", pt_print_memory_list},
    {"memory.get", pt_print_memory_get},
    {"memory.read", pt_print_memory_read},
    {"memory.health", pt_print_memory_health},
    {"memory.stats", pt_print_memory_stats},
    {"index.scan", pt_print_index_scan},
    {"index.verify", pt_print_index_verify},
    {"index.list", pt_print_index_list},
    {"index.find", pt_print_index_find},
    {"index.blast_radius", pt_print_index_blast_radius},
    {"index.structure", pt_print_index_structure},
    {"index.span", pt_print_index_span},
    {"index.investigate", pt_print_index_investigate},
    {"index.hybrid", pt_print_index_hybrid},
    {"index.find_callers", pt_print_index_find_callers},
    {"index.deps", pt_print_index_deps},
    {"graph.sync_code", pt_print_graph_sync_code},
    {"workspace.add", pt_print_workspace_add},
    {"workspace.list", pt_print_workspace_list},
    {"workspace.get", pt_print_workspace_get},
    {"workspace.remove", pt_print_workspace_remove},
    {"workspace.mirror-sync", pt_print_workspace_mirror_sync},
    {"hud.status", pt_print_hud_status},
    {"model.list", pt_print_agent_list},
    {"model.local", pt_print_agent_local},
    {"model.add", pt_print_agent_add},
    {"model.remove", pt_print_agent_remove},
    {"model.enable", pt_print_agent_enable},
    {"model.roles", pt_print_agent_roles},
    {"model.personas", pt_print_agent_personas},
    {"model.disable", pt_print_agent_disable},
    {"model.probe", pt_print_agent_probe},
    {"mcp.audit", pt_print_mcp_audit},
    {"mcp.recheck", pt_print_mcp_recheck},
    {"toolset.list", pt_print_toolset_list},
    {"toolset.show", pt_print_toolset_show},
    {"toolset.resolve", pt_print_toolset_resolve},
    {"trigger.list", pt_print_trigger_list},
    {"trigger.status", pt_print_trigger_status},
    {"trigger.fire", pt_print_trigger_fire},
    {"trigger.cancel", pt_print_trigger_cancel},
    {"cron.list", pt_print_cron_list},
    {"cron.add", pt_print_cron_add},
    {"cron.enable", pt_print_cron_add},
    {"cron.disable", pt_print_cron_add},
    {"cron.remove", pt_print_cron_add},
    {"cron.show", pt_print_cron_show},
    {"cron.history", pt_print_cron_history},
    {"cron.run", pt_print_cron_run},
    {"wm.get", pt_print_wm_get},
    {"wm.set", pt_print_wm_set},
    {"wm.list", pt_print_wm_list},
    {"delegate", pt_print_delegate},
    {"delegate.status", pt_print_delegate_status},
    {"jobs.list", pt_print_jobs_list},
    {"jobs.status", pt_print_jobs_status},
    {"jobs.logs", pt_print_jobs_logs},
    {"jobs.cancel", pt_print_jobs_cancel},
    {"job.start", pt_print_job_start},
    {"job.list", pt_print_job_list},
    {"job.status", pt_print_job_status},
    {"job.cancel", pt_print_job_cancel},
    {"aux.config_show", pt_print_aux_config_show},
    {"config.show", pt_print_config_show},
    {"config.get", pt_print_config_get},
    {"config.set", pt_print_config_set},
    {"aux.test", pt_print_aux_test},
    {"delegate.log", pt_print_delegate_log},
    {"episode.list", pt_print_delegate_log},
    {"model.episodes", pt_print_delegate_log},
    {"delegate.launch", pt_print_delegate_launch},
    {"kb.search", pt_print_kb_search},
    {"kb.build", pt_print_kb_build},
    {"kb.update", pt_print_kb_build},
    {"kb.ingest", pt_print_kb_ingest},
    {"kb.docs.push", pt_print_kb_docs_push},
    {"kb.ingest.status", pt_print_kb_ingest_status},
    {"kb.health", pt_print_kb_status},
    {"kb.status", pt_print_kb_status},
    {"workers", pt_print_workers},
    {"provider.list", pt_print_provider_list},
    {"provider.show", pt_print_provider_show},
    {"provider.models", pt_print_provider_models},
    {"provider.test", pt_print_provider_test},
    {"provider.quota", pt_print_provider_quota},
    {"catalog.show", pt_print_model_show},
    {"catalog.list", pt_print_model_list},
    {"provider.get", pt_print_provider_get},
    {"provider.set", pt_print_provider_set},
    {"catalog.refresh", pt_print_model_refresh},
    {"dogfood.tag", pt_print_dogfood_tag},
    {"dogfood.report", pt_print_dogfood_report},
    {"eval.run", pt_print_eval_run},
    {"eval.results", pt_print_eval_results},
    {"eval.candidates", pt_print_eval_candidates},
    {"eval.candidates-update", pt_print_eval_candidates_update},
    {"learning.approaches", pt_print_learning_approaches},
    {"learning.attribution", pt_print_learning_attribution},
    {"learning.resolve", pt_print_learning_resolve},
    {"learning.fate", pt_print_learning_fate},
    {"identity.show", pt_print_identity_show},
    {"api.status", pt_print_api_status},
    {"api.enable", pt_print_api_status},
    {"api.disable", pt_print_api_status},
    {"primary.set", pt_print_primary_set},
    {"identity.snapshot", pt_print_identity_snapshot},
    {"identity.diff", pt_print_identity_diff},
};

static void print_text_output(const char *method, cJSON *resp)
{
   if (!resp)
      return;
   for (size_t i = 0; i < sizeof(pt_print_table) / sizeof(pt_print_table[0]); i++)
      if (strcmp(method, pt_print_table[i].method) == 0)
      {
         pt_print_table[i].fn(method, resp);
         return;
      }
   if (strncmp(method, "skill.", 6) == 0)
   {
      pt_print_skill_group(method, resp);
      return;
   }

   /* NO PRINTER: SHOW THE PAYLOAD, DO NOT SHOW NOTHING.
    *
    * 50 of the 181 dispatchable methods reach here. Falling through in silence made
    * each of them exit 0 having printed nothing at all, which reads as "it worked and
    * there was nothing to say" and is indistinguishable from it. `aimee vault list`
    * returned 348 bytes of vault entries over /v1 and printed zero of them; `aimee kb
    * curator status` and `aimee economizer stats` did the same the moment their
    * marshallers were added.
    *
    * Printing the JSON is never worse than printing nothing. It cannot break a script
    * that parses this output either, because there was no output to parse -- the only
    * thing a caller could have depended on is emptiness, and emptiness was the bug.
    * A method that deserves prose gets an entry in pt_print_table; this is the floor,
    * not the target. */
   char *raw = cJSON_PrintUnformatted(resp);
   if (raw)
   {
      puts(raw);
      free(raw);
   }
}

static const char *delegate_output_path_from_args(int argc, char **argv)
{
   static const char *bool_flags[] = {"json",         "background",   "durable",
                                      "coordination", "plan",         "dry-run",
                                      "tools",        "handoff-json", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);
   return cli_args_get(&opts, "output");
}

static int delegate_timeout_from_args(int argc, char **argv)
{
   static const char *bool_flags[] = {"json",         "background",   "durable",
                                      "coordination", "plan",         "dry-run",
                                      "tools",        "handoff-json", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);
   return cli_args_get_int(&opts, "timeout", 0);
}

static int write_delegate_output_file(const char *path, const char *text)
{
   if (!path || !path[0] || !text)
      return -1;

   char parent[4096];
   snprintf(parent, sizeof(parent), "%s", path);
   char *slash = strrchr(parent, '/');
   if (slash && slash != parent)
   {
      *slash = '\0';
      if (platform_mkdir_p(parent, 0755) != 0)
         return -1;
   }

   FILE *f = fopen(path, "w");
   if (!f)
      return -1;
   fputs(text, f);
   fputc('\n', f);
   fclose(f);
   return 0;
}

/* The remote-endpoint resolvers below are portable (env + remote.conf, no UDS)
 * and MUST compile on Windows too: cli_v1_forward calls them unconditionally
 * and the Windows thin client always takes the remote /v1 path. */

/* cli_v1_client_endpoint: a remote aimee-server /v1 endpoint for the HTTP
 * transport — "tcp:host:port" (or an explicit "unix:/path"). AIMEE_API_ENDPOINT
 * overrides; otherwise the explicit remote target is used. NULL means no remote
 * is configured and the caller falls back to the local aimee-http.sock.
 * This is the only client path that reaches an aimee-server on another host
 * (e.g. a container's published port); the aimee-http.sock helpers above are
 * loopback-only. Caller frees. */
/* Normalize a configured endpoint to a cli_http transport scheme. An https://
 * URL becomes "tls:host:port" (native client TLS to the server's #304 TLS
 * listener); http:// becomes "tcp:host:port"; an explicit tcp:/tls:/unix:
 * endpoint passes through unchanged. Caller frees. */

char *cli_v1_client_endpoint(void)
{
   if (cli_native_bridge_enabled())
      return cli_native_bridge_endpoint();
   const char *env = getenv("AIMEE_API_ENDPOINT");
   if (env && env[0])
      return cli_http_endpoint_normalize(env);
   /* Fall back to a --server / AIMEE_SERVER_URL / remote.conf target (aimee_client)
    * by synthesizing the transport endpoint cli_http_request expects: "tls:" for
    * an https:// target (native client TLS, #304), else "tcp:". This makes the
    * README's headline remote flow drive the WHOLE data/control plane (status,
    * memory, kb, …), not just the lower-level AIMEE_API_ENDPOINT form. */
   char hostport[300];
   int is_https = 0;
   if (aimee_client_remote_active_scheme(hostport, sizeof(hostport), &is_https))
   {
      char ep[320];
      snprintf(ep, sizeof(ep), "%s%s", is_https ? "tls:" : "tcp:", hostport);
      return strdup(ep);
   }
   return NULL;
}

/* cli_v1_warn_no_endpoint: one clear line when a command needs an aimee-server
 * and none is configured. Emitted ONCE per process: the dispatch surface is
 * called in loops (the gateway, mcp serve, workspace poll), and a per-call line
 * would bury the first one under thousands.
 *
 * This replaces a silent fall-through to a co-located server. Saying "no
 * endpoint" is the whole point of the change — the previous behaviour answered
 * the command from whatever server was on this machine, which is unfailingly
 * wrong on a thin client and, being silent, looked like success. */
void cli_v1_warn_no_endpoint(const char *method)
{
   static int warned = 0;
   if (warned)
      return;
   warned = 1;
   fprintf(stderr,
           "aimee: no remote aimee-server is configured, so '%s' cannot run.\n"
           "  aimee is a thin client: there is no co-located server to fall back to.\n"
           "  set one with: aimee remote set https://<host>:8743\n"
           "  (or set AIMEE_API_ENDPOINT)\n",
           method ? method : "this command");
}

/* cli_v1_has_remote_endpoint: true when the thin client is configured to reach
 * a remote aimee-server over /v1 (client_transport != socket AND an endpoint is
 * set). The dispatcher uses this to skip the local-socket preflight, which would
 * otherwise fail with "server unavailable" because there is no aimee.sock to
 * find. Non-static so cli_main.c (a separate TU) can call it; mirrors the
 * linkage of cli_v1_forward below. */
int cli_v1_has_remote_endpoint(void)
{
#if !defined(_WIN32) && !defined(_WIN64)
   /* cli_v1_client_endpoint() also synthesizes a tcp: endpoint from a --server /
    * AIMEE_SERVER_URL / remote.conf target (aimee_client), so this transparently
    * reports those too and the dispatcher skips the dead local-socket preflight. */
   char *ep = cli_v1_client_endpoint();
   if (ep)
   {
      free(ep);
      return 1;
   }
   return 0;
#else
   /* Windows has no UDS path and no AIMEE_API_ENDPOINT config: its
    * remote target comes from aimee_client (AIMEE_SERVER_URL or --server). Report
    * that so the dispatcher skips the (always-failing) local-socket preflight and
    * lets cli_v1_forward route over the remote /v1 via aimee_client_request. */
   return aimee_client_has_remote();
#endif
}

/* cli_v1_remote_endpoint_is_network: like cli_v1_has_remote_endpoint, but true
 * only for a genuinely remote network endpoint — "tcp:host:port" (http) OR
 * "tls:host:port" (https) — never a local "unix:" one. Two callers rely on it:
 * interactive/co-located commands (chat, launch) refuse a remote server cleanly
 * (the agent + tools + worktree run on this host); and the thin-client
 * workspace/index push uses it to detect that the server cannot read this host's
 * filesystem. A TLS remote is no less remote than a plaintext one — matching
 * only "tcp:" here silently broke client-side push once remotes went TLS-only.
 * Non-static so cli_main.c can call it. */
int cli_v1_remote_endpoint_is_network(void)
{
#if !defined(_WIN32) && !defined(_WIN64)
   /* A synthesized aimee_client target (--server / AIMEE_SERVER_URL / remote.conf)
    * is "tcp:host:port" (http) or "tls:host:port" (https) — a network host, never
    * a local unix: path. Either scheme means the server cannot see this host. */
   char *ep = cli_v1_client_endpoint();
   int is_net = ep && (strncmp(ep, "tcp:", 4) == 0 || strncmp(ep, "tls:", 4) == 0);
   free(ep);
   return is_net;
#else
   /* The Windows thin client's only remote target comes from aimee_client
    * (AIMEE_SERVER_URL / --server), which is always a tcp:host:port network
    * endpoint — never a local unix: socket. Report it so chat/launch start the
    * reverse-channel and route the turn over /v1 (matching has_remote_endpoint). */
   return aimee_client_has_remote();
#endif
}

/* The complete method -> first-class /v1 route map, generated from the server
 * registry (every synchronous rh_dispatch_op route). DO NOT EDIT — see
 * scripts/gen-cli-v1-routes.py; scripts/check-cli-v1-routes.py guards drift. */
/* The method -> /v1 route map is FETCHED FROM THE SERVER (GET /v1/cli/manifest).
 *
 * It used to live here: 245 rows generated from src/server/server_http_routes.c
 * by scripts/gen-cli-v1-routes.py, with scripts/check-cli-v1-routes.py diffing
 * the two under `make lint`. That guarded the source tree against itself and
 * could say nothing about a DEPLOYED client against a DEPLOYED server -- the
 * only pairing that exists at runtime. A client 324 commits behind its server
 * could not reach one capability added in between, and reported "has no /v1
 * route", which reads as "no such command" rather than "your client is old".
 *
 * The client is a presentation surface: it knows how to REACH a server and how
 * to render what comes back. What the server can do is the server's to state. */

/* Cached for the life of the process. Commands are one-shot, so this costs one
 * extra GET per invocation; the alternative is an on-disk cache, which
 * reintroduces exactly the staleness this removes. */
static cJSON *g_cli_manifest;
static int g_cli_manifest_fetched;

/* Last-known catalogue on disk, so `aimee <cmd> --help` still answers when the
 * server is unreachable.
 *
 * This is deliberately NOT a general staleness cache -- the whole point of
 * serving the manifest is that the client stops holding a stale copy of what the
 * server can do. It exists because help must work offline: build-integrity
 * asserts "server-routed provider help is client-side", and moving the
 * catalogue to the server broke `provider --help` and `identity snapshot --help`
 * for anyone whose server is down. A command that cannot run without a server
 * can still be EXPLAINED without one.
 *
 * A live fetch always wins and always overwrites this; the cache is read only
 * after a fetch has failed, and the reader is told the answer is cached. Keyed
 * by endpoint so pointing the client at a different server never shows the
 * previous server's commands. */
static void manifest_cache_path(char *out, size_t cap, const char *endpoint)
{
   const char *home = aimee_home();
   if (!home || !home[0])
   {
      out[0] = '\0';
      return;
   }
   /* FNV-1a over the endpoint: short, stable, and no crypto dependency in the
    * thin client for what is only a filename. */
   /* uint64_t, not unsigned long: that is 32 bits on Windows (LLP64), where the
    * 64-bit FNV offset basis truncates and -Werror=overflow rejects it. */
   uint64_t h = 1469598103934665603ULL;
   for (const char *q = endpoint ? endpoint : ""; *q; q++)
   {
      h ^= (unsigned char)*q;
      h *= 1099511628211ULL;
   }
   if ((size_t)snprintf(out, cap, "%s/cli-manifest-%016llx.json", home, (unsigned long long)h) >=
       cap)
      out[0] = '\0';
}

static void manifest_cache_store(const char *endpoint, const cJSON *doc)
{
   char path[1024];
   manifest_cache_path(path, sizeof(path), endpoint);
   if (!path[0] || !doc)
      return;
   char *text = cJSON_PrintUnformatted(doc);
   if (!text)
      return;
   /* Best effort: a catalogue we could not cache costs offline help, never
    * correctness, so a failure here is silent rather than a warning on every
    * successful command. */
   FILE *f = fopen(path, "w");
   if (f)
   {
      fputs(text, f);
      fclose(f);
      (void)chmod(path, 0600);
   }
   free(text);
}

static cJSON *manifest_cache_load(const char *endpoint)
{
   char path[1024];
   manifest_cache_path(path, sizeof(path), endpoint);
   if (!path[0])
      return NULL;
   FILE *f = fopen(path, "r");
   if (!f)
      return NULL;
   char *buf = NULL;
   size_t len = 0, cap = 0;
   for (;;)
   {
      if (len + 4096 + 1 > cap)
      {
         size_t grown = cap ? cap * 2 : 8192;
         char *nb = realloc(buf, grown);
         if (!nb)
         {
            free(buf);
            fclose(f);
            return NULL;
         }
         buf = nb;
         cap = grown;
      }
      size_t got = fread(buf + len, 1, 4096, f);
      len += got;
      if (got < 4096)
         break;
      if (len > (1u << 20)) /* a catalogue this large is not one we wrote */
      {
         free(buf);
         fclose(f);
         return NULL;
      }
   }
   fclose(f);
   if (!buf)
      return NULL;
   buf[len] = '\0';
   cJSON *doc = cJSON_Parse(buf);
   free(buf);
   return doc;
}

static int manifest_cache_ttl_secs(void)
{
   const char *disable = getenv("AIMEE_CLIENT_CACHE");
   if (disable &&
       (strcmp(disable, "0") == 0 || strcmp(disable, "off") == 0 || strcmp(disable, "false") == 0))
      return 0;
   const char *raw = getenv("AIMEE_MANIFEST_CACHE_TTL_SECS");
   if (raw && raw[0])
   {
      char *end = NULL;
      long v = strtol(raw, &end, 10);
      if (end && *end == '\0' && v >= 0 && v <= 86400)
         return (int)v;
   }
   return 600;
}

static cJSON *manifest_cache_load_if_fresh(const char *endpoint, int max_age_secs)
{
#if defined(_WIN32) || defined(_WIN64)
   (void)endpoint;
   (void)max_age_secs;
   return NULL;
#else
   if (max_age_secs <= 0)
      return NULL;
   char path[1024];
   manifest_cache_path(path, sizeof(path), endpoint);
   if (!path[0])
      return NULL;
   struct stat st;
   if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
      return NULL;
   time_t now = time(NULL);
   if (now < st.st_mtime || (now - st.st_mtime) > (time_t)max_age_secs)
      return NULL;
   cJSON *doc = manifest_cache_load(endpoint);
   if (!doc)
      return NULL;
   cJSON *ver = cJSON_GetObjectItemCaseSensitive(doc, "manifest_version");
   if (!cJSON_IsNumber(ver) || (int)ver->valuedouble != 1)
   {
      cJSON_Delete(doc);
      return NULL;
   }
   return doc;
#endif
}

/* Fetch and validate the manifest document, or NULL when it could not be
 * fetched. Touches no cached state; cli_v1_manifest() owns that. */
static cJSON *cli_v1_manifest_fetch(void)
{
   char *remote = cli_v1_client_endpoint();
   if (!remote)
      return NULL; /* cli_v1_warn_no_endpoint() already covers "nothing configured" */
   if (!cli_native_bridge_enabled())
   {
      int ttl = manifest_cache_ttl_secs();
      cJSON *fresh = manifest_cache_load_if_fresh(remote, ttl);
      if (fresh)
      {
         free(remote);
         return fresh;
      }
   }
   char *bearer = cli_v1_client_bearer();
   int status = 0;
   cJSON *doc = cli_http_request(remote, "GET", "/v1/cli/manifest", NULL, bearer,
                                 CLIENT_DEFAULT_TIMEOUT_MS, &status);
   free(bearer);

   if (!doc || status < 200 || status >= 300)
   {
      cJSON_Delete(doc);
      /* Fall back to the last catalogue this endpoint gave us, so `--help` still
       * answers with the server down. Routing off a cached map is fine: a route
       * that no longer exists fails at the server with its own message, which is
       * strictly better than refusing to explain a command because the machine
       * that documents it is unreachable. */
      cJSON *cached = cli_native_bridge_enabled() ? NULL : manifest_cache_load(remote);
      if (cached)
      {
         free(remote);
         fprintf(stderr, "aimee: using the last known command list; the server did not "
                         "answer, so it may be out of date.\n");
         return cached;
      }
      free(remote);
      /* Say which failure class this is. status == 0 means the transport never
       * answered; 401/403 means this client's identity was refused; another 4xx
       * can mean the server predates the manifest route. */
      if (status == 0)
         fprintf(stderr, "aimee: cannot reach aimee-server to ask what commands it "
                         "has (GET /v1/cli/manifest).\n");
      else if (status == 401 || status == 403)
         fprintf(stderr,
                 "aimee: the server refused this client's identity "
                 "(GET /v1/cli/manifest -> %d). This is authorization, not version: "
                 "check `aimee remote status`, and re-enroll with `aimee remote enroll` "
                 "if the certificate is missing or no longer accepted.\n",
                 status);
      else
         fprintf(stderr,
                 "aimee: this server does not describe its commands "
                 "(GET /v1/cli/manifest -> %d); it is older than this client.\n",
                 status);
      return NULL;
   }
   cJSON *ver = cJSON_GetObjectItemCaseSensitive(doc, "manifest_version");
   if (!cJSON_IsNumber(ver) || (int)ver->valuedouble != 1)
   {
      /* Refuse to guess at rows whose shape is unknown. */
      fprintf(stderr,
              "aimee: this server speaks command-manifest v%d; this client speaks v1. "
              "Upgrade the client.\n",
              cJSON_IsNumber(ver) ? (int)ver->valuedouble : 0);
      cJSON_Delete(doc);
      free(remote);
      return NULL;
   }
   if (!cli_native_bridge_enabled())
      manifest_cache_store(remote, doc);
   free(remote);
   return doc;
}

/* The manifest document, or NULL when it could not be fetched. Fetched at most
 * once: every routed command calls through here, so an unconditional diagnostic
 * would print several times for a single failure. Locked, and marked fetched
 * only once the document is in place: the MCP bridge's watcher and request loop
 * both route through here, and a mark set before the GET returned gave the second
 * thread no manifest, so no route for mcp.call and a bogus "server unavailable". */
static pthread_mutex_t g_cli_manifest_lock = PTHREAD_MUTEX_INITIALIZER;

static const cJSON *cli_v1_manifest(void)
{
   pthread_mutex_lock(&g_cli_manifest_lock);
   if (!g_cli_manifest_fetched)
   {
      g_cli_manifest = cli_v1_manifest_fetch();
      g_cli_manifest_fetched = 1;
   }
   const cJSON *doc = g_cli_manifest;
   pthread_mutex_unlock(&g_cli_manifest_lock);
   return doc;
}

/* The command catalogue the server sent, or NULL when there is none (no server
 * configured, unreachable, or a server too old to send one). Callers render it;
 * they do not keep a copy. Borrowed — lives in the cached manifest. */
const cJSON *cli_v1_manifest_commands(void)
{
   const cJSON *doc = cli_v1_manifest();
   if (!doc)
      return NULL;
   const cJSON *cmds = cJSON_GetObjectItemCaseSensitive(doc, "commands");
   return cJSON_IsArray(cmds) ? cmds : NULL;
}

/* The dispatch rows the server sent (cmd/verb -> method), or NULL when there is
 * no catalogue. Borrowed -- lives in the cached manifest, which outlives every
 * lookup. */
const cJSON *cli_v1_manifest_dispatch(void)
{
   const cJSON *doc = cli_v1_manifest();
   if (!doc)
      return NULL;
   const cJSON *rows = cJSON_GetObjectItemCaseSensitive(doc, "dispatch");
   return cJSON_IsArray(rows) ? rows : NULL;
}

/* Does the server say this method's request body is empty?
 *
 * Only "args":"none" counts. An unknown or richer shape returns 0 so the
 * client's own marshaller decides, rather than this silently sending an empty
 * body for a command that needed arguments. */
int cli_v1_manifest_method_takes_no_args(const char *method)
{
   if (!method || !method[0])
      return 0;
   const cJSON *doc = cli_v1_manifest();
   if (!doc)
      return 0;
   const cJSON *rows = cJSON_GetObjectItemCaseSensitive(doc, "marshal");
   if (!cJSON_IsArray(rows))
      return 0;
   const cJSON *row = NULL;
   cJSON_ArrayForEach(row, rows)
   {
      const cJSON *m = cJSON_GetObjectItemCaseSensitive(row, "method");
      if (!cJSON_IsString(m) || strcmp(m->valuestring, method) != 0)
         continue;
      const cJSON *a = cJSON_GetObjectItemCaseSensitive(row, "args");
      return cJSON_IsString(a) && strcmp(a->valuestring, "none") == 0;
   }
   return 0;
}

/* The served argument spec for `method`, or NULL when the server sent none.
 *
 * The same `marshal` rows as above; the two are distinguished by what `args`
 * is. "none" means an empty body, an OBJECT means a spec describing how the
 * words after the command become fields. Anything else — a shape a newer
 * server sends and this client has no idea about — is NULL here, so the client
 * falls back to its compiled marshaller rather than acting on a row it only
 * half understands.
 *
 * Borrowed from the cached manifest, not copied: it lives as long as the
 * process, and the one caller reads it and builds immediately. */
const cJSON *cli_v1_manifest_argspec(const char *method)
{
   if (!method || !method[0])
      return NULL;
   const cJSON *doc = cli_v1_manifest();
   if (!doc)
      return NULL;
   const cJSON *rows = cJSON_GetObjectItemCaseSensitive(doc, "marshal");
   if (!cJSON_IsArray(rows))
      return NULL;
   const cJSON *row = NULL;
   cJSON_ArrayForEach(row, rows)
   {
      const cJSON *m = cJSON_GetObjectItemCaseSensitive(row, "method");
      if (!cJSON_IsString(m) || strcmp(m->valuestring, method) != 0)
         continue;
      const cJSON *a = cJSON_GetObjectItemCaseSensitive(row, "args");
      return cJSON_IsObject(a) ? a : NULL;
   }
   return NULL;
}

/* Test seam: install a manifest directly instead of fetching one. Unit tests
 * have no server to ask, and the mapping they used to assert (method -> path) is
 * the SERVER's property now — covered by server-api-conformance-check and by the
 * manifest itself. What still belongs to the client, and what this lets a test
 * exercise, is the lookup: the sync/async split, the verb, and an unknown method
 * resolving to nothing.
 *
 * This is not a way around the server. It installs an in-process table and is
 * called from tests only; every real invocation still fetches. Takes ownership. */
void cli_v1_manifest_set_for_test(cJSON *doc)
{
   pthread_mutex_lock(&g_cli_manifest_lock);
   cJSON_Delete(g_cli_manifest);
   g_cli_manifest = doc;
   g_cli_manifest_fetched = 1;
   pthread_mutex_unlock(&g_cli_manifest_lock);
}

void cli_v1_manifest_reset_for_test(void)
{
   pthread_mutex_lock(&g_cli_manifest_lock);
   cJSON_Delete(g_cli_manifest);
   g_cli_manifest = NULL;
   g_cli_manifest_fetched = 0;
   pthread_mutex_unlock(&g_cli_manifest_lock);
}

static int cli_v1_manifest_timeout_ms(const char *method)
{
   const cJSON *doc = cli_v1_manifest();
   const cJSON *routes = doc ? cJSON_GetObjectItemCaseSensitive(doc, "routes") : NULL;
   if (!cJSON_IsArray(routes) || !method || !method[0])
      return 0;
   const cJSON *row = NULL;
   cJSON_ArrayForEach(row, routes)
   {
      const cJSON *op = cJSON_GetObjectItemCaseSensitive(row, "op");
      const cJSON *t = cJSON_GetObjectItemCaseSensitive(row, "timeout_ms");
      if (cJSON_IsString(op) && strcmp(op->valuestring, method) == 0 && cJSON_IsNumber(t) &&
          t->valuedouble > 0)
         return (int)t->valuedouble;
   }
   return 0;
}

/* Look `method` up in the manifest. want_async selects between the queued
 * (run-handle) rows and the synchronous ones -- the same split the two generated
 * tables used to encode. Returned pointers live in the cached document. */
static const char *cli_v1_manifest_lookup(const char *method, const char **verb_out, int want_async)
{
   const cJSON *doc = cli_v1_manifest();
   if (!doc)
      return NULL;
   const cJSON *routes = cJSON_GetObjectItemCaseSensitive(doc, "routes");
   if (!cJSON_IsArray(routes))
      return NULL;
   const cJSON *row = NULL;
   cJSON_ArrayForEach(row, routes)
   {
      const cJSON *op = cJSON_GetObjectItemCaseSensitive(row, "op");
      if (!cJSON_IsString(op) || strcmp(op->valuestring, method) != 0)
         continue;
      int is_async = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(row, "async"));
      if (is_async != (want_async ? 1 : 0))
         continue;
      const cJSON *verb = cJSON_GetObjectItemCaseSensitive(row, "verb");
      const cJSON *path = cJSON_GetObjectItemCaseSensitive(row, "path");
      if (!cJSON_IsString(path))
         return NULL;
      if (verb_out && cJSON_IsString(verb))
         *verb_out = verb->valuestring;
      return path->valuestring;
   }
   return NULL;
}

/* First-class /v1 REST route resolvers — SHARED across POSIX and Windows so both
 * thin clients route a method to its dedicated dispatch-backed endpoint. Pure
 * string-map lookups (no platform deps).
 * The HTTP response is byte-identical to the NDJSON socket. Data-write routes
 * are denied on TCP unless aimee.api.remote_writes is data/full; privileged
 * exec/control routes require full. Both GET and POST routes carry the request
 * body — the server reads it via Content-Length regardless of verb — so
 * param-bearing GET reads (skill.list, work.list, …) keep their filters. */
const char *cli_v1_route_for_method(const char *method, const char **verb_out)
{
   if (verb_out)
      *verb_out = "POST";
   if (!method || !method[0])
      return NULL;
   /* Bespoke-but-dispatch-compatible routes the generator can't auto-detect:
    * the server handler is custom but still echoes the raw dispatch response
    * (e.g. ws_dispatch_args -> loopback_rpc for workspace.add). */
   static const struct
   {
      const char *method;
      const char *verb;
      const char *path;
   } bespoke[] = {
       {"workspace.add", "POST", "/v1/workspaces"},
       /* The mirror tier's client-diff upload. Without this mapping the client
        * resolves no route and ships nothing, so a remote server reconstructs a
        * clean checkout at head and silently drops every uncommitted change. */
       {"workspace.mirror-sync", "POST", "/v1/workspace/mirror-sync"},
       /* Detached-workspace runner reverse channel (aimee workspace serve); the
        * REST twins return the same {ok, have_op, op?} / {ok} as the NDJSON ops. */
       {"runner.poll", "POST", "/v1/runner/poll"},
       {"runner.respond", "POST", "/v1/runner/respond"},
       /* Custom-handler routes whose response still matches the dispatch method. */
       {"kb.search", "POST", "/v1/kb/search"},
       /* Write-tier grant administration. Bespoke handlers, so the generator cannot see
        * them; POST on all three because the thin client marshals flags into a body. The
        * server refuses these over TCP (v1_route_requires_uds), so a remote endpoint fails
        * there rather than here. */
       /* Same route as list: `show` is that listing filtered to one subject, so the row shape
        * has one definition. Only the METHOD differs, so the marshaller can require a
        * subject — without that separation, `show` with no subject silently lists everything. */
       {"kb.health", "GET", "/v1/kb/status"},
       {"kb.ingest.status", "GET", "/v1/kb/ingest/status"},
       {"kb.status", "GET", "/v1/kb/status"},
       {"kb.curator", "GET", "/v1/kb/curator"},
       {"memory.recall", "POST", "/v1/memory/recall"},
       {"rules.list", "GET", "/v1/rules"},
       {"notes.list", "GET", "/v1/notes"},
       {"notes.search", "POST", "/v1/notes/search"},
       {"doctor.forensics", "GET", "/v1/server/forensics"},
   };
   for (size_t i = 0; i < sizeof(bespoke) / sizeof(bespoke[0]); i++)
   {
      if (strcmp(method, bespoke[i].method) == 0)
      {
         if (verb_out)
            *verb_out = bespoke[i].verb;
         return bespoke[i].path;
      }
   }
   return cli_v1_manifest_lookup(method, verb_out, 0 /* synchronous rows */);
}

/* {id}-bearing /v1 routes: PREFIX{id}SUFFIX (e.g. /v1/workspaces/{path},
 * /v1/sessions/{id}/attach, /v1/sessions/{id}/primary). Returns the static
 * prefix and fills the verb, the suffix after {id}, and the request field that
 * carries the id ("session_id"; NULL means the first positional arg). NULL = not
 * a path-id route. Dispatch-backed responses, so they parse like the socket. */
const char *cli_v1_pathid_route_for_method(const char *method, const char **verb_out,
                                           const char **suffix_out, const char **id_field_out)
{
   if (verb_out)
      *verb_out = "GET";
   if (suffix_out)
      *suffix_out = "";
   if (id_field_out)
      *id_field_out = NULL;
   if (!method || !method[0])
      return NULL;
   static const struct
   {
      const char *method;
      const char *verb;
      const char *prefix;
      const char *suffix;
      const char *id_field;
   } map[] = {
       {"workspace.get", "GET", "/v1/workspaces/", "", NULL},
       {"workspace.remove", "DELETE", "/v1/workspaces/", "", NULL},
       {"session.attach", "POST", "/v1/sessions/", "/attach", "session_id"},
       {"session.detach", "POST", "/v1/sessions/", "/detach", "session_id"},
       {"primary.get", "GET", "/v1/sessions/", "/primary", "session_id"},
       {"primary.set", "POST", "/v1/sessions/", "/primary", "session_id"},
       {"primary.clear", "DELETE", "/v1/sessions/", "/primary", "session_id"},
   };
   for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
   {
      if (strcmp(method, map[i].method) == 0)
      {
         if (verb_out)
            *verb_out = map[i].verb;
         if (suffix_out)
            *suffix_out = map[i].suffix;
         if (id_field_out)
            *id_field_out = map[i].id_field;
         return map[i].prefix;
      }
   }
   return NULL;
}

/* Build the full {id}-bearing URL for `method` into buf (PREFIX + pct(id) +
 * SUFFIX), returning buf and the verb, or NULL if `method` is not a path-id
 * route or its id (req's id_field, else the first positional arg) is missing or
 * too long. */
static const char *cli_v1_pathid_build(const char *method, cJSON *req, char *buf, size_t cap,
                                       const char **verb_out)
{
   const char *suffix = NULL;
   const char *id_field = NULL;
   const char *prefix = cli_v1_pathid_route_for_method(method, verb_out, &suffix, &id_field);
   if (!prefix)
      return NULL;
   const char *id = NULL;
   if (id_field)
   {
      cJSON *f = cJSON_GetObjectItemCaseSensitive(req, id_field);
      id = (cJSON_IsString(f) && f->valuestring) ? f->valuestring : NULL;
   }
   else
   {
      cJSON *aarr = cJSON_GetObjectItemCaseSensitive(req, "args");
      cJSON *a0 = cJSON_IsArray(aarr) ? cJSON_GetArrayItem(aarr, 0) : NULL;
      id = (cJSON_IsString(a0) && a0->valuestring) ? a0->valuestring : NULL;
   }
   if (!id || !id[0])
      return NULL;
   char enc[1024];
   if (cli_v1_pct_encode(id, enc, sizeof(enc)) != 0)
      return NULL;
   if (snprintf(buf, cap, "%s%s%s", prefix, enc, suffix) >= (int)cap)
      return NULL;
   return buf;
}

/* cli_v1_async_route_for_method: a queued (rh_dispatch_op_async) route. POSTing
 * returns a run handle to poll at GET /v1/runs/{id}. NULL = not async. */
const char *cli_v1_async_route_for_method(const char *method, const char **verb_out)
{
   if (verb_out)
      *verb_out = "POST";
   if (!method || !method[0])
      return NULL;
   return cli_v1_manifest_lookup(method, verb_out, 1 /* queued/run-handle rows */);
}

/* cli_v1_send: one /v1 request over the active transport — a remote endpoint
 * (cli_http_request), the co-located local UDS (cli_v1_http_request), or the
 * Windows remote client (aimee_client_request) — returning the parsed JSON
 * response (caller frees) or NULL on a transport error. Unifies the platform
 * branches so cli_v1_forward and the async poller share one code path. */
static cJSON *cli_v1_send(const char *remote, const char *bearer, const char *verb,
                          const char *path, const char *body, int timeout_ms, int *status_out)
{
   int status = 0;
   cJSON *resp = NULL;
#if !defined(_WIN32) && !defined(_WIN64)
   /* Remote-only topology: aimee is a thin client against a remote aimee-server
    * and there is NEVER a co-located one. A NULL endpoint used to fall back to
    * <aimee_home>/aimee-http.sock, which silently bound the client to whichever
    * server happened to be running on the same box. That is worse than an
    * outage: a misconfigured or unreachable remote presented as a WORKING tool
    * reading the WRONG machine's state, and every answer it gave was confidently
    * about the wrong host. No endpoint, no request — the caller reports it. */
   if (remote)
      resp = cli_http_request(remote, verb, path, body, bearer, timeout_ms, &status);
#else
   (void)remote;
   (void)bearer;
   (void)timeout_ms;
   char *r = aimee_client_request(verb, path, body, &status);
   if (r)
   {
      /* Parse the body whatever the status, as the POSIX branch above does. The
       * server states WHY it refused in the body of its 4xx ({"status":"error",
       * "message":...}), and the caller already renders that. Gating the parse on
       * 2xx threw those bodies away and left resp==NULL, which the caller can only
       * report as "could not reach the aimee-server /v1 endpoint (is the server
       * running?)" -- so on Windows an authorization refusal was indistinguishable
       * from an outage, and sent users to debug a server that had just answered.
       * A non-JSON body still parses to NULL and falls through as before. */
      resp = !strncmp(path, "/v1/memory/", 11) ? json_wire_parse_exact_integers(r) : cJSON_Parse(r);
      free(r);
   }
#endif
   if (status_out)
      *status_out = status;
   return resp;
}

static void cli_v1_print_json_response(cJSON *resp)
{
   char *str = cJSON_PrintUnformatted(resp);
   if (str)
   {
      puts(str);
      free(str);
   }
}

static int cli_v1_response_is_error(cJSON *resp, int http_status)
{
   if (!resp)
      return 0;
   if (http_status >= 400)
      return 1;
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (cJSON_IsString(status) && strcmp(status->valuestring, "error") == 0)
      return 1;
   return cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(resp, "error"));
}

/* Extract the most specific cause carried by a terminal failed op-run. The
 * returned pointer is owned by result/snapshot and remains valid until those
 * objects are deleted. Kept separate so every error-envelope shape has a small
 * regression-testable contract. */
const char *cli_v1_run_failure_reason(cJSON *result, cJSON *snapshot)
{
   if (result)
   {
      cJSON *error = cJSON_GetObjectItemCaseSensitive(result, "error");
      if (cJSON_IsString(error) && error->valuestring[0])
         return error->valuestring;
      if (cJSON_IsObject(error))
      {
         cJSON *message = cJSON_GetObjectItemCaseSensitive(error, "message");
         if (cJSON_IsString(message) && message->valuestring[0])
            return message->valuestring;
      }

      /* Dispatch handlers commonly return the ordinary error envelope
       * {"status":"error","message":"..."}. The op-run worker correctly
       * marks that as failed, so preserve the handler's useful cause. */
      cJSON *result_status = cJSON_GetObjectItemCaseSensitive(result, "status");
      cJSON *result_message = cJSON_GetObjectItemCaseSensitive(result, "message");
      if (cJSON_IsString(result_status) && strcmp(result_status->valuestring, "error") == 0 &&
          cJSON_IsString(result_message) && result_message->valuestring[0])
         return result_message->valuestring;
   }

   if (snapshot)
   {
      cJSON *error = cJSON_GetObjectItemCaseSensitive(snapshot, "error");
      if (cJSON_IsString(error) && error->valuestring[0])
         return error->valuestring;
      if (cJSON_IsObject(error))
      {
         cJSON *message = cJSON_GetObjectItemCaseSensitive(error, "message");
         if (cJSON_IsString(message) && message->valuestring[0])
            return message->valuestring;
      }
      cJSON *message = cJSON_GetObjectItemCaseSensitive(snapshot, "message");
      if (cJSON_IsString(message) && message->valuestring[0])
         return message->valuestring;
   }
   return NULL;
}

/* A terminal async run may carry far more than its error string. Roundtable
 * failures, for example, retain per-seat failure categories and deadline state.
 * Preserve an object result intact and add the dispatch error markers needed by
 * cli_v1_forward; synthesize the legacy object envelope only when the run did
 * not record a structured result. Takes ownership of result. May return NULL on
 * allocation failure; cli_v1_forward rejects a NULL response before calling the
 * response finisher. */
static cJSON *cli_v1_failed_run_response(cJSON *result, cJSON *snapshot)
{
   const char *why = cli_v1_run_failure_reason(result, snapshot);
   char msg[320];
   if (why)
      snprintf(msg, sizeof(msg), "%s", why);
   else
   {
      cJSON *status = snapshot ? cJSON_GetObjectItemCaseSensitive(snapshot, "status") : NULL;
      const char *status_name =
          cJSON_IsString(status) && status->valuestring[0] ? status->valuestring : "failed";
      snprintf(msg, sizeof(msg), "run %s with no result", status_name);
   }

   if (cJSON_IsObject(result))
   {
      cJSON *status = cJSON_GetObjectItemCaseSensitive(result, "status");
      if (!cJSON_IsString(status) || strcmp(status->valuestring, "error") != 0)
      {
         cJSON_DeleteItemFromObjectCaseSensitive(result, "status");
         cJSON_AddStringToObject(result, "status", "error");
      }
      if (!cJSON_GetObjectItemCaseSensitive(result, "message"))
         cJSON_AddStringToObject(result, "message", msg);
      return result;
   }

   cJSON *env = cJSON_CreateObject();
   cJSON *err = env ? cJSON_AddObjectToObject(env, "error") : NULL;
   if (err)
   {
      cJSON_AddStringToObject(err, "message", msg);
      cJSON_AddStringToObject(err, "type", "run_failed");
   }
   cJSON_Delete(result);
   return env;
}

/* cli_v1_run_and_poll: POST an async (rh_dispatch_op_async) route, then poll
 * GET /v1/runs/{id} until the run is terminal and return its `result` — the raw
 * dispatch payload, matching the synchronous dispatch response shape, so the
 * CLI's response handling is unchanged. Caller frees. */
static cJSON *cli_v1_run_and_poll(const char *remote, const char *bearer, const char *verb,
                                  const char *path, const char *body, int timeout_ms)
{
   int status = 0;
   cJSON *queued = cli_v1_send(remote, bearer, verb, path, body, 30000, &status);
   if (!queued)
      return NULL;
   cJSON *idj = cJSON_GetObjectItemCaseSensitive(queued, "id");
   if (!cJSON_IsString(idj) || !idj->valuestring || !idj->valuestring[0])
      return queued; /* not a run handle (e.g. a synchronous error body) — surface it */
   char runpath[160];
   /* run ids are oprun_<digits>_<digits>: URL-safe, no percent-encoding needed. */
   snprintf(runpath, sizeof(runpath), "/v1/runs/%s", idj->valuestring);
   cJSON_Delete(queued);

   /* Bound the WALL CLOCK, not the sum of the sleeps.
    *
    * `waited += step_ms` counted only the 500ms pause while each poll below can
    * itself block for its own timeout. A server that accepts the poll and then
    * goes quiet cost 15.5s of real time per iteration and credited 0.5s of it,
    * so a declared 300000ms budget could run for 600 iterations x 15.5s -- over
    * two and a half HOURS. A timeout that overruns by two orders of magnitude
    * is indistinguishable from a hang, and was read as one.
    *
    * Two parts, and both are needed: measure elapsed against a monotonic
    * deadline, and give each poll only the time that is actually LEFT, so a
    * single stalled request cannot overshoot the budget on its own. */
   const long long deadline_ms = timeout_ms > 0 ? util_now_ms() + timeout_ms : 0;
   const int step_ms = 500;
   /* A long remote run (delegate ensembles, kb.build, index.scan, …) polls for many
    * minutes. A single transient poll failure — a TLS/connection blip while the run
    * is still progressing server-side — must NOT abandon it; that surfaced as the
    * misleading "could not reach the /v1 endpoint" on long roundtables. Tolerate a
    * bounded run of CONSECUTIVE poll failures (reset on any success) before giving
    * up, so a momentary blip is ridden out instead of failing the whole run. */
   int consec_fail = 0;
   const int max_consec_fail = 20;
   for (;;)
   {
      /* Never hand a single poll more time than the whole call has left. */
      int poll_ms = 15000;
      if (deadline_ms)
      {
         long long left = deadline_ms - util_now_ms();
         if (left <= 0)
            return NULL;
         if (left < poll_ms)
            poll_ms = (int)left;
      }
      cJSON *snap = cli_v1_send(remote, bearer, "GET", runpath, NULL, poll_ms, &status);
      if (!snap)
      {
         if (++consec_fail > max_consec_fail)
            return NULL;
      }
      else
      {
         consec_fail = 0;
         cJSON *st = cJSON_GetObjectItemCaseSensitive(snap, "status");
         if (cJSON_IsString(st) &&
             (strcmp(st->valuestring, "completed") == 0 || strcmp(st->valuestring, "failed") == 0 ||
              strcmp(st->valuestring, "cancelled") == 0 ||
              strcmp(st->valuestring, "incomplete") == 0))
         {
            int ok = strcmp(st->valuestring, "completed") == 0;
            cJSON *result = cJSON_DetachItemFromObjectCaseSensitive(snap, "result");
            if (ok && result)
            {
               cJSON_Delete(snap);
               return result;
            }
            /* Failed, cancelled and incomplete runs, and completed operations
             * with no result, must surface the recorded failure instead of an
             * empty object that printers would mistake for success. */
            /* A failed run usually carries its reason inside `result` (e.g.
             * {"result":{"error":"rpc produced no response"}}), so look there first. */
            cJSON *env = cli_v1_failed_run_response(result, snap);
            cJSON_Delete(snap);
            return env;
         }
         cJSON_Delete(snap);
      }
      if (deadline_ms && util_now_ms() >= deadline_ms)
         return NULL;
      cli_v1_sleep_ms(step_ms);
   }
}

/* --- Thin-client workspace push (detached-workspace ingestion) ---------------
 *
 * When a thin client talks to a remote aimee-server over TCP, the server cannot
 * see this host's filesystem. So `aimee workspace add <path>` resolves the path
 * locally, registers it as a `detached` workspace (server stores it verbatim and
 * skips its own scan), then pushes the file contents itself to
 * POST /v1/index/ingest. `aimee index scan` re-pushes. The collector is POSIX
 * only, so these helpers are no-ops on Windows (the reverse-channel serve path
 * still works there; client-push indexing does not). */
#if defined(AIMEE_POSIX)
static int g_cli_ws_json_output;

int cli_ws_output_quiet_bind(int quiet)
{
   int previous = g_cli_ws_json_output;
   g_cli_ws_json_output = quiet != 0;
   return previous;
}

/* Pull the human-readable message out of an {"error":...} envelope (object or
 * string form); returns NULL when there is no error. */
static const char *cli_ws_err_message(cJSON *resp)
{
   if (!resp)
      return NULL;
   cJSON *err = cJSON_GetObjectItemCaseSensitive(resp, "error");
   if (cJSON_IsString(err))
      return err->valuestring;
   if (cJSON_IsObject(err))
   {
      cJSON *m = cJSON_GetObjectItemCaseSensitive(err, "message");
      if (cJSON_IsString(m))
         return m->valuestring;
      return "error";
   }
   /* Dispatch-error envelope: {"status":"error","message":"..."} (e.g. an op-run
    * that failed with PAYLOAD_TOO_LARGE). Without this the failure has no "error"
    * key and would be silently counted as success. */
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (cJSON_IsString(status) && strcmp(status->valuestring, "error") == 0)
   {
      cJSON *m = cJSON_GetObjectItemCaseSensitive(resp, "message");
      return (cJSON_IsString(m) && m->valuestring) ? m->valuestring : "error";
   }
   return NULL;
}

/* Collect <abs_root>'s source files locally and publish one complete manifest
 * through /v1/index/ingest, blocking on each op-run. Size-bounded stage
 * requests remain private until seal atomically replaces the prior manifest. */

/* Per-batch content budget. Batching bounds client memory and keeps each
 * relayed request under the 1 MB body cap of pre-KB_HTTP_BODY_MAX aimee-kb
 * images (the server relays each batch on to kb); JSON escaping inflates the
 * wire body above the raw content total, so budget well under 1 MB. */
#define CLI_INGEST_BATCH_BYTES (600 * 1024)

/* POST one complete-scan phase for project `name`/`root`, polling the async
 * op-run to completion. A non-NULL batch is adopted/freed. */
static int cli_ws_ingest_phase(const char *remote, const char *bearer, const char *name,
                               const char *root, const char *branch, const char *phase,
                               const char *scan_id, int expected_files, cJSON *batch)
{
   cJSON *body = cJSON_CreateObject();
   if (!body)
   {
      cJSON_Delete(batch);
      return 1;
   }
   cJSON_AddStringToObject(body, "name", name);
   cJSON_AddStringToObject(body, "root", root);
   if (branch && branch[0])
   {
      cJSON_AddStringToObject(body, "branch", branch);
      cJSON_AddStringToObject(body, "default_branch", branch);
   }
   cJSON_AddStringToObject(body, "phase", phase);
   cJSON_AddStringToObject(body, "scan_id", scan_id);
   if (strcmp(phase, "seal") == 0)
      cJSON_AddNumberToObject(body, "expected_files", expected_files);
   if (batch)
      cJSON_AddItemToObject(body, "files", batch); /* adopt */
   char *body_json = cJSON_PrintUnformatted(body);
   cJSON_Delete(body);
   if (!body_json)
      return 1;

   /* The server's seal request uses the same scan bound. Give the outer async
    * operation one additional minute to publish and relay its terminal result. */
   int poll_timeout_ms = aimee_kb_index_scan_timeout_ms() + 60 * 1000;
   cJSON *resp =
       cli_v1_run_and_poll(remote, bearer, "POST", "/v1/index/ingest", body_json, poll_timeout_ms);
   free(body_json);
   if (!resp)
      return 1;
   const char *err = cli_ws_err_message(resp);
   const char *reason = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp, "reason"));
   int rc = err ? 1 : 0;
   if (err && reason && strcmp(reason, "busy") == 0)
      rc = 2; /* another client holds the scan; the caller reports it */
   else if (err)
      fprintf(stderr, "aimee: index ingest %s failed: %s\n", phase, err);
   cJSON_Delete(resp);
   return rc;
}

/* Streaming ingest state: code_collect_files_cb hands us one file at a time and
 * we accumulate them into byte-bounded batches, pushing (and freeing) each batch
 * the moment it fills. This keeps memory to ~one batch regardless of tree size,
 * so there is no file-count cap — an arbitrarily large workspace ingests fully. */
typedef struct
{
   const char *remote;
   const char *bearer;
   const char *base;
   const char *abs_root;
   const char *branch;
   char scan_id[97];
   cJSON *batch; /* current open batch, or NULL */
   size_t batch_bytes;
   int pushed;
   int failed;
   int batches;
   int oom; /* could not allocate a batch array */
} ws_ingest_ctx_t;

/* Stage the current batch (cli_ws_ingest_phase adopts/frees it) and reset. */
static void ws_ingest_flush(ws_ingest_ctx_t *s)
{
   if (!s->batch)
      return;
   int have = cJSON_GetArraySize(s->batch);
   if (have == 0 || s->failed)
   {
      /* Nothing to send, or the scan already failed and will be aborted. */
      cJSON_Delete(s->batch);
   }
   else
   {
      int batch_no = s->batches + 1;
      int batch_ok = cli_ws_ingest_phase(s->remote, s->bearer, s->base, s->abs_root, s->branch,
                                         "stage", s->scan_id, 0, s->batch) == 0;
      if (batch_ok)
         s->pushed += have;
      else
         s->failed += have;
      s->batches++;
      if (!g_cli_ws_json_output)
         fprintf(stderr, "index upload: batch %d %s (%d file%s; %d uploaded total)\n", batch_no,
                 batch_ok ? "complete" : "failed", have, have == 1 ? "" : "s", s->pushed);
   }
   s->batch = NULL;
   s->batch_bytes = 0;
}

static int ws_ingest_collect_cb(const char *rel_path, const char *content, void *ctx)
{
   ws_ingest_ctx_t *s = (ws_ingest_ctx_t *)ctx;
   /* One failed batch dooms the scan (it is aborted, never sealed). Stop the
    * walk instead of uploading every remaining batch into a dead scan. */
   if (s->failed)
      return 1;
   size_t flen = strlen(content) + strlen(rel_path) + 64;

   if (s->batch && cJSON_GetArraySize(s->batch) > 0 &&
       s->batch_bytes + flen > CLI_INGEST_BATCH_BYTES)
   {
      ws_ingest_flush(s);
      if (s->failed)
         return 1;
   }

   if (!s->batch)
   {
      s->batch = cJSON_CreateArray();
      if (!s->batch)
      {
         s->oom = 1;
         return 1; /* stop the walk */
      }
   }

   cJSON *entry = cJSON_CreateObject();
   if (!entry)
   {
      s->oom = 1;
      return 1; /* never seal an incomplete manifest */
   }
   cJSON_AddStringToObject(entry, "rel_path", rel_path);
   cJSON_AddStringToObject(entry, "content", content);
   cJSON_AddItemToArray(s->batch, entry);
   s->batch_bytes += flen;
   return 0;
}

static int cli_ws_ingest_root(const char *remote, const char *bearer, const char *abs_root)
{
   char ref[1024], branch[64];
   if (code_collect_check_remote_default_ref(abs_root, ref, sizeof(ref), branch, sizeof(branch),
                                             g_cli_ws_json_output) != 0)
      return 0;

   char project_name[128];
   if (cli_ws_project_identity(remote, bearer, abs_root, project_name, sizeof(project_name)))
   {
      fprintf(stderr, "aimee: cannot resolve canonical project identity for %s\n", abs_root);
      return 1;
   }

   if (!g_cli_ws_json_output)
      printf("indexing project: %s (remote ref: %s)\n", project_name, ref);

   ws_ingest_ctx_t s = {0};
   s.remote = remote;
   s.bearer = bearer;
   s.base = project_name;
   s.abs_root = abs_root;
   s.branch = branch;
   static atomic_ullong sequence = 0;
   /* The process id makes the id unique across processes started in the same
    * second: before, each had sequence 1 and so the same id, which the store
    * refuses as a reused scan. */
   snprintf(s.scan_id, sizeof(s.scan_id), "thin-%llu-%llu-%ld", (unsigned long long)time(NULL),
            (unsigned long long)atomic_fetch_add(&sequence, 1) + 1, (long)getpid());

   int begin =
       cli_ws_ingest_phase(remote, bearer, s.base, abs_root, branch, "begin", s.scan_id, 0, NULL);
   if (begin == 2)
   {
      fprintf(stderr,
              "aimee: '%s' is already being indexed by another session; it becomes available "
              "when that scan publishes\n",
              project_name);
      return 2;
   }
   if (begin != 0)
      return 1;

   if (code_collect_remote_default_cb(abs_root, ref, ws_ingest_collect_cb, &s) < 0)
      s.failed++;
   ws_ingest_flush(&s); /* flush the trailing partial batch */

   if (s.failed || s.oom)
   {
      (void)cli_ws_ingest_phase(remote, bearer, s.base, abs_root, branch, "abort", s.scan_id, 0,
                                NULL);
      if (s.oom)
         fprintf(stderr, "aimee: out of memory building ingest batch for '%s'; scan aborted\n",
                 abs_root);
      if (!g_cli_ws_json_output)
         printf("ingested %d file(s) from %s (%d batch%s) — scan aborted\n", s.pushed, abs_root,
                s.batches, s.batches == 1 ? "" : "es");
      return 1;
   }
   if (cli_ws_ingest_phase(remote, bearer, s.base, abs_root, branch, "seal", s.scan_id, s.pushed,
                           NULL) != 0)
   {
      (void)cli_ws_ingest_phase(remote, bearer, s.base, abs_root, branch, "abort", s.scan_id, 0,
                                NULL);
      return 1;
   }
   if (!g_cli_ws_json_output)
      printf("ingested %d file(s) from %s (%d batch%s)\n", s.pushed, abs_root, s.batches,
             s.batches == 1 ? "" : "es");
   return 0;
}

typedef struct
{
   const char *remote;
   const char *bearer;
   int rc;
   int count;
} ws_tree_ctx_t;

static void ws_tree_ingest_cb(const char *repo_abs, void *ctx)
{
   ws_tree_ctx_t *t = (ws_tree_ctx_t *)ctx;
   if (cli_ws_ingest_root(t->remote, t->bearer, repo_abs) != 0)
      t->rc = 1;
   t->count++;
}

static int cli_ws_ingest_tree(const char *remote, const char *bearer, const char *abs_root)
{
   if (cli_ws_reject_hidden_root(abs_root))
      return 1;
   ws_tree_ctx_t t = {remote, bearer, 0, 0};
   code_collect_discover_repos(abs_root, ws_tree_ingest_cb, &t);
   if (t.count == 0)
      return cli_ws_ingest_root(remote, bearer, abs_root); /* no nested repo: ingest root itself */
   return t.rc;
}

int cli_workspace_add_remote(const char *path, int prepare, int json_output)
{
   (void)cli_ws_output_quiet_bind(json_output);
   if (!path || !path[0])
   {
      fprintf(stderr, "usage: aimee workspace %s <path>\n", prepare ? "prepare" : "add");
      return 1;
   }
   /* `--repo <url>` exists in the local (same-host) command but not here, and the
    * flag used to fall through to realpath() and come back as
    * "cannot resolve path '--repo' on this host" — which reads like a broken path
    * argument rather than an unsupported mode, and says nothing about what to do.
    * Cloning onto the server needs a browser login (the clone route is webchat-only),
    * so name that instead of letting the user debug a phantom path. */
   if (path[0] == '-')
   {
      fprintf(stderr,
              "aimee: `workspace add %s` is not available against a remote server.\n"
              "  Cloning a repo onto the server is a browser operation: open the web UI\n"
              "  and use the setup wizard's \"Workspaces & projects\" step.\n"
              "  From the CLI, `aimee workspace add <path>` registers a path on THIS host.\n",
              path);
      return 1;
   }
   char *abs = realpath(path, NULL);
   if (!abs)
   {
      fprintf(stderr, "aimee: workspace: cannot resolve path '%s' on this host\n", path);
      return 1;
   }
   if (cli_ws_reject_hidden_root(abs))
   {
      free(abs);
      return 1;
   }

   char *remote = cli_v1_client_endpoint();
   char *bearer = cli_v1_client_bearer();

   /* Register as detached so the server keeps the client path verbatim (no
    * server-side realpath) and skips its own filesystem scan. */
   cJSON *reg = cJSON_CreateObject();
   cJSON_AddStringToObject(reg, "root", abs);
   cJSON_AddStringToObject(reg, "provider", "detached");
   char *reg_json = cJSON_PrintUnformatted(reg);
   cJSON_Delete(reg);

   int status = 0;
   cJSON *rresp = cli_v1_send(remote, bearer, "POST", "/v1/workspaces", reg_json, 60000, &status);
   free(reg_json);

   const char *err = cli_ws_err_message(rresp);
   int already = (err && strstr(err, "already registered"));
   if ((!rresp || status < 200 || status >= 300) && !already)
   {
      fprintf(stderr, "aimee: workspace add failed (HTTP %d)%s%s\n", status, err ? ": " : "",
              err ? err : "");
      if (rresp)
         cJSON_Delete(rresp);
      free(abs);
      free(remote);
      free(bearer);
      return 1;
   }
   if (rresp)
      cJSON_Delete(rresp);
   if (!json_output)
   {
      printf("workspace registered: %s (detached)\n", abs);
      fflush(stdout);
   }

   int rc = cli_ws_ingest_tree(remote, bearer, abs);
   if (json_output)
   {
      cJSON *result = cJSON_CreateObject();
      cJSON_AddStringToObject(result, "path", abs);
      cJSON_AddStringToObject(result, "host_path", abs);
      cJSON_AddStringToObject(result, "index_root", abs);
      cJSON_AddStringToObject(result, "transport", "detached-upload");
      cJSON_AddStringToObject(result, "workspace_state", already ? "reused" : "registered");
      cJSON_AddBoolToObject(result, "ready", rc == 0);
      char *printed = cJSON_PrintUnformatted(result);
      cJSON_Delete(result);
      if (printed)
      {
         printf("%s\n", printed);
         free(printed);
      }
   }
   free(abs);
   free(remote);
   free(bearer);
   return rc;
}

int cli_index_scan_remote(int argc, char **argv)
{
   /* Positional args mirror `index scan [name] [root]`; flags (e.g. --force) are
    * ignored for the push path (a push is always a full re-collect). */
   const char *pos[2] = {NULL, NULL};
   int npos = 0;
   for (int i = 0; i < argc; i++)
   {
      if (argv[i] && argv[i][0] == '-')
         continue;
      if (npos < 2)
         pos[npos] = argv[i];
      npos++;
   }
   const char *root_arg = (npos >= 2) ? pos[1] : (npos == 1 ? pos[0] : NULL);

   char *remote = cli_v1_client_endpoint();
   char *bearer = cli_v1_client_bearer();
   int rc = 0;

   if (root_arg)
   {
      char *abs = realpath(root_arg, NULL);
      if (!abs)
      {
         fprintf(stderr, "aimee: index scan: cannot resolve path '%s' on this host\n", root_arg);
         free(remote);
         free(bearer);
         return 1;
      }
      rc = cli_ws_ingest_tree(remote, bearer, abs);
      free(abs);
      free(remote);
      free(bearer);
      return rc;
   }

   /* No path: re-ingest every detached workspace the server knows about. */
   int status = 0;
   cJSON *list = cli_v1_send(remote, bearer, "GET", "/v1/workspaces", NULL, 60000, &status);
   if (!list)
   {
      fprintf(stderr, "aimee: index scan: could not list workspaces (HTTP %d)\n", status);
      free(remote);
      free(bearer);
      return 1;
   }
   cJSON *arr = cJSON_GetObjectItemCaseSensitive(list, "workspaces");
   int any = 0;
   cJSON *w = NULL;
   cJSON_ArrayForEach(w, arr)
   {
      cJSON *prov = cJSON_GetObjectItemCaseSensitive(w, "provider");
      cJSON *p = cJSON_GetObjectItemCaseSensitive(w, "path");
      if (cJSON_IsString(prov) && strcmp(prov->valuestring, "detached") == 0 && cJSON_IsString(p) &&
          p->valuestring && p->valuestring[0])
      {
         any = 1;
         if (cli_ws_ingest_tree(remote, bearer, p->valuestring) != 0)
            rc = 1;
      }
   }
   cJSON_Delete(list);
   if (!any)
      printf("no detached workspaces to scan; add one with 'aimee workspace add <path>'\n");
   free(remote);
   free(bearer);
   return rc;
}

#else /* !AIMEE_POSIX */

int cli_workspace_add_remote(const char *path, int prepare, int json_output)
{
   (void)path;
   (void)prepare;
   (void)json_output;
   fprintf(stderr, "aimee: remote workspace add is not supported on this platform\n");
   return 1;
}

int cli_index_scan_remote(int argc, char **argv)
{
   (void)argc;
   (void)argv;
   fprintf(stderr, "aimee: remote index scan is not supported on this platform\n");
   return 1;
}

#endif /* AIMEE_POSIX */

/* Ship a workspace patch as a sequence of bounded requests.
 *
 * A working tree is not bounded by anything the transport can choose, so sending
 * the patch whole made the route unusable on any real checkout: one generated
 * file exceeds the request cap, and raising the cap only moves the number that
 * will be wrong next. The server reassembles by appending each chunk to the same
 * file, so the size that matters is the tree's, not a request's.
 *
 * `seq` 0 truncates server-side; only the final chunk carries the head, so a head
 * is never stored against a patch that is still arriving.
 *
 * An older server ignores both fields and writes every chunk whole, which would
 * leave the mirror holding the LAST chunk while looking complete. Two things
 * prevent that. The first response must acknowledge `chunked` before any later
 * chunk is sent; and chunk 0 deliberately carries NO patch data, so the worst an
 * old server can be left holding is an empty diff — a defined state (a clean
 * checkout at the recorded head), never a fragment of one. Patch data starts at
 * seq 1. */
static int cli_v1_mirror_sync_chunked(cJSON *req, int timeout, int json_output)
{
   cJSON *jdiff = cJSON_GetObjectItemCaseSensitive(req, "diff");
   const char *diff = cJSON_IsString(jdiff) ? jdiff->valuestring : "";
   size_t total = strlen(diff);

   /* Sized against the PER-METHOD limit, not the transport one: requests are
    * capped at SHTTP_MAX_BODY (4MB) by the listener and at MIRROR_SYNC_MAX_BODY
    * for this method, and the method limit binds. mirror_sync_next_slice cuts
    * each slice by its JSON-escaped size, so a newline- or quote-heavy patch
    * cannot push a chunk over it the way a raw-byte count could. Chunking means
    * the size of one request stops being a function of the size of the tree. */

   char *remote = cli_v1_client_endpoint();
   char *bearer = remote ? cli_v1_client_bearer() : NULL;

   cJSON *jhead = cJSON_GetObjectItemCaseSensitive(req, "head");
   /* Borrowed, not copied: `req` outlives this loop, and copying pulled
    * safe_strdup (util.o) into a TU whose test link line does not carry it. */
   const char *head = cJSON_IsString(jhead) ? jhead->valuestring : "";
   cJSON *jbranch = cJSON_GetObjectItemCaseSensitive(req, "branch");
   cJSON *jupstream = cJSON_GetObjectItemCaseSensitive(req, "upstream");
   const char *branch = cJSON_IsString(jbranch) ? jbranch->valuestring : "";
   const char *upstream = cJSON_IsString(jupstream) ? jupstream->valuestring : "";

   /* A transfer id keeps the server's cross-request assembly ownership explicit.
    * The server serializes transfers from their empty begin chunk through final
    * metadata publication; without an id it could not distinguish a delayed
    * continuation from a second client using the same workspace. */
   unsigned char transfer_random[16];
   char transfer[33];
   if (platform_random_bytes(transfer_random, sizeof(transfer_random)) != 0)
   {
      fprintf(stderr, "aimee: workspace mirror-sync: cannot create transfer id\n");
      free(remote);
      free(bearer);
      return 1;
   }
   static const char hex[] = "0123456789abcdef";
   for (size_t i = 0; i < sizeof(transfer_random); i++)
   {
      transfer[i * 2] = hex[transfer_random[i] >> 4];
      transfer[i * 2 + 1] = hex[transfer_random[i] & 0x0f];
   }
   transfer[32] = '\0';

   size_t sent = 0;
   int seq = 0, rc = 0;
   int data_chunks = mirror_sync_slice_count(diff, total);
   /* One empty begin chunk, then the data. A patch that fits in a single request
    * still uses the begin chunk: one extra tiny round trip buys the same
    * old-server safety on every sync rather than only on large ones. */
   int chunks = data_chunks + 1;

   for (;;)
   {
      int begin = (seq == 0);
      size_t n = begin ? 0 : mirror_sync_next_slice(diff + sent, total - sent);
      int final = !begin && (sent + n >= total);
      if (begin && total == 0)
         final = 1; /* nothing to ship: the begin chunk is the whole sync */

      cJSON *body = cJSON_CreateObject();
      cJSON_AddStringToObject(body, "method", "workspace.mirror-sync");
      cJSON *args = cJSON_CreateArray();
      cJSON *src_args = cJSON_GetObjectItemCaseSensitive(req, "args");
      cJSON *a = NULL;
      cJSON_ArrayForEach(a, src_args) if (cJSON_IsString(a))
          cJSON_AddItemToArray(args, cJSON_CreateString(a->valuestring));
      cJSON_AddItemToObject(body, "args", args);
      char *slice = (char *)malloc(n + 1);
      if (!slice)
      {
         cJSON_Delete(body);
         rc = 1;
         break;
      }
      memcpy(slice, diff + sent, n);
      slice[n] = '\0';
      cJSON_AddStringToObject(body, "diff", slice);
      free(slice);
      cJSON_AddNumberToObject(body, "seq", seq);
      cJSON_AddBoolToObject(body, "final", final);
      cJSON_AddStringToObject(body, "transfer", transfer);
      if (final && head[0])
         cJSON_AddStringToObject(body, "head", head);
      if (final && branch[0])
         cJSON_AddStringToObject(body, "branch", branch);
      if (final && upstream[0])
         cJSON_AddStringToObject(body, "upstream", upstream);

      char *wire = cJSON_PrintUnformatted(body);
      cJSON_Delete(body);
      if (!wire)
      {
         rc = 1;
         break;
      }
      int status = 0;
      cJSON *resp =
          cli_v1_send(remote, bearer, "POST", "/v1/workspace/mirror-sync", wire, timeout, &status);
      free(wire);
      if (!resp)
      {
         fprintf(stderr, "aimee: workspace mirror-sync: chunk %d of %d was not answered\n", seq + 1,
                 chunks);
         rc = 1;
         break;
      }
      /* The refusal envelope is {"status":"error","message":...}; an "error" key
       * only appears on some paths. Reading the wrong one made a server that had
       * answered clearly ("PAYLOAD_TOO_LARGE ...") fall through to the
       * capability message below and get reported as too old — a plain refusal
       * dressed up as a version problem. */
      cJSON *st = cJSON_GetObjectItemCaseSensitive(resp, "status");
      cJSON *err = cJSON_GetObjectItemCaseSensitive(resp, "error");
      int failed = (cJSON_IsString(st) && strcmp(st->valuestring, "error") == 0) || err != NULL;
      if (failed)
      {
         cJSON *m = cJSON_GetObjectItemCaseSensitive(resp, "message");
         if (!cJSON_IsString(m) && cJSON_IsObject(err))
            m = cJSON_GetObjectItemCaseSensitive(err, "message");
         if (!cJSON_IsString(m) && cJSON_IsString(err))
            m = err;
         fprintf(stderr, "aimee: workspace mirror-sync: chunk %d of %d refused: %s\n", seq + 1,
                 chunks, cJSON_IsString(m) ? m->valuestring : "rejected");
         cJSON_Delete(resp);
         rc = 1;
         break;
      }
      /* Refuse to keep going against a server that cannot reassemble: it would
       * accept every chunk and end up storing only the last one. */
      if (!final)
      {
         cJSON *ack = cJSON_GetObjectItemCaseSensitive(resp, "chunked");
         if (!cJSON_IsTrue(ack))
         {
            fprintf(stderr,
                    "aimee: workspace mirror-sync: this patch needs %d chunks but the server did "
                    "not acknowledge chunked sync, so the parts would overwrite each other and the "
                    "mirror would look complete while holding only the last one. Upgrade the "
                    "server, or sync a tree small enough for one request.\n",
                    chunks);
            cJSON_Delete(resp);
            rc = 1;
            break;
         }
      }
      cJSON_Delete(resp);

      sent += n;
      seq++;
      if (final)
         break;
   }

   free(remote);
   free(bearer);

   if (rc == 0 && !json_output)
      printf("workspace mirror-sync: shipped %zu byte(s) in %d chunk(s)\n", total, seq);
   return rc;
}

/* cli_v1_dispatch_local: dispatch a pre-marshalled {method, ...params} request to
 * its first-class /v1 route on the CONFIGURED REMOTE aimee-server. Callers
 * (chat, launch, mcp serve, hooks, triggers, gateway, workspace serve) reach the
 * dispatch surface via dedicated routes (async methods are polled to
 * completion). Returns the parsed response (caller frees) or NULL.
 *
 * The name is historical: this used to mean "over the co-located transport",
 * and it resolved no endpoint at all — it passed NULL to cli_v1_send, which
 * reached the local aimee-http.sock. In the only topology aimee supports there
 * is no server on this box, so every one of those callers was either failing or,
 * worse, answering from a stray local server. It now resolves the same remote
 * endpoint cli_v1_dispatch does. (Renaming it is a mechanical follow-up, kept
 * out of this commit so the behaviour change stands on its own.) */
static cJSON *cli_v1_dispatch_impl(cJSON *req, int timeout_ms, int warn_no_endpoint)
{
   if (!req)
      return NULL;
   cJSON *mj = cJSON_GetObjectItemCaseSensitive(req, "method");
   const char *method = (cJSON_IsString(mj) && mj->valuestring) ? mj->valuestring : NULL;
   if (!method)
      return NULL;
   if (timeout_ms <= 0)
      timeout_ms = cli_v1_manifest_timeout_ms(method);
   if (timeout_ms <= 0)
      timeout_ms = CLIENT_DEFAULT_TIMEOUT_MS;

   const char *async_verb = NULL, *rest_verb = NULL, *rest_path = NULL;
   const char *async_path = cli_v1_async_route_for_method(method, &async_verb);
   char pathid_buf[1100];
   if (!async_path)
      rest_path = cli_v1_pathid_build(method, req, pathid_buf, sizeof(pathid_buf), &rest_verb);
   if (!async_path && !rest_path)
      rest_path = cli_v1_route_for_method(method, &rest_verb);

   char *body = cJSON_PrintUnformatted(req);
   if (!body)
      return NULL;
   char *remote = cli_v1_client_endpoint();
   char *bearer = remote ? cli_v1_client_bearer() : NULL;
   cJSON *resp = NULL;
   int status = 0;
   if (!remote && warn_no_endpoint)
      cli_v1_warn_no_endpoint(method);
   else if ((remote || !warn_no_endpoint) && async_path)
      resp = cli_v1_run_and_poll(remote, bearer, async_verb, async_path, body, timeout_ms);
   else if ((remote || !warn_no_endpoint) && rest_path)
      resp = cli_v1_send(remote, bearer, rest_verb, rest_path, body, timeout_ms, &status);
   free(bearer);
   free(remote);
   free(body);
   return resp;
}

cJSON *cli_v1_dispatch_local(cJSON *req, int timeout_ms)
{
   return cli_v1_dispatch_impl(req, timeout_ms, 1);
}

cJSON *cli_v1_dispatch(cJSON *req, int timeout_ms)
{
   return cli_v1_dispatch_impl(req, timeout_ms, 0);
}

/* Finish one parsed /v1 response. Keeping ownership, classification, rendering,
 * and exit-code selection in one helper gives the CLI a single user-visible
 * contract and lets regression tests exercise the exact production path. resp is
 * consumed on every return. */
static int cli_v1_finish_response(const cli_v1_route_t *route, cJSON *resp, int http_status,
                                  int effective_json_output, int fwd_argc, char **fwd_argv)
{
   if (!resp)
   {
      fprintf(stderr, "aimee: server returned an empty response\n");
      return -1;
   }

   /* Protocol version mismatch -> fall back. */
   cJSON *err = cJSON_GetObjectItemCaseSensitive(resp, "error");
   if (cJSON_IsString(err) && strstr(err->valuestring, "protocol version"))
   {
      cJSON_Delete(resp);
      return -1;
   }

   /* JSON mode is a machine contract on failures too. Preserve the complete
    * server envelope before the text-mode branches extract and discard its
    * message. This is especially important for roundtable.review: a parked
    * degraded/deadline result carries participant_failures beside the error,
    * and `--json` previously threw those diagnostics away. */
   if (effective_json_output && cli_v1_response_is_error(resp, http_status))
   {
      cli_v1_print_json_response(resp);
      cJSON_Delete(resp);
      return 1;
   }

   /* Server-side error. */
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (cJSON_IsString(status) && strcmp(status->valuestring, "error") == 0)
   {
      cJSON *msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
      if (cJSON_IsString(msg) && msg->valuestring[0])
         fprintf(stderr, "aimee: %s\n  (via %s)\n", msg->valuestring,
                 aimee_client_transport_label());
      cJSON_Delete(resp);
      return 1;
   }

   /* REST error envelope: {"error":{"message":..,"type":..}}. The server emits
    * this on any non-2xx -- e.g. 403 permission_error when a write is attempted
    * over a read-only remote listener (aimee.api.remote_writes=off). It is NOT a
    * {"status":"error"} body, so without this the success pretty-printers below
    * would misreport a denied write as success (e.g. print "stored memory"). */
   if (cJSON_IsObject(err))
   {
      cJSON *emsg = cJSON_GetObjectItemCaseSensitive(err, "message");
      fprintf(stderr, "aimee: %s\n  (via %s)\n",
              (cJSON_IsString(emsg) && emsg->valuestring[0]) ? emsg->valuestring : "request failed",
              aimee_client_transport_label());
      cJSON_Delete(resp);
      return 1;
   }
   /* Any other non-2xx: never render it as success. Prefer a string error
    * envelope {"error":"<msg>"} -- the shape server_http.c's err_json() emits
    * (28+ routes: 502/503 backend-unavailable, "no such persona/agent", "attach
    * refused", ...) -- over the generic HTTP line, which drops the real reason.
    * Gated on http_status so a 2xx success that legitimately carries a top-level
    * "error" string (e.g. cron.run returns {status:ok,...,error:"<job stderr>"})
    * is NOT misreported as a failure. */
   if (http_status >= 400)
   {
      if (cJSON_IsString(err) && err->valuestring[0])
         fprintf(stderr, "aimee: %s\n  (via %s)\n", err->valuestring,
                 aimee_client_transport_label());
      else
         fprintf(stderr, "aimee: server returned HTTP %d for '%s'\n  (via %s)\n", http_status,
                 route->method, aimee_client_transport_label());
      cJSON_Delete(resp);
      return 1;
   }

   int exit_rc = 0;
   if (strcmp(route->method, "init.run") == 0)
   {
      cJSON *knowledge = cJSON_GetObjectItemCaseSensitive(resp, "knowledge_ready");
      if (!cJSON_IsTrue(knowledge))
         exit_rc = 1;
   }
   else if (strcmp(route->method, "git.verify") == 0 && git_verify_response_is_failure(resp))
   {
      exit_rc = 1;
   }
   else if (strcmp(route->method, "git.cli") == 0 && git_cli_response_is_failure(resp))
   {
      exit_rc = 1;
   }
   else if (strcmp(route->method, "model.probe") == 0)
   {
      exit_rc = cli_agent_probe_response_exit_code(resp, fwd_argc, fwd_argv);
   }
   else if ((strcmp(route->method, "index.investigate") == 0 ||
             strcmp(route->method, "index.hybrid") == 0) &&
            cli_index_investigate_response_is_failure(resp))
   {
      exit_rc = 1;
   }
   else if (strcmp(route->method, "roundtable.review") == 0 &&
            roundtable_review_response_is_failure(resp))
   {
      exit_rc = 1;
   }
   else if (strcmp(route->method, "skill.eval_exec") == 0)
   {
      cJSON *passed = cJSON_GetObjectItemCaseSensitive(resp, "passed");
      if (!cJSON_IsTrue(passed))
         exit_rc = 1;
   }

   if (!effective_json_output && strcmp(route->method, "delegate") == 0)
   {
      const char *output_path = delegate_output_path_from_args(fwd_argc, fwd_argv);
      if (output_path && output_path[0])
      {
         cJSON *r = cJSON_GetObjectItemCaseSensitive(resp, "response");
         if (!cJSON_IsString(r))
         {
            cJSON_Delete(resp);
            fprintf(stderr, "aimee: delegate returned no response to write\n");
            return 1;
         }
         if (write_delegate_output_file(output_path, r->valuestring) != 0)
         {
            cJSON_Delete(resp);
            fprintf(stderr, "aimee: cannot write to --output path: %s\n", output_path);
            return 1;
         }
         cJSON_Delete(resp);
         fprintf(stderr, "%s\n", output_path);
         return exit_rc;
      }
   }

   if (effective_json_output)
   {
      if (route->extract)
      {
         /* Extract named array from response. */
         cJSON *arr = cJSON_DetachItemFromObjectCaseSensitive(resp, route->extract);
         if (arr)
         {
            char *str = cJSON_PrintUnformatted(arr);
            if (str)
            {
               puts(str);
               free(str);
            }
            cJSON_Delete(arr);
         }
         cJSON_Delete(resp);
      }
      else
      {
         /* Successful JSON responses keep their payload but omit the transport
          * status marker. Error envelopes returned above are intentionally not
          * stripped: status/error/message are part of their machine contract. */
         if (strcmp(route->method, "skill.eval_exec") != 0)
            cJSON_DeleteItemFromObjectCaseSensitive(resp, "status");
         cli_v1_print_json_response(resp);
         cJSON_Delete(resp);
      }
   }
   else
   {
      print_text_output(route->method, resp);
      cJSON_Delete(resp);
   }

   return exit_rc;
}

/* --- Main /v1 forward function --- */

/* Methods that must not be dispatched until the operator has said yes.
 *
 * A LIST RATHER THAN A COLUMN in cli_command_routes: that table is built with positional
 * initializers and -Werror=missing-field-initializers, so a seventh field would mean
 * editing every one of its ~200 rows to add ", 0". The gate is worth more than the
 * adjacency.
 *
 * workspace.remove is here because it silently succeeded. Adding another destructive
 * method is one line, and cli_v1_confirm_or_refuse's caveat text is where anything
 * surprising about it belongs. */
static const char *const CLI_V1_CONFIRM_METHODS[] = {
    "workspace.remove",
    NULL,
};

/* Ask before doing something the operator cannot undo from the CLI.
 *
 * CLIENT-SIDE, because the server has no terminal to ask at: by the time a request
 * reaches /v1 the only options left are to do it or refuse it.
 *
 * Two ways through, mirroring `aimee kb reembed`, which is the existing precedent for
 * a gated mutation: --confirm (or --yes) for a script, or typing y at a prompt. With
 * neither a flag nor a terminal there is nobody to ask, so it refuses -- a cron job
 * that removes a workspace should have to say so.
 *
 * Returns 1 to proceed, 0 to abort. */
static int cli_v1_confirm_or_refuse(const char *method, int argc, char **argv)
{
   int gated = 0;
   for (size_t i = 0; CLI_V1_CONFIRM_METHODS[i] && !gated; i++)
      gated = strcmp(method, CLI_V1_CONFIRM_METHODS[i]) == 0;
   if (!gated)
      return 1;

   static const char *bool_flags[] = {"confirm", "yes", "json", NULL};
   cli_args_t opts;
   cli_args_parse(argc, argv, bool_flags, &opts);
   if (cli_args_get(&opts, "confirm") || cli_args_get(&opts, "yes"))
      return 1;

   /* The first positional is the thing being acted on, when there is one. */
   const char *target = NULL;
   for (int i = 0; i < argc; i++)
      if (argv[i] && argv[i][0] != '-')
      {
         target = argv[i];
         break;
      }

   /* Say what it does AND what it does not. `workspace remove` drops the
    * registration and leaves the indexed corpus searchable, which is the part an
    * operator is most likely to get wrong -- and did, in testing. */
   const char *caveat = strcmp(method, "workspace.remove") == 0
                            ? "  The indexed corpus is NOT deleted: documents stay in the "
                              "knowledge base and stay searchable.\n"
                            : "";

   if (!isatty(STDIN_FILENO))
   {
      fprintf(stderr,
              "aimee: %s needs confirmation and stdin is not a terminal.\n%s"
              "  Re-run with --confirm.\n",
              method, caveat);
      return 0;
   }

   fprintf(stderr, "%s", caveat);
   fprintf(stderr, "%s%s%s: proceed? [y/N] ", method, target ? " " : "", target ? target : "");
   fflush(stderr);
   char line[16] = "";
   if (!fgets(line, sizeof(line), stdin) || (line[0] != 'y' && line[0] != 'Y'))
   {
      fprintf(stderr, "Aborted.\n");
      return 0;
   }
   return 1;
}

static int (*git_runner_start)(const char *target);
static void (*git_runner_stop)(void);

void cli_v1_set_git_runner(int (*start)(const char *), void (*stop)(void))
{
   git_runner_start = start;
   git_runner_stop = stop;
}

int cli_v1_forward(const char *socket_path, const cli_v1_route_t *route, int json_output,
                   const char *json_fields, const char *response_profile, int argc, char **argv)
{
   (void)json_fields;
   (void)response_profile;

   if (!route || !route->method)
      return -1;
   (void)socket_path; /* strict /v1: local aimee-http.sock or a remote /v1 endpoint */

   /* Skip subcmd args consumed by the route match (1 for single, 2 for compound) */
   int fwd_argc = argc;
   char **fwd_argv = argv;
   for (int skip = route->skip_subcmd; skip > 0 && fwd_argc > 0; skip--)
   {
      fwd_argc--;
      fwd_argv++;
   }
   if (!cli_v1_confirm_or_refuse(route->method, fwd_argc, fwd_argv))
      return 2;

   int effective_json_output = json_output || cli_v1_args_request_json(fwd_argc, fwd_argv);

   cJSON *req = marshal_request(route->method, fwd_argc, fwd_argv);
   if (!req)
   {
      /* A marshalling failure means the arguments could not be turned into a request, so
       * NOTHING was sent. That used to exit 2 in total silence for every command in the CLI,
       * which reads as "it worked" to a script and as nothing at all to a person. A review
       * asked for a generic explanation and it belongs here rather than in each marshaller.
       *
       * Suppressed when the marshaller already printed something specific — a per-method
       * message is strictly better than this one, and two messages for one mistake is worse
       * than either alone. */
      if (!marshal_request_take_reported())
         fprintf(stderr,
                 "aimee: '%s' — arguments are missing or invalid, so no request was sent.\n"
                 "  Run 'aimee help' or the command with no arguments for its usage.\n",
                 route->method);
      return 2;
   }

   if (cli_native_bridge_enabled())
      return cli_native_bridge_forward(req, effective_json_output, fwd_argc, fwd_argv,
                                       cli_v1_finish_response);

   int timeout = route->timeout_ms > 0 ? route->timeout_ms : CLIENT_DEFAULT_TIMEOUT_MS;
   if (strcmp(route->method, "workspace.mirror-sync") == 0)
   {
      int rc = cli_v1_mirror_sync_chunked(req, timeout, effective_json_output);
      cJSON_Delete(req);
      return rc;
   }
   if (strcmp(route->method, "delegate") == 0)
   {
      int delegate_timeout = delegate_timeout_from_args(fwd_argc, fwd_argv);
      if (delegate_timeout > timeout)
         timeout = delegate_timeout < 2147480000 ? delegate_timeout + 5000 : delegate_timeout;
   }

   cJSON *resp = NULL;

   /* Resolve the method's first-class /v1 route. Strict /v1, no /v1/rpc bridge:
    * every dispatch method has a route (the generated sync map, the async set, the
    * {id}-path map, or the bespoke supplement), enforced by the cli-v1-routes +
    * v1-method-coverage gates. Async (rh_dispatch_op_async) methods return a run
    * handle the poller below drives to completion; sync routes echo the raw
    * dispatch response, so the post-processing is unchanged from the socket path. */
   /* Resolve by the method the request actually dispatches — the body's "method"
    * field, which marshalling may set to a server_method twin (e.g. `git verify`
    * dispatches as mcp.call) — not the CLI route name. */
   cJSON *bm = cJSON_GetObjectItemCaseSensitive(req, "method");
   const char *disp_method = (cJSON_IsString(bm) && bm->valuestring && bm->valuestring[0])
                                 ? bm->valuestring
                                 : route->method;
   const char *rest_verb = NULL;
   const char *rest_path = NULL;
   const char *async_verb = NULL;
   const char *async_path = cli_v1_async_route_for_method(disp_method, &async_verb);
   char pathid_buf[1100];
   if (!async_path)
      rest_path = cli_v1_pathid_build(disp_method, req, pathid_buf, sizeof(pathid_buf), &rest_verb);
   if (!async_path && !rest_path)
      rest_path = cli_v1_route_for_method(disp_method, &rest_verb);
   /* Whether the METHOD is a {id}-bearing route at all, independent of whether
    * this invocation supplied the id. Captured HERE, before the request tree is
    * freed: disp_method can point into `req` (bm->valuestring), so it dangles
    * once cJSON_Delete(req) runs and must not be dereferenced below. */
   const int is_pathid_route =
       cli_v1_pathid_route_for_method(disp_method, NULL, NULL, NULL) != NULL;

   /* Transport target: a configured remote /v1 endpoint ("tcp:host:port" /
    * "unix:path", authed by its bearer) reaches an aimee-server on another host;
    * otherwise the co-located server over the local aimee-http.sock. Windows is
    * always remote (resolved from --server / AIMEE_SERVER_URL inside cli_v1_send). */
   char *remote = cli_v1_client_endpoint();
   char *bearer = remote ? cli_v1_client_bearer() : NULL;
   /* Infer scope after marshalling; retain cwd for file requests. */
   char *worktree_root = cli_index_worktree_root(disp_method, req);
   if (worktree_root)
   {
      const char *list_verb = NULL;
      const char *list_path = cli_v1_route_for_method("index.list", &list_verb);
      int list_status = 0;
      cJSON *projects =
          list_path ? cli_v1_send(remote, bearer, list_verb, list_path, "{}", 5000, &list_status)
                    : NULL;
      if (list_status >= 200 && list_status < 300)
      {
         int registered = cli_index_apply_worktree_project(req, worktree_root, projects);
         (void)registered; /* Bootstrap is POSIX-only; scope forwarding is portable. */
#if defined(AIMEE_POSIX)
         /* Bootstrap direct CLI discovery through the existing bounded scan,
          * then resolve its registered name. Never treat a list outage as absence. */
         if (!registered && remote &&
             cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(projects, "projects")) &&
             !cJSON_GetObjectItemCaseSensitive(req, "project"))
         {
            cJSON_Delete(projects);
            projects = NULL;
            /* A first index uploads the whole tree (thousands of files can take
             * many minutes). Run it detached so discovery answers now instead of
             * holding the session; fall back to the blocking upload only when no
             * background job can be started. */
            int bootstrap = cli_index_bootstrap_detached(worktree_root);
            int ingest_rc = 1;
            if (bootstrap < 0)
            {
               int previous_json = cli_ws_output_quiet_bind(effective_json_output);
               ingest_rc = cli_ws_ingest_tree(remote, bearer, worktree_root);
               (void)cli_ws_output_quiet_bind(previous_json);
            }
            if (ingest_rc == 0)
            {
               projects =
                   cli_v1_send(remote, bearer, list_verb, list_path, "{}", 5000, &list_status);
               if (list_status >= 200 && list_status < 300)
                  cli_index_apply_worktree_project(req, worktree_root, projects);
            }
            if (!cJSON_GetObjectItemCaseSensitive(req, "project"))
            {
               if (bootstrap < 0)
                  fprintf(stderr,
                          "aimee: could not register the active repository for index "
                          "discovery: %s\n",
                          worktree_root);
               cJSON_Delete(projects);
               free(worktree_root);
               cJSON_Delete(req);
               free(bearer);
               free(remote);
               return 1;
            }
         }
#endif
      }
      cJSON_Delete(projects);
      free(worktree_root);
   }
   cli_v1_publish_delegate_source_for(route->method);
   int git_runner = 0;
   const char *git_tool = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(req, "tool"));
   if (git_tool && strncmp(git_tool, "git_", 4) == 0 && git_runner_start && git_runner_stop &&
       cli_v1_remote_endpoint_is_network())
   {
      cJSON *args = cJSON_GetObjectItemCaseSensitive(req, "arguments");
#if defined(AIMEE_POSIX)
      if (strcmp(git_tool, "git_clone") == 0 && cJSON_IsObject(args) &&
          cli_workspace_git_clone_prepare(args) != 0)
      {
         cJSON_Delete(req);
         free(bearer);
         free(remote);
         return 1;
      }
#endif
      const char *target = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
          args, strcmp(git_tool, "git_clone") == 0 ? "cwd" : "path"));
      if (!target || !target[0])
         target = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "cwd"));
      git_runner = git_runner_start(target);
      if (git_runner < 0)
      {
         fprintf(stderr, "aimee: could not start the detached workspace runner for this Git "
                         "command; no request was sent\n");
         cJSON_Delete(req);
         free(bearer);
         free(remote);
         return 1;
      }
   }
   char *http_body = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   int http_status = 0; /* last HTTP status from the REST send (0 for the async path) */

   if (http_body && async_path)
   {
      resp = cli_v1_run_and_poll(remote, bearer, async_verb, async_path, http_body, timeout);
   }
   else if (http_body && rest_path)
   {
      /* Send the marshalled body on every first-class route, GET included: the
       * server reads it via Content-Length regardless of verb (rh_dispatch_op), so
       * param-bearing GET reads and {id}-in-URL routes that also carry fields keep
       * them. Retry on transient unavailability (a server restart drops the
       * connection; a full compute queue returns {status:error,"compute queue
       * full"}) — both clear fast. */
      const char *body = http_body;
      /* A body over the listener's cap is dropped before it is ever parsed, so
       * the send returns nothing and the failure reads as "could not reach the
       * endpoint (is the server running?)" — pointing at a server that is up and
       * answering every other request. Measured on a real workspace:
       * `workspace mirror-sync` shipped 16.8MB (a repo with 247 untracked files)
       * against the 4MB cap and reported the server as unreachable.
       *
       * Refuse here instead, naming the two numbers, so the size is the finding
       * rather than something the operator has to infer. The roundtable review
       * path has its own larger cap and is checked against that one. */
      size_t body_len = body ? strlen(body) : 0;
      size_t body_cap = rest_path && strcmp(rest_path, "/v1/roundtable/review") == 0
                            ? (size_t)CLI_V1_MAX_ROUNDTABLE_BODY
                            : (size_t)CLI_V1_MAX_BODY;
      if (body_len > body_cap)
      {
         fprintf(stderr,
                 "aimee: '%s' request body is %zu bytes, over the %zu-byte limit the server "
                 "accepts, so it would be dropped before it was read. Reduce what the request "
                 "carries (for a workspace sync, untracked files dominate it) and retry.\n",
                 route->method, body_len, body_cap);
         free(http_body);
         free(bearer);
         free(remote);
         if (git_runner > 0)
            git_runner_stop();
         return -1;
      }
      static const int retry_delays_ms[] = {200, 500, 1000};
      const int max_retries = (int)(sizeof(retry_delays_ms) / sizeof(retry_delays_ms[0]));
      for (int attempt = 0; attempt <= max_retries; attempt++)
      {
         if (resp)
         {
            cJSON_Delete(resp);
            resp = NULL;
         }
         http_status = 0;
         resp = cli_v1_send(remote, bearer, rest_verb, rest_path, body, timeout, &http_status);
         if (resp)
         {
            cJSON *st = cJSON_GetObjectItemCaseSensitive(resp, "status");
            cJSON *msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
            int queue_full = http_status >= 200 && http_status < 300 && cJSON_IsString(st) &&
                             strcmp(st->valuestring, "error") == 0 && cJSON_IsString(msg) &&
                             strstr(msg->valuestring, "compute queue full");
            if (!queue_full || attempt == max_retries)
               break;
         }
         else if (http_status >= 200 && http_status < 500)
            break;
         if (attempt < max_retries)
            cli_v1_sleep_ms(retry_delays_ms[attempt]);
      }
   }
   else if (http_body)
   {
      /* Two different failures land here. A path-id route ({id}-bearing) whose id
       * is missing produced no path, which is a MISSING ARGUMENT, not a routing
       * gap: `aimee workspace get` with no path answered "'workspace.get' has no
       * /v1 route" while `aimee workspace get <path>` worked fine, sending the
       * user to look for a route that is present and correct. Ask
       * cli_v1_pathid_route_for_method() which case this is -- it reports whether
       * the METHOD is a path-id route at all, independently of whether this
       * invocation supplied the id. */
      const int missing_arg = is_pathid_route;
      if (missing_arg)
         fprintf(stderr, "aimee: '%s' needs an argument (the id or path to act on)\n",
                 route->method);
      else
         /* Genuinely no first-class route — surface it rather than silently
          * dropping the command. This is a routing gap, not an unreachable
          * server, so return early instead of falling through to the misleading
          * "is the server running?" hint below. */
         fprintf(stderr, "aimee: '%s' has no /v1 route\n", route->method);
      free(http_body);
      free(bearer);
      free(remote);
      /* >= 0 means "handled, this is the exit code" and suppresses the caller's
       * "server /v1 request failed" line. A missing argument IS fully handled --
       * no request was ever attempted, so blaming the server on the next line is
       * doubly wrong. A real routing gap keeps returning -1 so that path is
       * unchanged. */
      if (git_runner > 0)
         git_runner_stop();
      return missing_arg ? 1 : -1;
   }

   if (git_runner > 0)
      git_runner_stop();
   free(http_body);
   free(bearer);
   free(remote);

   if (resp == NULL)
   {
      if (http_status != 0)
         fprintf(stderr,
                 "aimee: '%s' received HTTP %d with invalid or truncated JSON from aimee-server.\n",
                 route->method, http_status);
      else
         fprintf(stderr,
                 "aimee: '%s' could not reach the aimee-server /v1 endpoint (is the server "
                 "running? check aimee.api.client_endpoint / AIMEE_API_ENDPOINT for a remote "
                 "target).\n",
                 route->method);
      return -1;
   }

   return cli_v1_finish_response(route, resp, http_status, effective_json_output, fwd_argc,
                                 fwd_argv);
}
