/* server_main.c: aimee-server entry point -- socket lifecycle, signal handling */
#include <aimee/translation/codec_stdio.h>
#include <ouroboros/runtime.h>
#include <aimee/audit/instance_identity.h>
#include "aimee.h"
#include "server_code_index.h"
#include <aimee/tools/agent_tools.h>
#include "cli_client.h"
#include "commands.h"
#include "config.h"
#include "config_client.h"
#include "forge_app_token.h"
#include "modules/git/forge_credentials.h"
#include "modules/git/git_host_cred.h"
#include "modules/git/git_host_resolve.h"
#include "modules/git/git_forge_vault.h"
#include "modules/git/mcp_git.h"
#include <aimee/git/git_ops.h>
#include <aimee/benchmarks/module_api.h>
#include <aimee/roundtable/module_api.h>
#include "guardrails.h"
#include <aimee/workspace/workspace.h>
#include "kb_client_cache.h"
#include "kb_client_mtls.h"
#include "kb_client_ws.h"
#include "db1_client/db1.h"
#include "aimee/protocols/mcp/mcp_client_registry.h"
#include "server.h"
#include "server_compute_impl.h"
#include "server_http.h"
#include "server_chatlog_synth.h"
#include "server_kb_heartbeat.h"
#include "cli_session_pty.h"
#include "presence.h"
#include "turn_registry.h"
#include "server_native_delegate.h"
#include "events.h"
#include "agent_exec.h"
#include "log.h"
#include <aimee/audit/audit_action.h>
#include <aimee/audit/audit_worm.h>
#include <aimee/audit/audit_worm_chain.h>
#include "platform_path.h"
#include "platform_process.h"
#include "platform_random.h"
#include "shutdown_forensics.h"
#include "headers/server_cli_oauth.h"
#include "vault_content_privacy.h"
#include "vault_server_key.h"
#include "vault_service.h"          /* VAULT_SERVER_PRINCIPAL (rotation target) */
#include "vault_env_bootstrap.h"    /* first-boot credential env -> Vault */
#include "vault_config_bootstrap.h" /* legacy config credential -> Vault */
#include "vault_bootstrap_privilege.h"
#include "runtime_secret.h"       /* wipe Vault-sourced runtime cache at exit */
#include "vault_audit_bridge.h"   /* route vault credential-access events onto the audit bus */
#include "sandbox_audit_bridge.h" /* route sandbox degraded-isolation events onto the audit bus */
#include "memory_audit_bridge.h"  /* route server-side memory mutations onto the audit bus */
#include "tool_completion_audit_bridge.h" /* route tool-dispatch outcomes onto the audit bus */
#include "turn_integrity_audit_bridge.h"  /* route turn-contract observations onto the audit bus */
#include "obs_bus_adapter.h"              /* bind shared bus events to server-owned durable sinks */
#include "module_routing_adapter.h"       /* route selection through the local routing process */
#include "module_stage_adapters.h"        /* process-owned stage decisions */
#include "osv_check.h"
#include "tool_args_coerce.h"
#include "tool_schema_sanitizer.h"
#include "sweep.h"
#include "cJSON.h"
#include "mono_time.h"
#include <aimee/tools/osv_api.h>
#include <aimee/tools/schema_api.h>
#include <aimee/git/module_api.h>
#include <aimee/workspace/module_api.h>
#include <aimee/skills/module_api.h>
#include <aimee/learning/module_api.h>
#include <aimee/delegates/sweep_api.h>
#include <aimee/audit/obs_bus.h>
#include <aimee/audit/audit_replay.h> /* --audit-replay: inspect a governed-action capture file */
#include <signal.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif

/* Platform-specific server helpers (posix/server_main.c) */
void platform_server_redirect_stderr(FILE *log_fp);
void platform_server_install_signals(void (*handler)(int));
int platform_server_service_dispatch(const char *socket_path, log_level_t log_level,
                                     int (*run_server_fn)(const char *, log_level_t));

static server_ctx_t g_ctx;

/* Unified-presence outbound delivery: route a presence event (e.g. a delegate
 * completion) to a surface's persistent messaging target by reusing the
 * existing typed notify path (ntfy / local); any other platform fails. */
static int presence_deliver_via_notify(const delivery_target_t *target, const char *text,
                                       void *user)
{
   (void)user;
   if (!target)
      return -1;
   notify_target_t nt;
   memset(&nt, 0, sizeof(nt));
   nt.is_delivery = 1;
   nt.target = *target;
   return notify_deliver_target(&nt, "delegate_done", text);
}

/* Delegate OSV target inference to the Go tools module (stage 4 / kind 6916). */
static int server_osv_infer_via_tools_module(int argc, const char *const argv[], osv_target_t *out,
                                             int *matched)
{
   if (!argv || argc <= 0 || !out || !matched)
      return -1;
   *matched = 0;
   cJSON *req = cJSON_CreateObject();
   cJSON *arr = req ? cJSON_AddArrayToObject(req, "argv") : NULL;
   if (!req || !arr)
   {
      cJSON_Delete(req);
      return -1;
   }
   cJSON_AddNumberToObject(req, "version", 1);
   cJSON_AddStringToObject(req, "op", "infer_target");
   for (int i = 0; i < argc; i++)
      cJSON_AddItemToArray(arr, cJSON_CreateString(argv[i] ? argv[i] : ""));
   char *wire = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!wire)
      return -1;

   char reply[2048];
   uint32_t rlen = 0;
   uint64_t deadline = aimee_monotonic_ns() + 2000000000ULL;
   ouro_module_call_result_t rc = obs_bus_module_call(
       AIMEE_TOOLS_EVENT_OSV_CHECK, AIMEE_TOOLS_STAGE_OSV_CHECK, 0, deadline, wire,
       (uint32_t)strlen(wire), reply, sizeof(reply) - 1, &rlen, NULL, NULL);
   free(wire);
   if (rc != OURO_MODULE_CALL_OK || rlen == 0)
      return -1;
   reply[rlen] = '\0';
   cJSON *resp = cJSON_Parse(reply);
   if (!resp)
      return -1;
   const cJSON *m = cJSON_GetObjectItemCaseSensitive(resp, "matched");
   const cJSON *tgt = cJSON_GetObjectItemCaseSensitive(resp, "target");
   if (cJSON_IsTrue(m) && cJSON_IsObject(tgt))
   {
      const char *eco = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tgt, "ecosystem"));
      const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tgt, "name"));
      const char *ver = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tgt, "version"));
      if (eco && eco[0] && name && name[0])
      {
         memset(out, 0, sizeof(*out));
         snprintf(out->ecosystem, sizeof(out->ecosystem), "%s", eco);
         snprintf(out->name, sizeof(out->name), "%s", name);
         if (ver && ver[0])
            snprintf(out->version, sizeof(out->version), "%s", ver);
         *matched = 1;
      }
   }
   cJSON_Delete(resp);
   return 0;
}

/* Shared JSON call helper for Go tools module pure-transform stages. */
static cJSON *server_tools_module_json_extract(uint32_t event_kind, uint32_t stage_id, cJSON *req,
                                               const char *reply_field, size_t reply_cap)
{
   if (!req)
      return NULL;
   char *wire = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!wire)
      return NULL;

   char *reply = malloc(reply_cap);
   if (!reply)
   {
      free(wire);
      return NULL;
   }
   uint32_t rlen = 0;
   uint64_t deadline = aimee_monotonic_ns() + 2000000000ULL;
   ouro_module_call_result_t rc =
       obs_bus_module_call(event_kind, stage_id, 0, deadline, wire, (uint32_t)strlen(wire), reply,
                           (uint32_t)(reply_cap - 1), &rlen, NULL, NULL);
   free(wire);
   if (rc != OURO_MODULE_CALL_OK || rlen == 0)
   {
      free(reply);
      return NULL;
   }
   reply[rlen] = '\0';
   cJSON *resp = cJSON_Parse(reply);
   free(reply);
   if (!resp)
      return NULL;
   cJSON *out = cJSON_DetachItemFromObjectCaseSensitive(resp, reply_field);
   cJSON_Delete(resp);
   return out;
}

/* Delegate provider tool-schema sanitization to Go tools stage 5 (kind 6917). */
static cJSON *server_schema_sanitize_via_tools_module(const char *provider_name,
                                                      const cJSON *original_schema)
{
   if (!provider_name || !provider_name[0] || !original_schema)
      return NULL;
   if (!obs_bus_module_available(AIMEE_TOOLS_EVENT_SCHEMA_SANITIZE))
      return NULL;
   cJSON *req = cJSON_CreateObject();
   cJSON *dup = req ? cJSON_Duplicate(original_schema, 1) : NULL;
   if (!req || !dup)
   {
      cJSON_Delete(req);
      cJSON_Delete(dup);
      return NULL;
   }
   cJSON_AddNumberToObject(req, "version", 1);
   cJSON_AddStringToObject(req, "provider", provider_name);
   cJSON_AddItemToObject(req, "schema", dup);
   return server_tools_module_json_extract(AIMEE_TOOLS_EVENT_SCHEMA_SANITIZE,
                                           AIMEE_TOOLS_STAGE_SCHEMA_SANITIZE, req, "schema", 65536);
}

/* Delegate tool-argument canonicalization to Go tools stage 6 (kind 6918). */
static cJSON *server_args_canonicalize_via_tools_module(const cJSON *declared_schema,
                                                        const cJSON *raw_args)
{
   if (!raw_args || !cJSON_IsObject(raw_args))
      return NULL;
   if (!obs_bus_module_available(AIMEE_TOOLS_EVENT_ARGS_CANONICALIZE))
      return NULL;
   cJSON *req = cJSON_CreateObject();
   cJSON *args_dup = req ? cJSON_Duplicate(raw_args, 1) : NULL;
   if (!req || !args_dup)
   {
      cJSON_Delete(req);
      cJSON_Delete(args_dup);
      return NULL;
   }
   cJSON_AddNumberToObject(req, "version", 1);
   if (declared_schema && cJSON_IsObject(declared_schema))
   {
      cJSON *schema_dup = cJSON_Duplicate(declared_schema, 1);
      if (!schema_dup)
      {
         cJSON_Delete(args_dup);
         cJSON_Delete(req);
         return NULL;
      }
      cJSON_AddItemToObject(req, "schema", schema_dup);
   }
   cJSON_AddItemToObject(req, "args", args_dup);
   return server_tools_module_json_extract(AIMEE_TOOLS_EVENT_ARGS_CANONICALIZE,
                                           AIMEE_TOOLS_STAGE_ARGS_CANONICALIZE, req, "args",
                                           131072);
}

/* Shared helper for synchronous JSON request/reply calls to a Go module stage. */
static int server_bus_json_call(uint32_t event_kind, uint32_t stage_id, const char *req_json,
                                uint32_t reply_cap, char **resp_json_out)
{
   if (!req_json || !resp_json_out || reply_cap < 2u)
      return -1;
   *resp_json_out = NULL;
   if (!obs_bus_module_available(event_kind))
      return -1;
   size_t req_len = strlen(req_json);
   char *reply = malloc((size_t)reply_cap);
   if (!reply)
      return -1;
   uint32_t reply_len = 0;
   uint64_t deadline = aimee_monotonic_ns() + 2000000000ULL;
   ouro_module_call_result_t r =
       obs_bus_module_call(event_kind, stage_id, 0, deadline, req_json, (uint32_t)req_len, reply,
                           reply_cap - 1u, &reply_len, NULL, NULL);
   if (r != OURO_MODULE_CALL_OK || reply_len == 0)
   {
      free(reply);
      return -1;
   }
   reply[reply_len] = '\0';
   *resp_json_out = reply;
   return 0;
}

/* Delegate incremental verify step selection to Go git stage 8 (kind 7432). */
static int server_verify_select_via_git_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_GIT_EVENT_VERIFY_SELECT, AIMEE_GIT_STAGE_VERIFY_SELECT,
                               req_json, 65536u, resp_json_out);
}

/* Delegate project.yaml verify config parsing to Go git stage 9 (kind 7433). */
static int server_verify_config_parse_via_git_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_GIT_EVENT_VERIFY_CFG_PARSE, AIMEE_GIT_STAGE_VERIFY_CFG_PARSE,
                               req_json, 65536u, resp_json_out);
}

/* Delegate workspace manifest YAML parsing to Go workspace stage 4 (kind 7172). */
static int server_manifest_parse_via_workspace_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_WORKSPACE_EVENT_MANIFEST_PARSE,
                               AIMEE_WORKSPACE_STAGE_MANIFEST_PARSE, req_json, 65536u,
                               resp_json_out);
}

/* Delegate skill frontmatter/content linting to Go skills stage 3 (kind 7683). */
static int server_skill_lint_via_skills_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_SKILLS_EVENT_LINT, AIMEE_SKILLS_STAGE_LINT, req_json, 65536u,
                               resp_json_out);
}

/* Delegate skill compliance eval fixture scoring to Go skills stage 4 (kind 7684). */
static int server_skill_eval_via_skills_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_SKILLS_EVENT_EVAL, AIMEE_SKILLS_STAGE_EVAL, req_json, 65536u,
                               resp_json_out);
}

/* Delegate skill body poison check to Go skills stage 5 (kind 7685). */
static int server_skill_poison_via_skills_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_SKILLS_EVENT_POISON, AIMEE_SKILLS_STAGE_POISON, req_json,
                               16384u, resp_json_out);
}

/* Delegate benchmark ablation preset resolution to Go benchmarks stage 3 (kind 10499). */
static int server_ablation_via_benchmarks_module(const uint8_t *req, size_t req_len, uint8_t *resp,
                                                 size_t resp_cap, size_t *resp_len)
{
   if (!req || !resp || !resp_len || !obs_bus_module_available(AIMEE_BENCHMARKS_EVENT_ABLATION))
      return -1;
   uint32_t got = 0;
   uint64_t deadline = aimee_monotonic_ns() + 2000000000ULL;
   ouro_module_call_result_t rc = obs_bus_module_call(
       AIMEE_BENCHMARKS_EVENT_ABLATION, AIMEE_BENCHMARKS_STAGE_ABLATION, 0, deadline, req,
       (uint32_t)req_len, resp, (uint32_t)resp_cap, &got, NULL, NULL);
   if (rc != OURO_MODULE_CALL_OK)
      return -1;
   *resp_len = (size_t)got;
   return 0;
}

/* Delegate learning eval synthesis to Go learning stage 4 (kind 6148). */
static int server_eval_synthesis_via_learning_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_LEARNING_EVENT_EVAL_SYNTHESIS,
                               AIMEE_LEARNING_STAGE_EVAL_SYNTHESIS, req_json, 65536u,
                               resp_json_out);
}

/* Delegate learning ablation attribution to Go learning stage 5 (kind 6149). */
static int server_attribution_via_learning_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_LEARNING_EVENT_ATTRIBUTION, AIMEE_LEARNING_STAGE_ATTRIBUTION,
                               req_json, 65536u, resp_json_out);
}

/* Delegate learning approach tokenization/signature/overlap to Go learning stage 6 (kind 6150). */
static int server_approach_via_learning_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_LEARNING_EVENT_APPROACH, AIMEE_LEARNING_STAGE_APPROACH,
                               req_json, 16384u, resp_json_out);
}

/* Delegate roundtable preset validation to Go roundtable stage 5 (kind 9477). */
static int server_preset_validate_via_roundtable_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_ROUNDTABLE_EVENT_PRESET_VALIDATE,
                               AIMEE_ROUNDTABLE_STAGE_PRESET_VALIDATE, req_json, 65536u,
                               resp_json_out);
}

/* Delegate roundtable capture parsing to Go roundtable stage 6 (kind 9478). */
static int server_capture_parse_via_roundtable_module(const char *req_json, char **resp_json_out)
{
   return server_bus_json_call(AIMEE_ROUNDTABLE_EVENT_CAPTURE_PARSE,
                               AIMEE_ROUNDTABLE_STAGE_CAPTURE_PARSE, req_json, 65536u,
                               resp_json_out);
}

/* Delegate deterministic sweep scoring to Go delegates stage 26 (kind 6682). */
static int server_sweep_score_via_delegates_module(const sweep_edges_t *e,
                                                   const sweep_score_cfg_t *cfg,
                                                   sweep_rank_t *rank_out, char *reason,
                                                   size_t rcap)
{
   if (!e || !cfg || !rank_out || !obs_bus_module_available(AIMEE_DELEGATES_EVENT_SWEEP_EVAL))
      return -1;
   cJSON *req = cJSON_CreateObject();
   cJSON *callers = req ? cJSON_AddArrayToObject(req, "callers") : NULL;
   cJSON *scfg = req ? cJSON_AddObjectToObject(req, "score_cfg") : NULL;
   if (!req || !callers || !scfg)
   {
      cJSON_Delete(req);
      return -1;
   }
   cJSON_AddNumberToObject(req, "version", 1);
   cJSON_AddStringToObject(req, "op", "score");
   cJSON_AddNumberToObject(req, "blast_deps", e->shared_state);
   cJSON_AddNumberToObject(scfg, "min_callers", cfg->min_callers);
   cJSON_AddNumberToObject(scfg, "min_distinct_files", cfg->min_distinct_files);
   cJSON_AddNumberToObject(scfg, "shared_state_tolerance", cfg->shared_state_tolerance);
   for (int i = 0; i < e->caller_count; i++)
   {
      cJSON *hit = cJSON_CreateObject();
      char fp[32];
      char cn[32];
      int fidx = (e->distinct_files > 0) ? (i % e->distinct_files) : 0;
      snprintf(fp, sizeof(fp), "f%d.c", fidx);
      if (e->common_caller)
         snprintf(cn, sizeof(cn), "common");
      else
         snprintf(cn, sizeof(cn), "fn%d", i);
      cJSON_AddStringToObject(hit, "file_path", fp);
      cJSON_AddStringToObject(hit, "caller", cn);
      cJSON_AddItemToArray(callers, hit);
   }
   char *wire = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!wire)
      return -1;

   char reply[2048];
   uint32_t rlen = 0;
   uint64_t deadline = aimee_monotonic_ns() + 2000000000ULL;
   ouro_module_call_result_t rc = obs_bus_module_call(
       AIMEE_DELEGATES_EVENT_SWEEP_EVAL, AIMEE_DELEGATES_STAGE_SWEEP_EVAL, 0, deadline, wire,
       (uint32_t)strlen(wire), reply, sizeof(reply) - 1, &rlen, NULL, NULL);
   free(wire);
   if (rc != OURO_MODULE_CALL_OK || rlen == 0)
      return -1;
   reply[rlen] = '\0';
   cJSON *resp = cJSON_Parse(reply);
   if (!resp)
      return -1;
   const char *rk = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp, "rank"));
   const char *rs = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp, "reason"));
   if (!rk || !rk[0])
   {
      cJSON_Delete(resp);
      return -1;
   }
   if (strcmp(rk, "strong") == 0)
      *rank_out = SWEEP_STRONG;
   else if (strcmp(rk, "worth") == 0)
      *rank_out = SWEEP_WORTH;
   else
      *rank_out = SWEEP_REJECT;
   if (reason && rcap > 0)
      snprintf(reason, rcap, "%s", rs ? rs : "");
   cJSON_Delete(resp);
   return 0;
}

/* The process-wide server context, for first-class /v1 route handlers that
 * dispatch through server_dispatch() in-process. */
server_ctx_t *server_active_ctx(void)
{
   return &g_ctx;
}

static int startup_notify_fd(void)
{
   const char *env = getenv("AIMEE_SERVER_STARTUP_FD");
   if (!env || !env[0])
      return -1;
   int fd = atoi(env);
   return fd >= 0 ? fd : -1;
}

static void startup_notify(int fd, const char *message)
{
   /* stderr as well as the pipe, and BEFORE it: the pipe exists only when a
      service manager started us, so a foreground run -- a container that execs
      the binary, a developer, a test rig -- got the exit code and nothing else.
      A daemon that refuses to start owes the operator the reason wherever they
      are watching from. */
   if (message && message[0])
      (void)fputs(message, stderr);
   if (fd < 0)
      return;
   if (message && message[0])
      (void)write(fd, message, strlen(message));
   close(fd);
}

/* Set by SIGHUP (async-signal-safe: just a flag); the server main loop observes it and calls
 * config_reload() off the signal path (config_reload takes a mutex / does I/O). */
volatile sig_atomic_t g_config_reload_requested = 0;

static void signal_handler_info(int sig, siginfo_t *info, void *ucontext)
{
   (void)ucontext;
#ifdef SIGHUP
   if (sig == SIGHUP)
   {
      g_config_reload_requested = 1; /* reload config, NOT shut down */
      server_park_wake();
      return;
   }
#endif
   (void)shutdown_forensics_record_signal("server", sig, info, g_ctx.start_time,
                                          g_ctx.active_sessions, 0, g_ctx.session_threads);
   g_ctx.running = 0;
   server_park_wake();
}

static void install_signal_handlers(void)
{
   struct sigaction sa;
   memset(&sa, 0, sizeof(sa));
   sa.sa_sigaction = signal_handler_info;
   sigemptyset(&sa.sa_mask);
   sa.sa_flags = SA_SIGINFO;
   sigaction(SIGTERM, &sa, NULL);
   sigaction(SIGINT, &sa, NULL);
#ifdef SIGHUP
   sigaction(SIGHUP, &sa, NULL);
#endif
   signal(SIGPIPE, SIG_IGN);
}

static int run_server(const char *socket_path, log_level_t log_level)
{
   int notify_fd = startup_notify_fd();

   /* Redirect stderr to log file so server messages never leak to the user's
    * terminal -- regardless of how the server was started. */
   {
      char log_path[4096];
      snprintf(log_path, sizeof(log_path), "%s/server.log", config_default_dir());
      FILE *log_fp = fopen(log_path, "a");
      if (log_fp)
      {
         setvbuf(log_fp, NULL, _IOLBF, 0);
         platform_server_redirect_stderr(log_fp);
         fclose(log_fp);
         /* stderr is now this file, so it is ours to bound. Only registered
          * here: the CLI's stderr is the user's terminal. */
         log_set_rotating_sink(log_path);
      }
   }

   /* Initialize logging */
   log_init(log_level);
   if (audit_worm_runtime_supported() != 0)
   {
      startup_notify(notify_fd, "error: unsupported SQLite audit runtime\n");
      return 1;
   }
   audit_log_open();

   /* The SQLite WORM ledger is an admission boundary, not a health warning.
    * Verify it before the durable bus sink, configuration module, sockets, or
    * listeners can accept work. A fresh home creates an empty GREEN ledger; an
    * intact non-empty ledger receives a startup checkpoint; any chain, MAC, or
    * storage failure rejects startup. */
   {
      char worm_err[256] = "";
      if (audit_worm_startup_verify(worm_err, sizeof(worm_err), NULL, NULL) != 0)
      {
         startup_notify(notify_fd, "error: SQLite WORM startup verification failed\n");
         aimee_log(LOG_ERROR, "audit.worm", "server startup rejected: %s",
                   worm_err[0] ? worm_err : "verification failure");
         audit_worm_close();
         audit_log_close();
         return 1;
      }
   }
   if (server_obs_bus_configure() != 0)
      LOG_WARN("obs_bus", "shared event bus was already started before server sink configuration");
   if (aimee_instance_ensure_identity(config_default_dir(), AIMEE_INSTANCE_SERVER,
                                      getenv("AIMEE_MODULE_RUNTIME_BIN")) != 0)
   {
      fprintf(stderr, "aimee: first-boot identity is unavailable or conflicts with server\n");
      return 1;
   }
   if (obs_bus_configure_daemon_module_runtime("server", config_default_dir()) != 0)
   {
      startup_notify(notify_fd, "error: invalid server module-bus path configuration\n");
      audit_log_close();
      return 1;
   }
   /* The config store is a required supervised process. Start the daemon bus
    * explicitly before any startup consumer asks for config, then give the
    * supervisor a bounded window to attach after it observes the socket. */
   if (obs_bus_start() != 0)
   {
      startup_notify(notify_fd, "error: module bus failed to start\n");
      audit_log_close();
      return 1;
   }
   unsigned char worm_key[32];
   char worm_key_id[17];
   if (audit_ensure_key() != 0 || audit_worm_chain_key_load(worm_key, worm_key_id) != 0 ||
       (config_audit_worm_enabled() &&
        audit_worm_append("system", "server", "server.startup", "aimee-server", "ok", "{}") != 0))
   {
      startup_notify(notify_fd, "error: required audit key/WORM store unavailable\n");
      audit_log_close();
      return 1;
   }
   if (vault_content_privacy_ready())
   {
      startup_notify(notify_fd, "error: private content custody unavailable\n");
      audit_log_close();
      return 1;
   }
   vault_audit_bridge_install();   /* route vault credential-access events onto the audit bus */
   sandbox_audit_bridge_install(); /* route sandbox degraded-isolation events onto the audit bus */
   memory_audit_bridge_install();  /* route server-side memory mutations onto the audit bus */
   tool_completion_audit_bridge_install(); /* route tool-dispatch outcomes onto the audit bus */
   turn_integrity_audit_bridge_install();  /* route turn-contract observations onto the audit bus */

   /* Credential env vars are deployment bootstrap transport (for example a
    * Kubernetes Secret), never runtime storage. Seal and unset them before any
    * config or subsystem can read the process environment. */
   if (vault_env_bootstrap_init() < 0)
   {
      startup_notify(notify_fd, "error: credential Vault bootstrap failed\n");
      audit_log_close();
      return 1;
   }
   if (vault_config_bootstrap_init() < 0)
   {
      startup_notify(notify_fd, "error: credential config Vault migration failed\n");
      audit_log_close();
      return 1;
   }
   (void)atexit(runtime_secret_clear);

   /* Activate the GitHub App installation-token provider for the server's forge
    * identity. Inert unless AIMEE_FORGE_APP_* is set (see forge_app_token.c). */
   forge_cred_register_app_token_provider(forge_app_token_configured, forge_app_token_get);
   forge_cred_register_static_token_provider(git_forge_vault_server_token);

   /* Wire the per-host git credential vault into the credential resolvers so git
    * clone/fetch/push/PR authenticate with the stored token for the repo's host
    * (git_host_resolve.c). Without this the per-host step is skipped. */
   git_host_resolve_register(git_host_cred_for_url);

   /* Wire the per-session worktree resolver so the webchat git surfaces (git panel
    * + editor) act on the SAME isolated worktree the session's agent edits, rather
    * than the shared project checkout (session_isolation_target, workspace.c). */
   git_ops_register_session_isolation(session_isolation_target);
   worktree_register_git_runner(mcp_git_run);

   /* Fail closed on an undeclared tool BEFORE serving anything. The
    * externalization gate consults the egress declaration registry, so a
    * built-in tool with no declaration would be an ungated egress path. Refusing
    * to start is the whole point: the alternative is a silent bypass that looks
    * healthy. Cheap (a few dozen string compares) and has no config dependency,
    * so it runs first. */
   {
      char egress_err[256] = "";
      if (agent_tools_validate_egress_table(egress_err, sizeof(egress_err)) != 0)
      {
         startup_notify(notify_fd, "error: tool egress declaration invariant violated\n");
         aimee_log(LOG_ERROR, "tools", "server startup rejected: %s", egress_err);
         audit_log_close();
         return 1;
      }
   }

   if (!config_wait_ready(10000))
   {
      startup_notify(notify_fd, "error: invalid configuration\n");
      aimee_log(LOG_ERROR, "config", "server startup rejected invalid configuration");
      audit_log_close();
      return 1;
   }
   /* An API bearer is a credential and therefore cannot live in the image or
    * config. When an API listener is configured without an
    * operator-supplied first-boot bearer, mint an unexposed random primary and
    * seal it directly into Vault. The trusted local UI/socket can then issue an
    * individual enrollment bearer; `aimee api enable` can reveal the primary to
    * a local operator when a headless deployment explicitly needs it. */
   if ((config_server_api_http_port() > 0 || config_server_api_tls_port() > 0) &&
       !runtime_secret_has("AIMEE_API_BEARER_TOKEN"))
   {
      char primary[65] = "";
      if (platform_random_hex(primary, 64) != 0 ||
          vault_runtime_secret_set("AIMEE_API_BEARER_TOKEN", primary) != 0)
      {
         runtime_secret_wipe(primary, sizeof(primary));
         startup_notify(notify_fd, "error: API primary bearer Vault bootstrap failed\n");
         audit_log_close();
         return 1;
      }
      runtime_secret_wipe(primary, sizeof(primary));
      /* No need to write it back here: the seed below reloads, and legacy_config_read
       * applies AIMEE_API_BEARER_TOKEN out of Vault, so the snapshot every reader
       * below sees carries the freshly minted primary. */
      aimee_log(LOG_INFO, "vault.env", "minted Vault-only API primary for configured listener");
   }
   /* Seed the live config snapshot (live-config-reload P1b): from here, every config read in
    * the server comes from this snapshot, and config_reload (on config.set / SIGHUP) republishes
    * it so changes take effect immediately instead of on the next mtime-cache miss. */
   (void)config_snapshot_seed();
   kb_client_mtls_pool_register_reload();
   /* NOTE: the autonomy.* env bridge (autonomy_config_to_env) is intentionally NOT called —
    * wfe now reads autonomy.* LIVE from the config snapshot via config_autonomy_lookup (an
    * operator-exported AIMEE_AUTONOMY_* still overrides), so a config.set applies without a
    * restart and without an unsafe cross-thread setenv. */

   /* Surface the active fail-closed economizer mode at startup. */
   aimee_log(LOG_INFO, "economizer", "mode=%s", econ_mode_name(econ_mode_current()));

   /* Remote aimee-kb: when a kb_client_url is configured (this host uses a
    * remote kb rather than a local sidecar), export it into our own env so the
    * env-based kb_client transport (kb_client_v1_base_url / auth_header)
    * reaches the remote kb on every launch path — systemd AND the fork-and-exec
    * fallback. Pre-set env wins, so AIMEE_KB_API_URL still overrides config. */
   if (!(getenv("AIMEE_KB_API_URL") && getenv("AIMEE_KB_API_URL")[0]))
   {
      if (config_kb_client_url()[0])
         platform_setenv("AIMEE_KB_API_URL", config_kb_client_url());
   }
   /* The workflow engine is deliberately config-free (it links and tests in isolation),
    * so it reads the PR base policy from the environment. Export the configured value
    * here to keep `pr_base_mode` the single operator knob rather than letting the engine
    * and the session/CLI path disagree. Pre-set env still wins. */
   if (!(getenv("AIMEE_PR_BASE_MODE") && getenv("AIMEE_PR_BASE_MODE")[0]))
      platform_setenv("AIMEE_PR_BASE_MODE", config_pr_base_mode());

   /* KB bearer credentials are consumed through runtime_secret. Never export a
    * config value back into the process environment. */

   /* Result cache + invalidation subscriber: a short-TTL LRU of kb read results
    * (AIMEE_KB_CACHE_TTL_S; off by default) flushed on the kb's /v1/events push,
    * so caching beats TTL-only staleness. No-op unless enabled + an HTTP kb. */
   {
      double cfg_ttl = 0;
      (void)config_client_read_number("kb_cache_ttl_s", &cfg_ttl);
      kb_cache_configure(cfg_ttl > 0 ? (int)cfg_ttl : 0);
   }
   kb_client_ws_start();

   /* Clear the cached audit_action/audit_worm gates on config reload so a live
    * config.set / SIGHUP toggles the audit + WORM dual-write without a restart. */
   guardrails_action_audit_register_reload();

   /* KB_STORE + pgvector startup and supervision are owned by aimee-kb, not
    * aimee-server.  Keep the server on the DB1 side of the service split. */

   if (!socket_path)
      socket_path = cli_default_socket_path();

   server_module_routing_configure();
   server_module_stage_adapters_configure();
   osv_register_infer_provider(server_osv_infer_via_tools_module);
   tool_schema_register_sanitize_provider(server_schema_sanitize_via_tools_module);
   tool_args_register_canonicalize_provider(server_args_canonicalize_via_tools_module);
   aimee_git_verify_select_register_provider(server_verify_select_via_git_module);
   aimee_git_verify_config_parse_register_provider(server_verify_config_parse_via_git_module);
   workspace_manifest_register_parse_provider(server_manifest_parse_via_workspace_module);
   skill_lint_register_provider(server_skill_lint_via_skills_module);
   skill_eval_register_provider(server_skill_eval_via_skills_module);
   skill_poison_register_provider(server_skill_poison_via_skills_module);
   agent_eval_ablation_register_provider(server_ablation_via_benchmarks_module);
   learning_eval_synthesis_register_provider(server_eval_synthesis_via_learning_module);
   learning_attribution_register_provider(server_attribution_via_learning_module);
   learning_approach_register_provider(server_approach_via_learning_module);
   roundtable_preset_register_validate_provider(server_preset_validate_via_roundtable_module);
   roundtable_capture_register_parse_provider(server_capture_parse_via_roundtable_module);
   sweep_register_score_provider(server_sweep_score_via_delegates_module);

   /* Give the supervised DB1 store module a bounded window to finish schema
    * bootstrap and attach before server_init() runs delegate reconciliation,
    * management nonce cleanup, and coordinator boot recovery. */
   if (obs_bus_module_available(4609u) && !db1_store_ready())
   {
      uint64_t db1_deadline = aimee_monotonic_ns() + 5000000000ULL;
      while (!db1_store_ready() && aimee_monotonic_ns() < db1_deadline)
         usleep(50000);
   }

   /* Initialize server first — creates the Unix socket so clients can connect
    * (and queue in the listen backlog) while HTTP/SSL initializes. */
   if (server_init(&g_ctx, socket_path) != 0)
   {
      char msg[256];
      int saved_errno = errno;
      if (saved_errno)
         snprintf(msg, sizeof(msg), "error: server initialization failed: %s\n",
                  strerror(saved_errno));
      else
         snprintf(msg, sizeof(msg), "error: server initialization failed\n");
      startup_notify(notify_fd, msg);
      obs_bus_stop();
      return 1;
   }

   mcp_client_registry_boot(CONFIG_MCP_INSTALL_SERVER); /* server-hosted plugins only */
   agent_http_init();
   presence_init(); /* unified-presence registry (attachments, turn locks, event ring) */
   presence_set_delivery_fn(presence_deliver_via_notify, NULL); /* outbound: ntfy/local */
   turn_registry_init(); /* per-turn cancel registry (server-owned turn lifecycle) */
   if (server_native_delegate_start() != 0)
   {
      startup_notify(notify_fd, "error: native delegate host service failed to start\n");
      server_native_delegate_stop();
      server_shutdown(&g_ctx);
      agent_http_cleanup();
      mcp_client_registry_shutdown();
      obs_bus_stop();
      audit_log_close();
      return 1;
   }

   /* Modules declare their commands over the EVENT BUS when they connect.
    * The host decoder is src/module_commands.c; the MCP owner implements the
    * same declaration contract in server-go/modules/mcp/commands.go. Optional
    * external memory ownership grants no built-in command implementation.
    * Earlier versions registered peer commands directly in process. */

   /* Wire the inference-backed OpenAI completion handlers before the listener
    * accepts requests (agent_http_init above must run first). */
   openai_chat_register();
   anthropic_http_register(); /* Anthropic Messages API ingress (Claude Code) */
   server_native_register();  /* native /v1 REST providers (e.g. GET /v1/rules) */

   /* Inbound /v1 HTTP API (UDS always; optional localhost TCP + bearer when
    * aimee.api.{http_port,bearer_token} are configured). Best-effort: a bind
    * failure must not block the RPC server. */
   server_http_set_max_event_streams(config_server_api_max_event_streams());
   /* Publish the additionally-accepted bearers BEFORE the listener binds, so a
    * client enrolled in a previous run authorizes on its very first request
    * rather than getting a 401 until something else republished them. */
   {
      /* Copy each bearer out of the accessor's thread-local buffer: extra[] is an
       * array of borrowed pointers handed to server_http_set_bearer_extra, and the
       * next config_server_api_bearer_extra() call would overwrite the one buffer
       * they would all be pointing at. */
      char slots[AIMEE_API_BEARER_EXTRA_MAX][256];
      const char *extra[AIMEE_API_BEARER_EXTRA_MAX];
      int extra_count = config_server_api_bearer_extra_count();
      if (extra_count > AIMEE_API_BEARER_EXTRA_MAX)
         extra_count = AIMEE_API_BEARER_EXTRA_MAX;
      for (int i = 0; i < extra_count; i++)
      {
         snprintf(slots[i], sizeof(slots[i]), "%s", config_server_api_bearer_extra(i));
         extra[i] = slots[i];
      }
      server_http_set_bearer_extra(extra, extra_count);
   }
   cli_session_pty_set_forwarding(config_server_api_cli_session_forwarding());
   char api_primary_bearer[256] = "";
   (void)runtime_secret_get("AIMEE_API_BEARER_TOKEN", api_primary_bearer,
                            sizeof(api_primary_bearer));
   int http_start = server_http_start(
       NULL, config_server_api_http_port(), config_server_api_tls_port(), api_primary_bearer,
       config_server_api_rate_limit_per_min(), config_server_api_remote_writes());
   runtime_secret_wipe(api_primary_bearer, sizeof(api_primary_bearer));
   if (http_start == SERVER_HTTP_START_MGMT_FATAL)
   {
      char management_error[256];
      snprintf(management_error, sizeof(management_error),
               "error: dedicated management listener failed at %s\n",
               server_http_management_last_error());
      startup_notify(notify_fd, management_error);
      server_http_stop();
      server_native_delegate_stop();
      server_shutdown(&g_ctx);
      agent_http_cleanup();
      mcp_client_registry_shutdown();
      obs_bus_stop();
      audit_log_close();
      return 1;
   }
   if (http_start != 0)
      LOG_WARN("server.http", "failed to start inbound /v1 HTTP listener");

   /* Install signal handlers */
   install_signal_handlers();

   g_ctx.running = 1;
   server_code_index_start();
   server_chatlog_synth_init();
   if (server_kb_heartbeat_start() != 0)
      LOG_WARN("server.kb", "could not start the server registry heartbeat worker");
   (void)shutdown_forensics_record_unclean_exits();
   (void)shutdown_forensics_mark_started("server", g_ctx.start_time);
   startup_notify(notify_fd, "ok\n");
   int rc = server_run(&g_ctx);

   /* Retire dependency probes while their module owners and bus still live. */
   server_chatlog_synth_shutdown();
   server_code_index_stop();
   server_kb_heartbeat_stop();
   server_http_stop();
   server_native_delegate_stop();
   server_shutdown(&g_ctx);
   server_session_wake_clear_all();
   (void)shutdown_forensics_mark_stopped("server", getpid());
   agent_http_cleanup();
   mcp_client_registry_shutdown();
   obs_bus_stop();
   audit_log_close();

   return rc < 0 ? 1 : 0;
}

#ifdef AIMEE_EMBEDDED_SERVER
int aimee_embedded_server_main(int argc, char **argv)
#else
int main(int argc, char **argv)
#endif
{
   if (argc == 2 && !strcmp(argv[1], "--module-model-codec"))
      return aimee_model_codec_stdio(stdin, stdout);

   /* The container entrypoint must scrub its own inherited environment after
    * the short-lived Vault bootstrap returns. Emit names only, never values, so
    * it does not need to pipe credential plaintext through env/sed. Reject a
    * non-shell identifier rather than leave a credential the parent cannot
    * safely unset. */
   if (argc >= 2 && strcmp(argv[1], "--list-credential-env-names") == 0)
      return vault_env_print_credential_names() == 0 ? 0 : 1;

   if (argc == 2 && strcmp(argv[1], "--postgres-vault-resource") == 0)
      return vault_env_postgres_resource() == 0 ? 0 : 1;
   if (argc == 2 && strcmp(argv[1], "--module-vault-resource") == 0)
      return vault_env_module_resource() == 0 ? 0 : 1;

   if (argc == 2 && strcmp(argv[1], "--egress-vault-resource") == 0)
      return vault_env_egress_resource() == 0 ? 0 : 1;

   if (argc == 3 && strcmp(argv[1], "--egress-vault-secret") == 0)
   {
      if (vault_env_egress_parent_attest() != 0 || vault_env_bootstrap_init() < 0)
         return 1;
      int rc = vault_env_print_egress_credential(argv[2]);
      runtime_secret_clear();
      return rc == 0 ? 0 : 1;
   }

   /* The co-located root-UDS-attested web service consumes these labelled base64
    * records through a pipe for authentication, signed sessions, and in-memory
    * TLS setup. The helper is intentionally webchat-specific: there is no
    * general CLI for printing server-principal Vault secrets. */
   if (argc == 2 && strcmp(argv[1], "--webchat-vault-export") == 0)
      return vault_env_print_webchat_bootstrap() == 0 ? 0 : 1;

   if (argc == 2 && strcmp(argv[1], "--webchat-vault-check") == 0)
      return vault_env_check_webchat_bootstrap() == 0 ? 0 : 1;

   /* One-time migration/onboarding bridge. The credential travels on stdin,
    * never argv or env, and the closed record-name allowlist is enforced by the
    * Vault module. */
   if (argc == 3 && strcmp(argv[1], "--webchat-vault-seal") == 0)
      return vault_env_seal_webchat_record(argv[2]) == 0 ? 0 : 1;

   /* Provision the server-principal git credentials after first boot. Without
    * this, AIMEE_FORGE_TOKEN at first boot was the only writer of that entry:
    * a deployment that came up without it could not be given a forge token at
    * all (`aimee vault set` stores under the calling principal, which the forge
    * reader never consults), so `aimee git pr` failed with "no github
    * credential" until the whole deployment was re-created. Same transport
    * rules as the webchat seal: stdin only, closed name allowlist. */
   if (argc == 3 && strcmp(argv[1], "--forge-vault-seal") == 0)
      return vault_env_seal_forge_credential(argv[2]) == 0 ? 0 : 1;

   /* Container/POD entrypoints use this short-lived process to consume
    * first-boot credential inputs before launching any long-lived process. */
   if (argc >= 2 && strcmp(argv[1], "--bootstrap-vault-env") == 0)
   {
      const char *drop_user = NULL;
      if (vault_bootstrap_parse_args(argc, argv, &drop_user) != 0)
      {
         fprintf(stderr, "aimee-server: invalid Vault bootstrap arguments\n");
         return 1;
      }
      if (vault_bootstrap_run_as(drop_user) != 0)
      {
         fprintf(stderr, "aimee-server: Vault bootstrap privilege drop failed\n");
         return 1;
      }
      if (vault_env_bootstrap_init() < 0 || server_vault_bootstrap_prepare() < 0 ||
          vault_config_bootstrap_init() < 0)
         return 1;
      runtime_secret_clear();
      return 0;
   }

   /* Docker Compose bootstrap helper: credentials arrive on a pipe as
    * NUL-delimited environment records, so no value is retained in container
    * Config.Env. This process is one-shot and exits immediately after sealing. */
   if (argc == 2 && strcmp(argv[1], "--bootstrap-vault-stdin") == 0)
   {
      if (vault_env_bootstrap_init() < 0 || server_vault_bootstrap_prepare() < 0 ||
          vault_env_import_stream(stdin) < 0 || vault_env_bootstrap_init() < 0 ||
          server_vault_bootstrap_prepare() < 0 || vault_config_bootstrap_init() < 0 ||
          vault_env_has_credential_environment() != 0)
      {
         runtime_secret_clear();
         return 1;
      }
      runtime_secret_clear();
      return 0;
   }

   /* unsetenv() removes a credential from future lookups but cannot guarantee
    * that Linux /proc/<pid>/environ stops exposing the original inherited
    * bytes. A normal server invocation that inherited first-boot credentials
    * is therefore a disposable bootstrap process: seal everything, verify the
    * environment is clean, then replace this process image. The re-executed
    * long-lived server inherits no credential variables and loads values back
    * only through Vault's locked runtime cache. Container/Kubernetes startup
    * uses the same process boundary in server-entrypoint.sh. */
   {
      int credential_env = vault_env_has_credential_environment();
      if (credential_env < 0)
      {
         fprintf(stderr, "aimee-server: malformed credential environment name\n");
         return 1;
      }
      if (credential_env > 0)
      {
         if (vault_env_bootstrap_init() < 0 || server_vault_bootstrap_prepare() < 0 ||
             vault_config_bootstrap_init() < 0 || vault_env_has_credential_environment() != 0)
         {
            runtime_secret_clear();
            fprintf(stderr, "aimee-server: first-boot credential Vault bootstrap failed\n");
            return 1;
         }
         runtime_secret_clear();
         execvp(argv[0], argv);
         fprintf(stderr, "aimee-server: clean-environment re-exec failed: %s\n", strerror(errno));
         return 1;
      }
   }

   /* Backwards compat: --run-command was the old server command-dispatch path.
    * Command work now needs typed server/kb RPCs and runs on the server's
    * in-process compute pool when it is long-running. */
   if (argc >= 2 && strcmp(argv[1], "--run-command") == 0)
   {
      fprintf(stderr, "aimee-server: --run-command is retired; add a typed server RPC instead.\n");
      return 1;
   }

   /* Pre-warm the server-hosted OAuth CLIs (claude/codex) so the FIRST
    * `aimee agent setup *-oauth` doesn't wait on (or time out against) a cold
    * `npm i -g`. The deploy entrypoint runs this once at boot, backgrounded, as
    * the server's runtime user. It reuses cli_oauth_install (same pinned
    * versions + probe-first idempotency as the lazy path — no drift) and is
    * best-effort: a registry/network hiccup must NOT fail boot, and the lazy
    * install on first setup still covers it. Exits without starting the server. */
   if (argc >= 2 && strcmp(argv[1], "--prewarm-cli-oauth") == 0)
   {
      const cli_oauth_vendor_t vendors[] = {CLI_OAUTH_CLAUDE, CLI_OAUTH_CODEX, CLI_OAUTH_GEMINI};
      for (size_t k = 0; k < sizeof(vendors) / sizeof(vendors[0]); k++)
      {
         char err[256] = "";
         if (cli_oauth_install(vendors[k], err, sizeof(err)) == 0)
            fprintf(stderr, "aimee-server: prewarm %s CLI ready\n",
                    cli_oauth_vendor_name(vendors[k]));
         else
            fprintf(stderr, "aimee-server: prewarm %s CLI skipped: %s\n",
                    cli_oauth_vendor_name(vendors[k]), err);
      }
      return 0; /* best-effort — never fail the boot that backgrounds this */
   }

   /* Offline master-key rotation (D13). Re-wrap every principal's server wrap
    * from the old `.server-master.key` to a freshly minted one — a re-wrap, not a
    * re-encrypt. MUST run with the normal server stopped (the server caches one
    * process-wide server KEK, so a live rotation would leave autonomous decrypts
    * failing mid-rotation). Backs up `.vault/` first and restores it on any
    * failure, then exits without starting the server. */
   if (argc >= 2 && strcmp(argv[1], "--rotate-master-key") == 0)
   {
      /* Refuse to rotate while the server is up (D13 F2): a live server caching
       * the OLD KEK could write a NEW credential under the old wrap during the
       * re-wrap→swap window, permanently orphaning it (the backup cannot recover
       * a credential that was never in it). */
      const char *sock = cli_default_socket_path();
      if (server_is_running(sock))
      {
         fprintf(stderr, "aimee-server: --rotate-master-key requires the server to be STOPPED "
                         "(an instance appears to be running). Stop it and retry.\n");
         return 1;
      }
      int principals = 0, creds = 0;
      char backup[1280] = "", err[256] = "";
      if (vault_server_key_rotate(VAULT_SERVER_PRINCIPAL, &principals, &creds, backup,
                                  sizeof(backup), err, sizeof(err)) != 0)
      {
         fprintf(stderr, "aimee-server: master-key rotation FAILED: %s\n",
                 err[0] ? err : "unknown error");
         return 1;
      }
      if (backup[0])
         fprintf(stderr,
                 "aimee-server: master key rotated — re-wrapped %d credential(s) across %d "
                 "principal(s).\n  Pre-rotation backup: %s\n  Verify delegates authenticate, "
                 "then remove the backup.\n",
                 creds, principals, backup);
      else
         fprintf(stderr, "aimee-server: no master key present yet — nothing to rotate.\n");
      return 0;
   }

   /* Operator record+replay: re-present the governed-action rows recorded to an
    * audit-on-bus capture file, in order, with the stream's terminal status. This
    * is the auditability payoff of putting audit on the bus — an offline,
    * observational replay (nothing re-executed). Lives here because the capture
    * reader is bus code and aimee-server is the only shipping binary that links the
    * bus; it runs and exits without starting the server. */
   if (argc >= 2 && strcmp(argv[1], "--audit-replay") == 0)
   {
      if (argc < 3)
      {
         fprintf(stderr, "usage: aimee-server --audit-replay <capture-file>\n");
         return 2;
      }
      int rc = obs_bus_replay_print(argv[2], stdout);
      return rc == 0 ? 0 : 1;
   }

   const char *socket_path = NULL;
   log_level_t log_level = LOG_INFO;
   int service_mode = 0;

   /* Parse args (before stderr redirect so help/errors print to terminal) */
   for (int i = 1; i < argc; i++)
   {
      if (strcmp(argv[i], "--foreground") == 0 || strcmp(argv[i], "-f") == 0)
      {
         /* Default behavior is foreground; flag accepted for compatibility */
      }
      else if (strcmp(argv[i], "--service") == 0)
      {
         service_mode = 1;
      }
      else if (strncmp(argv[i], "--socket=", 9) == 0)
      {
         socket_path = argv[i] + 9;
      }
      else if (strncmp(argv[i], "--log-level=", 12) == 0)
      {
         if (log_parse_level(argv[i] + 12, &log_level) != 0)
         {
            fprintf(stderr, "aimee-server: invalid log level: %s\n", argv[i] + 12);
            return 1;
         }
      }
      else if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0)
      {
         fprintf(stdout, "aimee-server %s (protocol %d)\n", AIMEE_VERSION, SERVER_PROTOCOL_VERSION);
         return 0;
      }
      else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0)
      {
         fprintf(
             stdout,
             "Usage: aimee-server [options]\n"
             "  --socket=PATH        Accepted for compatibility; the NDJSON RPC socket was\n"
             "                       removed. Only the pid file is derived from PATH. The\n"
             "                       server now serves the /v1 HTTP surface (UDS + optional TCP).\n"
             "  --log-level=LEVEL    Log level: error, warn, info, debug (default: info)\n"
             "  --foreground         Run in foreground (default)\n"
             "  --service            Run under the Windows Service Control Manager\n"
             "  --rotate-master-key  Re-wrap the vault under a fresh .server-master.key and exit\n"
             "                       (run with the server STOPPED; backs up .vault first)\n"
             "  --audit-replay FILE  Replay a governed-action audit capture file (the recorded\n"
             "                       bus event stream) to stdout, in order, and exit\n"
             "  --version            Print version\n"
             "  --help               Show this help\n");
         return 0;
      }
      else
      {
         fprintf(stderr, "aimee-server: unknown option: %s\n", argv[i]);
         return 1;
      }
   }

#ifdef __GLIBC__
   /* Keep transient 1-2 MiB HTTP response and DB1 wire buffers on mmap() so
    * freeing them returns pages to the OS instead of inflating heap arenas. */
   (void)mallopt(M_MMAP_THRESHOLD, 128 * 1024);
#endif

   if (service_mode)
      return platform_server_service_dispatch(socket_path, log_level, run_server);

   return run_server(socket_path, log_level);
}
