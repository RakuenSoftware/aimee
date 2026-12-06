#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>
#include "server_http_internal.h"
#include "aimee.h"
#include "primary_session_adapter.h"
#include "db1_client/db1_module_api.h"
#include "support/module_bus_stub.h"
#include "db1_client/db1.h"
#include "db1_client/eval.h"
#include "db1_client/server_sessions.h"
#include "eval_synthesis_store.h" /* the regression-candidate surface stubbed below */
#include "approach_store.h"
#include <aimee/learning/attribution.h>
#include "curiosity_resolve.h"
#include "kb_client.h" /* kb_health_t for the stub below */
#include <aimee/audit/obs_bus.h>
#include "server_internal.h" /* server_health_add_kb, for the kb verdict tests */
#include "agent_config.h"
#include "config_client.h"
#include "agent_eval.h"
#include "hud.h"
#include "log.h"
#include "server.h"
#include "server_http.h"
#include "server_mcp_internal.h"
#include "toolset.h"
#include "runtime_secret.h"
#include "vault_config_bootstrap.h"
#include "platform_ipc.h"
#include "platform_process.h"
#include "hook_session_token.h"
#include "modules/workspace/workspace_provider.h"
#include "modules/workspace/workspace_turn.h"

/* Module process discovery is outside this dispatcher fixture. Do not grant
 * an OSV admission result or run an external executable to fill a link seam. */
int mcp_osv_gate_blocks_argv(const char *name, int argc, const char *const argv[])
{
   (void)name;
   (void)argc;
   (void)argv;
   assert(!"dispatch fixture unexpectedly entered module executable discovery");
   return 1;
}

/* This dispatch fixture has no runner transport. Assert the real hook handler
 * binds and scopes its legacy command probes before entering guardrails. */
static int g_hook_remote, g_hook_bound, g_hook_probe_calls, g_hook_guard_result;
static char g_hook_bound_cwd[MAX_PATH_LEN], g_hook_exec_cwd[MAX_PATH_LEN];
const char *guardrails_canonical_tool_name(const char *tool)
{
   return tool;
}
int agent_any_delegate_available(void)
{
   return 0;
}
int server_delegate_launch_async(server_ctx_t *ctx, server_conn_t *conn, cJSON *req, char *err,
                                 size_t err_len)
{
   (void)ctx;
   (void)conn;
   (void)req;
   (void)err;
   (void)err_len;
   abort();
}
static char *hook_test_exec(const workspace_provider_t *p, const char *cmd, int *rc)
{
   assert(p->kind == (g_hook_remote == 2 ? WS_PROVIDER_SHARED : WS_PROVIDER_DETACHED) &&
          g_hook_bound);
   assert(strcmp(cmd, "git rev-parse --show-toplevel") == 0);
   assert(strcmp(g_hook_exec_cwd,
                 g_hook_remote == 2 ? "/server/approved/repo" : g_hook_bound_cwd) == 0);
   g_hook_probe_calls++;
   *rc = 0;
   return strdup("/client/only/repo\n");
}
static const workspace_provider_t g_hook_provider = {.kind = WS_PROVIDER_DETACHED,
                                                     .exec_shell = hook_test_exec};
static const workspace_provider_t g_hook_shared = {.kind = WS_PROVIDER_SHARED,
                                                   .exec_shell = hook_test_exec};
int workspace_turn_bind_active(const char *cwd)
{
   snprintf(g_hook_bound_cwd, sizeof(g_hook_bound_cwd), "%s", cwd ? cwd : "");
   g_hook_bound = g_hook_remote;
   return g_hook_bound;
}
void workspace_turn_unbind_active(void)
{
   g_hook_bound = 0;
}
const workspace_provider_t *workspace_provider_active(void)
{
   return g_hook_bound && g_hook_remote != 2 ? &g_hook_provider : &g_hook_shared;
}
struct workspace_turn_scope
{
   int previous;
};
int workspace_turn_explain_failure(char *out, size_t cap)
{
   if (out && cap)
      out[0] = '\0';
   return 0;
}
int workspace_turn_scope_begin(const char *cwd, workspace_turn_scope_t **out)
{
   *out = NULL;
   if (g_hook_remote < 0)
      return -1;
   *out = calloc(1, sizeof **out);
   assert(*out);
   (*out)->previous = g_hook_bound;
   return workspace_turn_bind_active(cwd);
}
int workspace_turn_scope_end(workspace_turn_scope_t *scope)
{
   if (scope)
   {
      g_hook_bound = scope->previous;
      free(scope);
   }
   return 0;
}
const char *workspace_turn_active_cwd(void)
{
   return g_hook_bound && g_hook_remote == 2 ? "/server/approved/repo" : NULL;
}
/* This dispatcher fixture has no approved filesystem custody. Scoped learning
 * must decline; its real ownership/receipt behavior has a dedicated fixture. */
int workspace_turn_resource_identity(const char *cwd, int *fd, char digest[65])
{
   (void)cwd;
   *fd = -1;
   digest[0] = '\0';
   return -1;
}
int workspace_turn_source_identity(const char *cwd, int *fd, char digest[65])
{
   return workspace_turn_resource_identity(cwd, fd, digest);
}

int server_learning_project_from_cwd(const char *cwd, char *out, size_t cap)
{
   (void)cwd;
   if (cap)
      out[0] = '\0';
   return -1;
}
int workspace_turn_workspace_authorized(const char *cwd, char *out, size_t cap)
{
   if (!cwd || !g_hook_bound || g_hook_remote != 2 || strcmp(cwd, "/server/approved/repo"))
      return 0;
   snprintf(out, cap, "%s", cwd);
   return 1;
}
const char *run_cmd_get_cwd(void)
{
   return g_hook_exec_cwd[0] ? g_hook_exec_cwd : NULL;
}
void run_cmd_set_cwd(const char *cwd)
{
   snprintf(g_hook_exec_cwd, sizeof(g_hook_exec_cwd), "%s", cwd ? cwd : "");
}

/* server.c exposes capture completeness in server.health.  This dispatch test
 * does not start the observability bus, so give it a deterministic health
 * snapshot just as the KB health seam below does for its external service. */
void obs_bus_capture_health(obs_bus_capture_health_t *out)
{
   assert(out);
   memset(out, 0, sizeof(*out));
   out->capture_ok = 1;
   out->reason = "ok";
   snprintf(out->session_id, sizeof(out->session_id), "%s", "test-session");
   out->last_seq = 7;
}

int hud_gather(hud_status_t *out)
{
   memset(out, 0, sizeof(*out));
   return 0;
}

static char g_git_repo_root_prefix[MAX_PATH_LEN];
static char g_git_repo_root_value[MAX_PATH_LEN];

/* Worktree GC stubs — server.c calls into worktree_gc + git_repo_root for
 * `worktree.gc` and the auto-GC pass in hooks.session_start. The dispatch
 * test exercises method routing only; pretend every cwd is outside a git
 * repo by default so the GC paths short-circuit. */
#include "../worktree_gc.h"
#include "support/config_test_setters.h"
int git_repo_root(const char *dir, char *out, size_t cap)
{
   if (dir && g_git_repo_root_prefix[0] && g_git_repo_root_value[0])
   {
      size_t len = strlen(g_git_repo_root_prefix);
      if (strncmp(dir, g_git_repo_root_prefix, len) == 0 && (dir[len] == '/' || dir[len] == '\0'))
      {
         snprintf(out, cap, "%s", g_git_repo_root_value);
         return 0;
      }
   }
   if (out && cap > 0)
      out[0] = '\0';
   return -1;
}
void worktree_gc_options_init(worktree_gc_options_t *opts)
{
   if (opts)
      memset(opts, 0, sizeof(*opts));
}
int worktree_gc_scan(const char *git_root, const worktree_gc_options_t *opts,
                     worktree_gc_candidate_t *out, int max_out)
{
   (void)git_root;
   (void)opts;
   (void)out;
   (void)max_out;
   return 0;
}
void worktree_gc_session_start(const char *client_cwd)
{
   (void)client_cwd;
}
int worktree_gc_apply(const char *git_root, const worktree_gc_candidate_t *cands, int n,
                      const worktree_gc_options_t *opts)
{
   (void)git_root;
   (void)cands;
   (void)n;
   (void)opts;
   return 0;
}

char *hud_json(const hud_status_t *s)
{
   (void)s;
   return strdup("{}");
}

static const char *g_last_handler = NULL;
static char g_last_exec_cmd[1024];
static int g_exec_timeout_ms = 0;
static session_state_t g_saved_state;
static int g_session_state_save_calls = 0;
static session_state_t g_pre_tool_state;
static int g_pre_tool_seen_state = 0;
static int g_config_secret_store_calls = 0;
static int g_config_secret_store_configured = 0;

static char *read_all(int fd)
{
   char buf[8192];
   size_t used = 0;
   char *out = calloc(1, sizeof(buf));
   assert(out != NULL);
   ssize_t n;
   while ((n = read(fd, buf + used, sizeof(buf) - 1 - used)) > 0)
      used += (size_t)n;
   memcpy(out, buf, used);
   out[used] = '\0';
   return out;
}

static cJSON *dispatch_json(server_ctx_t *ctx, server_conn_t *conn, const char *msg, size_t len)
{
   int fds[2];
   assert(pipe(fds) == 0);
   conn->fd = fds[1];
   assert(server_dispatch(ctx, conn, msg, len) == 0);
   close(fds[1]);
   char *resp = read_all(fds[0]);
   close(fds[0]);
   cJSON *json = cJSON_Parse(resp);
   assert(json != NULL);
   free(resp);
   return json;
}

static int stub_handler(server_conn_t *conn, const char *name)
{
   g_last_handler = name;
   cJSON *resp = cJSON_CreateObject();
   cJSON_AddStringToObject(resp, "status", "ok");
   cJSON_AddStringToObject(resp, "route", name);
   int rc = server_send_response(conn, resp);
   cJSON_Delete(resp);
   return rc;
}

/* Instrumented so test_conn_update_events_null_evloop can assert the invariant
 * that conn_update_events never hands a NULL loop to the event layer (a NULL
 * loop here means epoll_ctl(loop->epoll_fd,...) would dereference NULL and
 * crash the whole server — the /v1 HTTP-worker crash-loop regression). */
int g_evloop_mod_null_loop = 0;
int g_evloop_mod_nonnull_loop = 0;
int platform_evloop_mod(platform_evloop_t *loop, int fd, uint32_t events)
{
   if (loop)
      g_evloop_mod_nonnull_loop = 1;
   else
      g_evloop_mod_null_loop = 1;
   (void)fd;
   (void)events;
   return 0;
}

int platform_evloop_create(platform_evloop_t *loop)
{
   (void)loop;
   return 0;
}

void platform_evloop_destroy(platform_evloop_t *loop)
{
   (void)loop;
}

int platform_ipc_accept(int listen_fd)
{
   (void)listen_fd;
   return -1;
}

int platform_ipc_peer_cred(int fd, platform_peer_cred_t *out)
{
   (void)fd;
   if (out)
   {
      out->uid = 0;
      out->gid = 0;
      out->pid = 0;
   }
   return 0;
}

int platform_ipc_listen(const char *path, int backlog)
{
   (void)path;
   (void)backlog;
   return -1;
}

int platform_ipc_probe(const char *path)
{
   (void)path;
   return 0;
}

unsigned int platform_getuid(void)
{
   return 0;
}

int platform_get_exe_path(char *buf, size_t size)
{
   snprintf(buf, size, "/tmp/aimee-server");
   return 0;
}

int platform_exec_capture(const char *cmd, char **out, size_t *out_len, int timeout_ms)
{
   snprintf(g_last_exec_cmd, sizeof(g_last_exec_cmd), "%s", cmd ? cmd : "");
   g_exec_timeout_ms = timeout_ms;
   const char *json = "{\"status\":\"ok\",\"knowledge_ready\":true}";
   *out = strdup(json);
   assert(*out != NULL);
   if (out_len)
      *out_len = strlen(*out);
   return 0;
}

int compute_pool_init(compute_pool_t *pool, int num_threads)
{
   (void)pool;
   (void)num_threads;
   return 0;
}

void compute_pool_shutdown(compute_pool_t *pool)
{
   (void)pool;
}

/* db1_store_ready() asks the module bus whether the DB1 store is attached, and
 * this test deliberately links neither -- the point of it is dispatch, not
 * storage. Answering "not ready" is the honest stub: the handlers that consult
 * it then take their storage-unavailable path, which is a branch worth
 * exercising here anyway. */
int db1_store_ready(void)
{
   return 0;
}

/* db1_store_probe() is the same question asked by calling the store rather than
 * by reading the bus registry -- server.health uses it so that a module which
 * died is noticed in a second instead of in the ~37s the heartbeat reaper takes.
 * It needs the sessions client and the bus, and this test links neither, for the
 * reason above. Same honest answer: not reachable. */
int db1_store_probe(void)
{
   return 0;
}

/* On-demand delegate execution (server_delegate_ondemand.c) is not linked here;
 * server.c calls these at init/shutdown. No-op stubs. */
void delegate_ondemand_set_ceiling(int ceiling)
{
   (void)ceiling;
}

void delegate_ondemand_drain(int timeout_ms)
{
   (void)timeout_ms;
}

int server_session_pool_submit(server_ctx_t *ctx, const char *session_id, void (*fn)(void *),
                               void *arg, int *thread_count_out)
{
   (void)ctx;
   (void)session_id;
   if (thread_count_out)
      *thread_count_out = CONFIG_DEFAULT_SESSION_THREADS;
   if (fn)
      fn(arg);
   return 0;
}

void server_session_pool_close(server_ctx_t *ctx, const char *session_id)
{
   (void)ctx;
   (void)session_id;
}

void server_session_pools_shutdown(server_ctx_t *ctx)
{
   (void)ctx;
}

char *server_session_pools_json(server_ctx_t *ctx)
{
   (void)ctx;
   return strdup("[]");
}

int agent_eval_ablation_preset(const char *preset, agent_ablation_flags_t *out)
{
   if (!out)
      return -1;
   memset(out, 0, sizeof(*out));
   out->configured = 1;
   return (preset && strcmp(preset, "invalid") == 0) ? -1 : 0;
}

int agent_load_config(agent_config_t *cfg)
{
   memset(cfg, 0, sizeof(*cfg));
   cfg->agent_count = 1;
   return 0;
}

int agent_eval_load_tasks(const char *suite_dir, eval_task_t *tasks, int max_tasks)
{
   (void)suite_dir;
   if (!tasks || max_tasks <= 0)
      return 0;
   snprintf(tasks[0].name, sizeof(tasks[0].name), "dispatch");
   return 1;
}

int agent_eval_run_with_options(agent_config_t *cfg, const char *suite_dir,
                                const agent_eval_run_options_t *options, eval_result_t *results,
                                int max_results)
{
   (void)cfg;
   (void)suite_dir;
   (void)options;
   if (results && max_results > 0)
   {
      snprintf(results[0].task_name, sizeof(results[0].task_name), "dispatch");
      snprintf(results[0].agent_name, sizeof(results[0].agent_name), "test-agent");
      snprintf(results[0].ablation, sizeof(results[0].ablation), "full");
      results[0].success = 1;
      results[0].tool_calls = 3;
      results[0].tool_call_failures = 1;
      results[0].rescue_recoveries = 2;
   }
   return 1;
}

/* The eval.candidates surface reaches the endogeneity gate, which is not what
 * this test exercises -- it proves the dispatch table routes -- so the gate is
 * stubbed open. The store side of that surface is no longer stubbed here: it
 * runs through the real db1_client over module_bus_stub, whose default is "no
 * module attached". */

learning_gate_state_t learning_gate_check(learning_endogeneity_t *out)
{
   if (out)
      memset(out, 0, sizeof(*out));
   return LEARNING_GATE_OPEN;
}

int eval_synthesis_scan_failures(int window_days, const char *suite,
                                 eval_synthesis_scan_stats_t *out)
{
   (void)window_days;
   (void)suite;
   if (out)
      memset(out, 0, sizeof(*out));
   return 0;
}

int eval_synthesis_admit_pending(const char *suite_dir, const char *admitted_by,
                                 int min_occurrences)
{
   (void)admitted_by;
   (void)min_occurrences;
   return (suite_dir && suite_dir[0]) ? 0 : -1;
}

int eval_synthesis_retire(const char *suite_dir, int retire_windows)
{
   (void)retire_windows;
   return (suite_dir && suite_dir[0]) ? 0 : -1;
}

/* Approach recall reaches KB_STORE, which this test deliberately does not link —
 * it proves the dispatch table routes, not what the stores hold. */
int approach_store_recall(const char *goal, learning_approach_hit_t *out, int max)
{
   (void)goal;
   (void)out;
   return max > 0 ? 0 : -1;
}

int approach_store_render(const char *goal, char *out, size_t out_len, char *arm_out,
                          size_t arm_out_len)
{
   (void)goal;
   if (out && out_len)
      out[0] = '\0';
   if (arm_out && arm_out_len)
      arm_out[0] = '\0';
   return 0;
}

int eval_attribution_for_suite(const char *suite_or_null, learning_attribution_t *out, int max)
{
   (void)suite_or_null;
   (void)out;
   return max > 0 ? 0 : -1;
}

/* The backlog drain reaches KB_STORE; this test proves routing, not resolution. */
int curiosity_resolve_pass(int budget, curiosity_resolve_stats_t *out)
{
   if (out)
   {
      memset(out, 0, sizeof(*out));
      out->budget = budget > 0 ? budget : CURIOSITY_RESOLVE_DEFAULT_BUDGET;
      out->no_probe = 1;
   }
   return 0;
}

/* The gate is answered by the knowledge service, which this test does not
 * link; NULL is what an unreachable one looks like. */
char *kb_client_learning_endogeneity_json(int window_days)
{
   (void)window_days;
   return NULL;
}

char *kb_client_learning_resolve_json(int budget)
{
   (void)budget;
   return NULL;
}

char *kb_client_learning_fate_json(int id, const char *fate, const char *reason)
{
   (void)id;
   (void)fate;
   (void)reason;
   return NULL;
}

char *kb_client_learning_policy_select_json(const char *decision_point)
{
   (void)decision_point;
   return NULL;
}

int server_load_token(server_ctx_t *ctx)
{
   (void)ctx;
   return 0;
}

void aimee_log(log_level_t level, const char *module, const char *fmt, ...)
{
   (void)level;
   (void)module;
   (void)fmt;
}

void audit_log(const char *event_type, const char *fmt, ...)
{
   (void)event_type;
   (void)fmt;
}

uint32_t server_capability_for_method(const char *method)
{
   if (strcmp(method, "tool.execute") == 0)
      return CAP_TOOL_EXECUTE;
   return 0;
}

const method_policy_t *server_policy_for_method(const char *method)
{
   static const method_policy_t policy = {"tool.execute", CAP_TOOL_EXECUTE, "execute tool"};
   return strcmp(method, "tool.execute") == 0 ? &policy : NULL;
}

int handle_auth(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "auth");
}
int handle_audit_verify(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "audit.verify");
}
int handle_audit_checkpoint(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "audit.checkpoint");
}
int handle_audit_seal(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "audit.seal");
}
int handle_audit_snapshot(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "audit.snapshot");
}
int handle_audit_captures(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "audit.captures");
}
int handle_audit_replay(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "audit.replay");
}

/* hooks.session_start invokes session_start_emit (cmd_session_lifecycle.c)
 * which the test does not link. Stub it and the session-id thread-local so
 * the dispatch table builds cleanly. */
void session_start_emit(app_ctx_t *ctx, const char *hook_input, FILE *out)
{
   (void)ctx;
   (void)hook_input;
   (void)out;
}
/* handle_hooks_session_start now registers a server_sessions row; stub the two
 * db1 accessors it uses so this dispatch-routing test need not link the db1
 * layer. get -> miss (so create is attempted), create -> success. */
/* This dispatch-only fixture does not open canonical browser streams. */
int primary_session_history_open(const char *session, const char *actor)
{
   (void)session;
   (void)actor;
   assert(0 && "unexpected browser history opening in dispatch-only fixture");
   return -1;
}
int db1_session_ir_cancel(const char *actor, const char *session, const char *turn,
                          char sequence[32])
{
   (void)actor;
   (void)session;
   (void)turn;
   (void)sequence;
   assert(0 && "unexpected browser cancellation in dispatch-only fixture");
   return -1;
}
int db1_server_session_owner_get(const char *id, db1_server_session_owner_t *out)
{
   (void)id;
   (void)out;
   return -1;
}
int db1_server_session_create(const char *id, const char *client_type, const char *principal)
{
   (void)id;
   (void)client_type;
   (void)principal;
   return 0;
}
/* session.brief_assemble invokes session_brief_emit (cmd_session_lifecycle.c),
 * also not linked here. Stub it with a marker so the op handler test can assert
 * the emitted brief flows into the response envelope. */
void session_brief_emit(FILE *out)
{
   if (out)
      fputs("STUB_BRIEF_CONTENT", out);
}
static int g_memory_scope_begin_calls = 0;
static int g_memory_scope_clear_calls = 0;
int server_memory_scope_begin(cJSON *req)
{
   (void)req;
   g_memory_scope_begin_calls++;
   return 0;
}
void kb_client_memory_scope_context_clear(void)
{
   g_memory_scope_clear_calls++;
}
/* User memory now crosses the shared memory data stage. */
cJSON *server_module_memory_data(const cJSON *request)
{
   (void)request;
   return cJSON_CreateObject();
}
int hmem_spill_write(const char *project, const char *name, const char *kind, const char *content)
{
   (void)project;
   (void)name;
   (void)kind;
   (void)content;
   return -1;
}
int handle_session_create(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "session.create");
}
int handle_session_record_transcript(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "session.record_transcript");
}
int handle_session_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "session.list");
}
int handle_session_get(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "session.get");
}
int handle_session_close(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "session.close");
}
int handle_chat_graceful_cancel(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "chat.graceful_cancel");
}
int handle_chat_interrupt(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "chat.interrupt");
}
int handle_session_brief(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "session.brief");
}
int handle_session_attach(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "session.attach");
}
int handle_session_detach(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "session.detach");
}
int handle_session_presence(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "session.presence");
}
/* The roundtable pipeline handlers are STUBBED here (this test only exercises
 * dispatch-table routing) so the real server_pipeline.o — which drags in the
 * op-run/git/agent-config/chunk graph — is not linked into the dispatch test. */
int handle_pipeline_start(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "pipeline.start");
}
int handle_pipeline_status(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "pipeline.status");
}
int handle_pipeline_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "pipeline.list");
}
int handle_pipeline_cancel(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "pipeline.cancel");
}
int handle_pipeline_resume(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "pipeline.resume");
}
int handle_pipeline_advance(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "pipeline.advance");
}
int handle_pipeline_gate(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "pipeline.gate");
}
int handle_trajectory_export(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "trajectory.export");
}
int handle_trajectory_batch(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "trajectory.batch");
}
/* Dispatch-only handlers; behavior is covered by the owner/transport suites. */
int handle_memory_protected_intake(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.protected-intake");
}
int handle_memory_evidence(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.evidence");
}
int handle_task_projection(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "task.projection");
}
int handle_action_receipt(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "action.receipt");
}
int handle_memory_serve(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.serve");
}
int handle_memory_claim_card(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.claim_card");
}
int handle_memory_receipt(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.receipt");
}
int handle_learning_application(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "learning.application");
}
int handle_learning_task_cost(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "learning.task_cost");
}
int handle_memory_health(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.health");
}
int handle_memory_receipt_forget(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.receipt_forget");
}
int handle_memory_search(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.search");
}
int handle_memory_store(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.store");
}
int handle_memory_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.list");
}
int handle_memory_review_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.review_list");
}
int handle_memory_reject(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.reject");
}
int handle_memory_restore(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.restore");
}
int handle_memory_stats(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.stats");
}
int handle_memory_get(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.get");
}

int handle_memory_delete(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.delete");
}

int handle_memory_correction_proposals(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   (void)conn;
   (void)req;
   return 0;
}
int handle_memory_review_correction(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   (void)conn;
   (void)req;
   return 0;
}
int handle_memory_supersede(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.supersede");
}
int handle_facts_retract(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "facts.retract");
}
int handle_entities_merge(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "entities.merge");
}
int handle_entities_unmerge(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "entities.unmerge");
}
int handle_memory_validity(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.validity");
}

int handle_memory_hygiene(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.hygiene");
}
int handle_memory_read(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.read");
}
int handle_memory_benchmark(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.benchmark");
}
int handle_index_scan(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.scan");
}

int handle_index_verify(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   (void)ctx;
   (void)req;
   return server_send_error(conn, "index.verify stub", NULL);
}
int handle_index_ingest(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.ingest");
}
int handle_index_find(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.find");
}
int handle_index_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.list");
}
int handle_index_blast_radius(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.blast_radius");
}
int handle_index_structure(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.structure");
}
int handle_index_span(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.span");
}
int handle_index_history(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.history");
}
int handle_index_hybrid(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.hybrid");
}
int handle_index_investigate(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.investigate");
}
int handle_index_find_callers(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.find_callers");
}
int handle_index_deps(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "index.deps");
}
int handle_repo_trust(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "repo.trust");
}
int handle_graph_sync_code(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "graph.sync_code");
}
int handle_graph_explain(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "graph.explain");
}
int handle_blast_radius_preview(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "blast_radius.preview");
}
int handle_kb_search(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "kb.search");
}
int handle_evidence_trace(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "evidence.trace_retrieval_event");
}
int handle_evidence_provenance(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "evidence.provenance_retrieval_event");
}
int handle_evidence_fidelity(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "evidence.fidelity_retrieval_event");
}
int handle_css_signals(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "css.signals");
}
int handle_curator_implements(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "curator.implements");
}
int handle_curator_synthesize(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "curator.synthesize");
}
int handle_curator_contradictions(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "curator.contradictions");
}
int handle_curator_invalidated(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "curator.invalidated");
}
/* server_api_status.c (linked here for handle_api_*) probes the kb from
 * server.health. This test exercises the dispatch table, not the kb, so answer
 * "unreachable" by default without linking the whole kb client.
 *
 * The health-verdict tests below drive it instead: set g_kb_health_rc and the
 * fields they care about, so server_health_add_kb's aggregation can be exercised
 * without a kb. */
static int g_kb_configured = 1;
int kb_client_connection_configured(void)
{
   return g_kb_configured;
}
static int g_kb_health_rc = -1;
static kb_health_t g_kb_health;

int kb_client_health(kb_health_t *out)
{
   if (out)
      *out = g_kb_health;
   return g_kb_health_rc;
}

static void kb_health_stub_reset(void)
{
   memset(&g_kb_health, 0, sizeof(g_kb_health));
   g_kb_health_rc = -1;
}

/* server.health also reports the kb transport breaker, so an operator can see
 * that calls are being refused locally while the kb itself looks fine. Same
 * reasoning as above: report a closed breaker without linking the kb client. */
static const char *g_kb_breaker_state = "closed";

void kb_client_dependency_health(kb_client_dependency_health_t *out)
{
   if (!out)
      return;
   memset(out, 0, sizeof(*out));
   snprintf(out->state, sizeof(out->state), "%s", g_kb_breaker_state);
}

int handle_kb_build(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "kb.build");
}
int handle_kb_update(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "kb.update");
}
int handle_kb_ingest(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "kb.ingest");
}
int handle_kb_docs_push(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "kb.docs.push");
}
int handle_kb_ingest_status(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "kb.ingest.status");
}
int handle_kb_reembed(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "kb.reembed");
}
int handle_memory_embed(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "memory.embed");
}
int handle_kb_status(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "kb.status");
}
int handle_optimize_export(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "optimize.export");
}
int handle_optimize_promote(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "optimize.promote");
}
int handle_optimize_replay_record(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "optimize.replay_record");
}
int handle_calibration_readiness(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "calibration.readiness");
}
int handle_demotion_check(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "demotion.check");
}
int handle_ranker_export_view(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "ranker.export_view");
}
int handle_ranker_fit(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "ranker.fit");
}
int handle_workers(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "workers");
}
int handle_rules_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "rules.list");
}
int handle_rules_generate(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "rules.generate");
}
int handle_rules_delete(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "rules.delete");
}
int handle_skill_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.list");
}
int handle_skill_show(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.show");
}
int handle_skill_lint(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.lint");
}
int handle_skill_eval(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.eval");
}
int handle_skill_eval_exec(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.eval_exec");
}
int handle_skill_create(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.create");
}
int handle_skill_edit(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.edit");
}
int handle_skill_patch(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.patch");
}
int handle_skill_archive(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.archive");
}
int handle_skill_pin(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   cJSON *jpinned = cJSON_GetObjectItemCaseSensitive(req, "pinned");
   return stub_handler(conn, cJSON_IsTrue(jpinned) ? "skill.pin" : "skill.unpin");
}
int handle_skill_lifecycle(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.lifecycle");
}
int handle_skill_autostub(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "skill.autostub");
}
int handle_collab_rules_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "collab_rules.list");
}
int handle_collab_rules_list_active(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "collab_rules.list_active");
}
int handle_collab_rules_approve(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "collab_rules.approve");
}
int handle_collab_rules_reject(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "collab_rules.reject");
}
int handle_collab_rules_retire(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "collab_rules.retire");
}
int handle_wm_set(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "wm.set");
}
int handle_wm_get(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "wm.get");
}
int handle_wm_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "wm.list");
}
int handle_wm_context(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "wm.context");
}
int handle_primary_set(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "primary.set");
}
int handle_hosts_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "hosts.list");
}
int handle_embedders_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "embedders.list");
}
int handle_primary_get(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "primary.get");
}
int handle_primary_clear(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "primary.clear");
}
int handle_attempt_record(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "attempt.record");
}
int handle_attempt_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "attempt.list");
}
int handle_dashboard_metrics(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dashboard.metrics");
}
int handle_economizer_stats(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "economizer.stats");
}
int handle_dashboard_delegations(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dashboard.delegations");
}
int handle_dashboard_traces(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dashboard.traces");
}
int handle_dashboard_plans(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dashboard.plans");
}
int handle_dashboard_logs(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dashboard.logs");
}
int handle_dashboard_onboard(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dashboard.onboard");
}
int handle_dashboard_memory_stats(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dashboard.memory_stats");
}
int handle_lsp_diagnostics_summary(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "lsp.diagnostics_summary");
}
int handle_dashboard_all(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dashboard.all");
}
int handle_dashboard_audit(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dashboard.audit");
}
char *server_agent_list_json(void)
{
   return strdup("[]");
}
int handle_workspace_context(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "workspace.context");
}
int handle_workspace_add(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "workspace.add");
}
int handle_workspace_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "workspace.list");
}
int handle_workspace_get(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "workspace.get");
}
int handle_workspace_remove(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "workspace.remove");
}
int handle_workspace_mirror_sync(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "workspace.mirror-sync");
}
int handle_runner_poll(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "runner.poll");
}
int handle_runner_respond(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "runner.respond");
}
int handle_dogfood_tag(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dogfood.tag");
}
int handle_dogfood_review(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dogfood.review");
}
int handle_dogfood_report(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dogfood.report");
}
int handle_identity_show(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "identity.show");
}
int handle_identity_snapshot(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "identity.snapshot");
}
int handle_identity_diff(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "identity.diff");
}
int handle_tool_execute(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "tool.execute");
}
int handle_delegate(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "delegate");
}
int handle_delegate_aggregate(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "delegate.aggregate");
}
int handle_delegate_reservation_forget(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "delegate.reservation.forget");
}
int handle_delegate_cancel_unassigned(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "delegate.cancel_unassigned");
}
int handle_roundtable_review(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "roundtable.review");
}
int handle_dev_sweep(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "dev.sweep");
}
int handle_delegate_launch(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "delegate.launch");
}
int handle_delegate_status(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "delegate.status");
}
int handle_jobs_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "jobs.list");
}
int handle_jobs_status(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "jobs.status");
}
int handle_jobs_logs(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "jobs.logs");
}
int handle_jobs_cancel(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "jobs.cancel");
}
int handle_coord_job_start(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "job.start");
}
int handle_coord_job_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "job.list");
}
int handle_coord_job_status(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "job.status");
}
int handle_coord_job_cancel(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "job.cancel");
}
int handle_aux_config_show(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "aux.config_show");
}
int handle_aux_test(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "aux.test");
}
int handle_delegate_reply(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "delegate.reply");
}
int handle_delegate_log(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "delegate.log");
}
int handle_episode_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "episode.list");
}
int handle_agent_episodes(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.episodes");
}
int handle_chat_send_stream(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "chat.send_stream");
}

int handle_provider_connections(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "provider.connections");
}
int handle_provider_save_connection(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "provider.save_connection");
}
int handle_provider_remove_connection(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "provider.remove_connection");
}
int handle_provider_connection_models(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "provider.connection_models");
}
int handle_agent_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.list");
}
int handle_agent_add(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.add");
}
int handle_agent_local(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.local");
}
int handle_agent_remove(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.remove");
}
int handle_agent_enable(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.enable");
}
int handle_agent_roles(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.roles");
}
int handle_agent_personas(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.personas");
}
int handle_agent_set(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.set");
}
int handle_agent_disable(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.disable");
}
int handle_agent_probe(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.probe");
}
int handle_agent_stats(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.stats");
}
int handle_agent_generate(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.generate");
}
int handle_agent_draft(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.draft");
}
int handle_agent_setup(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.setup");
}
int handle_agent_setup_poll(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.setup_poll");
}
int handle_agent_cli_oauth_start(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.cli_oauth_start");
}
int handle_agent_cli_oauth_code(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.cli_oauth_code");
}
int handle_agent_cli_oauth_poll(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "model.cli_oauth_poll");
}

int handle_mcp_tools_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "mcp.tools_list");
}

int handle_mcp_tools_wait(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "mcp.tools_wait");
}

int handle_mcp_call(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "mcp.call");
}

int handle_get_help(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "help.get");
}

int handle_mcp_audit(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "mcp.audit");
}

int handle_mcp_recheck(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "mcp.recheck");
}

int handle_toolset_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "toolset.list");
}

int handle_toolset_show(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "toolset.show");
}

int handle_toolset_resolve(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "toolset.resolve");
}

int handle_cron_list(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "cron.list");
}
int handle_cron_add(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "cron.add");
}
int handle_cron_show(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "cron.show");
}
int handle_cron_history(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "cron.history");
}
int handle_cron_run(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "cron.run");
}
int handle_cron_enable(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "cron.enable");
}
int handle_cron_disable(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "cron.disable");
}
int handle_cron_remove(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   return stub_handler(conn, "cron.remove");
}

int is_safe_id(const char *s)
{
   (void)s;
   return 1;
}

char *shell_quote(const char *raw)
{
   return strdup(raw ? raw : "");
}

static int test_config_secret_store(const char *name, const char *value)
{
   assert(name &&
          (strcmp(name, "AIMEE_KB_API_BEARER_TOKEN") == 0 || strcmp(name, "AIMEE_KB_CONN") == 0 ||
           strcmp(name, "AIMEE_KB_SERVICE_IDENTITY_TOKEN") == 0));
   g_config_secret_store_calls++;
   g_config_secret_store_configured = value && value[0] ? 1 : 0;
   return value && value[0] ? vault_runtime_secret_set(name, value)
                            : vault_runtime_secret_delete(name);
}

void session_state_load(session_state_t *state, const char *sid)
{
   (void)sid;
   memset(state, 0, sizeof(*state));
}

void session_state_save(const session_state_t *state, const char *sid)
{
   (void)sid;
   if (state)
   {
      g_saved_state = *state;
      g_session_state_save_calls++;
   }
}

int worktree_create_sibling(const char *git_root, const char *session_id, const char *work_name)
{
   (void)git_root;
   (void)session_id;
   (void)work_name;
   return 0;
}

int worktree_sibling_path(const char *git_root, const char *session_id, const char *work_name,
                          char *out, size_t out_len)
{
   (void)work_name;
   snprintf(out, out_len, "%s/.aimee/worktrees/%.8s/main", git_root, session_id);
   return 0;
}

const char *worktree_for_cwd(const session_state_t *state, const char *cwd)
{
   if (!state || !cwd)
      return NULL;
   for (int i = 0; i < state->worktree_count; i++)
   {
      size_t len = strlen(state->worktrees[i].git_root);
      if (strncmp(cwd, state->worktrees[i].git_root, len) == 0 &&
          (cwd[len] == '/' || cwd[len] == '\0'))
         return state->worktrees[i].worktree_path;
   }
   return NULL;
}

int pre_tool_check_registered_tool(const char *tool_name, const char *tool_input,
                                   session_state_t *state, const char *mode, const char *cwd,
                                   char *message, size_t size)
{
   return pre_tool_check(tool_name, tool_input, state, mode, cwd, message, size);
}

int pre_tool_check(const char *tool_name, const char *tool_input, session_state_t *state,
                   const char *guardrail_mode, const char *cwd, char *msg, size_t msg_len)
{
   (void)tool_name;
   (void)tool_input;
   (void)guardrail_mode;
   (void)cwd;
   if (state)
   {
      g_pre_tool_state = *state;
      g_pre_tool_seen_state = 1;
   }
   if (msg_len > 0)
      msg[0] = '\0';
   if (g_hook_remote)
   {
      assert(g_hook_bound);
      assert(!strcmp(cwd, g_hook_remote == 2 ? "/server/approved/repo" : g_hook_bound_cwd));
      int ec = -1;
      const workspace_provider_t *p = workspace_provider_active();
      char *out = p->exec_shell(p, "git rev-parse --show-toplevel", &ec);
      assert(ec == 0 && out && strcmp(out, "/client/only/repo\n") == 0);
      free(out);
      if (g_hook_guard_result)
         snprintf(msg, msg_len, "verification required");
   }
   return g_hook_guard_result;
}

static int g_policy_session_calls;
static int g_policy_session_reject;
static char g_policy_attempt[512], g_policy_arguments[1024];
int policy_check_session_tool(const char *session, const char *tool, const char *arguments,
                              const char *attempt, char *reason, size_t reason_len)
{
   assert(session && tool && arguments);
   snprintf(g_policy_attempt, sizeof g_policy_attempt, "%s", attempt ? attempt : "");
   snprintf(g_policy_arguments, sizeof g_policy_arguments, "%s", arguments);
   g_policy_session_calls++;
   if (g_policy_session_reject)
      snprintf(reason, reason_len, "session policy denied");
   return g_policy_session_reject;
}

static int g_client_non_git_workspace;
int pre_tool_check_client_workspace(const char *tool_name, const char *tool_input,
                                    session_state_t *state, const char *guardrail_mode,
                                    const char *cwd, char *msg, size_t msg_len,
                                    int client_non_git_workspace)
{
   g_client_non_git_workspace = client_non_git_workspace;
   return pre_tool_check(tool_name, tool_input, state, guardrail_mode, cwd, msg, msg_len);
}

void post_tool_update(const char *tool_name, const char *tool_input, session_state_t *state)
{
   (void)tool_name;
   (void)tool_input;
   (void)state;
}

static void test_invalid_json(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   cJSON *json = dispatch_json(ctx, conn, "{", 1);
   assert(strcmp(cJSON_GetObjectItem(json, "status")->valuestring, "error") == 0);
   assert(strcmp(cJSON_GetObjectItem(json, "message")->valuestring, "invalid JSON") == 0);
   cJSON_Delete(json);
   free(conn);
   free(ctx);
}

static void test_invalid_json_utf8(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   static const char invalid[] = "{\"method\":\"status\",\"extra\":\"\xff\"}";
   cJSON *json = dispatch_json(ctx, conn, invalid, sizeof(invalid) - 1);
   assert(strcmp(cJSON_GetObjectItem(json, "message")->valuestring,
                 "invalid JSON: input is not valid UTF-8") == 0);
   assert(strcmp(cJSON_GetObjectItem(json, "kind")->valuestring, SERVER_ERR_INVALID_ARGUMENT) == 0);
   cJSON_Delete(json);
   free(conn);
   free(ctx);
}

static void test_missing_method(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   cJSON *json =
       dispatch_json(ctx, conn, "{\"request_id\":\"r1\"}", strlen("{\"request_id\":\"r1\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "message")->valuestring, "missing method") == 0);
   cJSON_Delete(json);
   free(conn);
   free(ctx);
}

static void test_oversized_payload(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   size_t size = LIMIT_MEMORY + 64;
   char *msg = malloc(size + 1);
   assert(msg != NULL);
   snprintf(msg, size + 1, "{\"method\":\"memory.list\",\"pad\":\"");
   size_t used = strlen(msg);
   memset(msg + used, 'a', size - used - 2);
   msg[size - 2] = '"';
   msg[size - 1] = '}';
   msg[size] = '\0';
   cJSON *json = dispatch_json(ctx, conn, msg, size);
   assert(strstr(cJSON_GetObjectItem(json, "message")->valuestring, "PAYLOAD_TOO_LARGE") != NULL);
   assert(strcmp(cJSON_GetObjectItem(json, "kind")->valuestring, SERVER_ERR_PAYLOAD_TOO_LARGE) ==
          0);
   cJSON_Delete(json);
   free(msg);
   free(conn);
   free(ctx);
}

static void test_excessive_json_depth_is_invalid_argument(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);

   const char *prefix = "{\"method\":\"status\",\"extra\":";
   size_t depth = JSON_MAX_DEPTH + 2;
   size_t size = strlen(prefix) + depth + 1 + depth + 1;
   char *msg = malloc(size + 1);
   assert(msg != NULL);
   size_t off = 0;
   memcpy(msg + off, prefix, strlen(prefix));
   off += strlen(prefix);
   memset(msg + off, '[', depth);
   off += depth;
   msg[off++] = '0';
   memset(msg + off, ']', depth);
   off += depth;
   msg[off++] = '}';
   msg[off] = '\0';
   assert(off == size);

   cJSON *json = dispatch_json(ctx, conn, msg, size);
   assert(strstr(cJSON_GetObjectItem(json, "message")->valuestring, "PAYLOAD_MALFORMED") != NULL);
   assert(strcmp(cJSON_GetObjectItem(json, "kind")->valuestring, SERVER_ERR_INVALID_ARGUMENT) == 0);
   cJSON_Delete(json);
   free(msg);
   free(conn);
   free(ctx);
}

static void test_large_delegate_payload_within_limit(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   conn->peer_uid = getuid();
   conn->capabilities = CAPS_AUTHENTICATED;

   size_t size = (2 * 1024 * 1024) + 256;
   char *msg = malloc(size + 1);
   assert(msg != NULL);
   snprintf(msg, size + 1, "{\"method\":\"delegate\",\"prompt\":\"");
   size_t used = strlen(msg);
   memset(msg + used, 'a', size - used - 2);
   msg[size - 2] = '"';
   msg[size - 1] = '}';
   msg[size] = '\0';

   cJSON *json = dispatch_json(ctx, conn, msg, size);
   assert(strcmp(cJSON_GetObjectItem(json, "status")->valuestring, "ok") == 0);
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "delegate") == 0);
   cJSON_Delete(json);
   free(msg);
   free(conn);
   free(ctx);
}

static void test_large_mcp_call_payload_within_limit(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   conn->peer_uid = getuid();
   conn->capabilities = CAPS_AUTHENTICATED;

   size_t size = LIMIT_DEFAULT + 64;
   char *msg = malloc(size + 1);
   assert(msg != NULL);
   snprintf(msg, size + 1,
            "{\"method\":\"mcp.call\",\"tool\":\"roundtable_review\",\"arguments\":{\"diff\":\"");
   size_t used = strlen(msg);
   memset(msg + used, 'a', size - used - 4);
   msg[size - 4] = '"';
   msg[size - 3] = '}';
   msg[size - 2] = '}';
   msg[size - 1] = '\0';

   cJSON *json = dispatch_json(ctx, conn, msg, strlen(msg));
   assert(strcmp(cJSON_GetObjectItem(json, "status")->valuestring, "ok") == 0);
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "mcp.call") == 0);
   cJSON_Delete(json);
   free(msg);
   free(conn);
   free(ctx);
}

static void test_large_roundtable_payload_within_limit(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   conn->peer_uid = getuid();
   conn->capabilities = CAPS_AUTHENTICATED;

   size_t size = LIMIT_DEFAULT + 64;
   char *msg = malloc(size + 1);
   assert(msg != NULL);
   snprintf(msg, size + 1, "{\"method\":\"roundtable.review\",\"artifact\":\"");
   size_t used = strlen(msg);
   memset(msg + used, 'a', size - used - 2);
   msg[size - 2] = '"';
   msg[size - 1] = '}';
   msg[size] = '\0';

   cJSON *json = dispatch_json(ctx, conn, msg, size);
   assert(strcmp(cJSON_GetObjectItem(json, "status")->valuestring, "ok") == 0);
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "roundtable.review") == 0);
   cJSON_Delete(json);
   free(msg);
   free(conn);
   free(ctx);
}

static void test_unknown_method(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   cJSON *json = dispatch_json(ctx, conn, "{\"method\":\"unknown.method\"}",
                               strlen("{\"method\":\"unknown.method\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "message")->valuestring, "unknown method") == 0);
   assert(strcmp(cJSON_GetObjectItem(json, "code")->valuestring, "UNKNOWN_METHOD") == 0);
   assert(strcmp(cJSON_GetObjectItem(json, "method")->valuestring, "unknown.method") == 0);
   cJSON_Delete(json);
   free(conn);
   free(ctx);
}

static void test_removed_storage_named_migration_alias(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   conn->capabilities = CAPS_AUTHENTICATED;

   cJSON *json = dispatch_json(ctx, conn, "{\"method\":\"migrate.kb_store_to_postgres\"}",
                               strlen("{\"method\":\"migrate.kb_store_to_postgres\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "message")->valuestring, "unknown method") == 0);
   assert(strcmp(cJSON_GetObjectItem(json, "code")->valuestring, "UNKNOWN_METHOD") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"migrate.v2\",\"source_path\":\"/tmp/x\"}",
                        strlen("{\"method\":\"migrate.v2\",\"source_path\":\"/tmp/x\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "message")->valuestring, "unknown method") == 0);
   assert(strcmp(cJSON_GetObjectItem(json, "code")->valuestring, "UNKNOWN_METHOD") == 0);
   cJSON_Delete(json);

   free(conn);
   free(ctx);
}

static void test_authz_denied_shape(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   conn->peer_uid = 4242;
   conn->capabilities = 0;
   cJSON *json = dispatch_json(ctx, conn, "{\"method\":\"tool.execute\"}",
                               strlen("{\"method\":\"tool.execute\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "code")->valuestring, "AUTHZ_DENIED") == 0);
   assert(strcmp(cJSON_GetObjectItem(json, "method")->valuestring, "tool.execute") == 0);
   assert(strstr(cJSON_GetObjectItem(json, "principal")->valuestring, "uid:4242") != NULL);
   assert(cJSON_GetObjectItem(json, "required_caps") != NULL);
   assert(cJSON_GetObjectItem(json, "held_caps") != NULL);
   cJSON_Delete(json);
   free(conn);
   free(ctx);
}

/* One eval row as the telemetry stage would answer it: a status, a field count,
 * then each value length-prefixed. The eleven values are the order
 * db1_eval_results_list lays out its slots in.
 *
 * Built here rather than stubbing db1_eval_results_list, because that function
 * shares an object file with the token-audit and insights readers this test
 * needs -- see .wire_eval.py. The upside is that the client's own encoding and
 * decoding run for real.
 */
static uint8_t g_eval_reply[512];
static uint32_t g_eval_reply_len;

static void eval_reply_build(void)
{
   static const char *const values[11] = {
       "delegate",             /* suite */
       "dispatch",             /* task_name */
       "test-agent",           /* agent_name */
       "full",                 /* ablation */
       "1",                    /* success */
       "0",                    /* turns */
       "3",                    /* tool_calls */
       "1",                    /* tool_call_failures */
       "2",                    /* rescue_recoveries */
       "11",                   /* latency_ms */
       "2026-05-25T00:00:00Z", /* created_at */
   };
   uint32_t at = 0;
   aimee_db1_put_u32(g_eval_reply + at, (uint32_t)AIMEE_DB1_STATUS_OK);
   at += 4u;
   aimee_db1_put_u32(g_eval_reply + at, 11u);
   at += 4u;
   for (unsigned i = 0; i < 11u; ++i)
   {
      uint32_t n = (uint32_t)strlen(values[i]);
      assert(at + 4u + n <= sizeof g_eval_reply);
      aimee_db1_put_u32(g_eval_reply + at, n);
      at += 4u;
      memcpy(g_eval_reply + at, values[i], n);
      at += n;
   }
   g_eval_reply_len = at;
}

static void test_routing(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   conn->capabilities = CAPS_AUTHENTICATED;

   cJSON *json = dispatch_json(ctx, conn, "{\"method\":\"server.info\"}",
                               strlen("{\"method\":\"server.info\"}"));
   assert(cJSON_GetObjectItem(json, "protocol_version") != NULL);
   cJSON *methods = cJSON_GetObjectItem(json, "methods");
   assert(cJSON_IsArray(methods));
   int has_delegate_status = 0;
   int has_delegate_launch = 0;
   int has_launch_run = 0;
   int has_jobs_logs = 0;
   int has_coord_job_status = 0;
   int has_dogfood_review = 0;
   int has_eval_run = 0;
   int has_cron_run = 0;
   int has_cron_add = 0;
   int has_trajectory_export = 0;
   int has_trajectory_batch = 0;
   int has_skill_eval_exec = 0;
   cJSON *m;
   cJSON_ArrayForEach(m, methods)
   {
      if (cJSON_IsString(m) && strcmp(m->valuestring, "delegate.status") == 0)
         has_delegate_status = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "delegate.launch") == 0)
         has_delegate_launch = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "launch.run") == 0)
         has_launch_run = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "jobs.logs") == 0)
         has_jobs_logs = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "job.status") == 0)
         has_coord_job_status = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "dogfood.review") == 0)
         has_dogfood_review = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "eval.run") == 0)
         has_eval_run = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "cron.run") == 0)
         has_cron_run = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "cron.add") == 0)
         has_cron_add = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "trajectory.export") == 0)
         has_trajectory_export = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "trajectory.batch") == 0)
         has_trajectory_batch = 1;
      if (cJSON_IsString(m) && strcmp(m->valuestring, "skill.eval_exec") == 0)
         has_skill_eval_exec = 1;
   }
   assert(has_delegate_status);
   assert(has_delegate_launch);
   assert(has_launch_run);
   assert(has_jobs_logs);
   assert(has_coord_job_status);
   assert(has_dogfood_review);
   assert(has_eval_run);
   assert(has_cron_run);
   assert(has_cron_add);
   assert(has_trajectory_export);
   assert(has_trajectory_batch);
   assert(has_skill_eval_exec);
   cJSON_Delete(json);

   json =
       dispatch_json(ctx, conn, "{\"method\":\"help.get\"}", strlen("{\"method\":\"help.get\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "help.get") == 0);
   assert(strcmp(g_last_handler, "help.get") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"session.list\"}",
                        strlen("{\"method\":\"session.list\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "session.list") == 0);
   assert(strcmp(g_last_handler, "session.list") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"session.brief\"}",
                        strlen("{\"method\":\"session.brief\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "session.brief") == 0);
   assert(strcmp(g_last_handler, "session.brief") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"trajectory.export\",\"session_id\":\"s1\"}",
                        strlen("{\"method\":\"trajectory.export\",\"session_id\":\"s1\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "trajectory.export") == 0);
   assert(strcmp(g_last_handler, "trajectory.export") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"trajectory.batch\",\"tasks_path\":\"tasks\"}",
                        strlen("{\"method\":\"trajectory.batch\",\"tasks_path\":\"tasks\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "trajectory.batch") == 0);
   assert(strcmp(g_last_handler, "trajectory.batch") == 0);
   cJSON_Delete(json);

   /* Auditable-correctness P1: /v1/audit/trace's op must resolve to the
    * server-side KB-forward handler (regression guard for the bug where the
    * cloned KB-proxy route never reached the KB). */
   json = dispatch_json(
       ctx, conn, "{\"method\":\"evidence.trace_retrieval_event\",\"turn_id\":\"t1\"}",
       strlen("{\"method\":\"evidence.trace_retrieval_event\",\"turn_id\":\"t1\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring,
                 "evidence.trace_retrieval_event") == 0);
   assert(strcmp(g_last_handler, "evidence.trace_retrieval_event") == 0);
   cJSON_Delete(json);

   /* Auditable-correctness P2: /v1/audit/provenance's op must likewise resolve to
    * its server-side KB-forward handler. */
   json = dispatch_json(
       ctx, conn, "{\"method\":\"evidence.provenance_retrieval_event\",\"turn_id\":\"t1\"}",
       strlen("{\"method\":\"evidence.provenance_retrieval_event\",\"turn_id\":\"t1\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring,
                 "evidence.provenance_retrieval_event") == 0);
   assert(strcmp(g_last_handler, "evidence.provenance_retrieval_event") == 0);
   cJSON_Delete(json);

   /* Auditable-correctness P3: /v1/audit/fidelity's op must likewise resolve to
    * its server-side KB-forward handler. */
   json = dispatch_json(
       ctx, conn, "{\"method\":\"evidence.fidelity_retrieval_event\",\"turn_id\":\"t1\"}",
       strlen("{\"method\":\"evidence.fidelity_retrieval_event\",\"turn_id\":\"t1\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring,
                 "evidence.fidelity_retrieval_event") == 0);
   assert(strcmp(g_last_handler, "evidence.fidelity_retrieval_event") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"rules.delete\",\"id\":1}",
                        strlen("{\"method\":\"rules.delete\",\"id\":1}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "rules.delete") == 0);
   assert(strcmp(g_last_handler, "rules.delete") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"skill.list\"}",
                        strlen("{\"method\":\"skill.list\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "skill.list") == 0);
   assert(strcmp(g_last_handler, "skill.list") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"skill.show\",\"name\":\"review\"}",
                        strlen("{\"method\":\"skill.show\",\"name\":\"review\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "skill.show") == 0);
   assert(strcmp(g_last_handler, "skill.show") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"skill.eval_exec\",\"name\":\"review\"}",
                        strlen("{\"method\":\"skill.eval_exec\",\"name\":\"review\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "skill.eval_exec") == 0);
   assert(strcmp(g_last_handler, "skill.eval_exec") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn,
                        "{\"method\":\"skill.patch\",\"name\":\"review\","
                        "\"old_string\":\"a\",\"new_string\":\"b\"}",
                        strlen("{\"method\":\"skill.patch\",\"name\":\"review\","
                               "\"old_string\":\"a\",\"new_string\":\"b\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "skill.patch") == 0);
   assert(strcmp(g_last_handler, "skill.patch") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"skill.unpin\",\"name\":\"review\"}",
                        strlen("{\"method\":\"skill.unpin\",\"name\":\"review\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "skill.unpin") == 0);
   assert(strcmp(g_last_handler, "skill.unpin") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"skill.lifecycle\"}",
                        strlen("{\"method\":\"skill.lifecycle\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "skill.lifecycle") == 0);
   assert(strcmp(g_last_handler, "skill.lifecycle") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"skill.autostub\"}",
                        strlen("{\"method\":\"skill.autostub\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "skill.autostub") == 0);
   assert(strcmp(g_last_handler, "skill.autostub") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"delegate.status\",\"job_id\":1}",
                        strlen("{\"method\":\"delegate.status\",\"job_id\":1}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "delegate.status") == 0);
   assert(strcmp(g_last_handler, "delegate.status") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"roundtable.review\",\"prompt\":\"draft\"}",
                        strlen("{\"method\":\"roundtable.review\",\"prompt\":\"draft\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "roundtable.review") == 0);
   assert(strcmp(g_last_handler, "roundtable.review") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"delegate.launch\"}",
                        strlen("{\"method\":\"delegate.launch\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "delegate.launch") == 0);
   assert(strcmp(g_last_handler, "delegate.launch") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"jobs.logs\",\"job_id\":1}",
                        strlen("{\"method\":\"jobs.logs\",\"job_id\":1}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "jobs.logs") == 0);
   assert(strcmp(g_last_handler, "jobs.logs") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"job.status\",\"job_id\":1}",
                        strlen("{\"method\":\"job.status\",\"job_id\":1}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "job.status") == 0);
   assert(strcmp(g_last_handler, "job.status") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"eval.run\",\"suite_dir\":\"evals/delegate\"}",
                        strlen("{\"method\":\"eval.run\",\"suite_dir\":\"evals/delegate\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "status")->valuestring, "ok") == 0);
   cJSON *run_results = cJSON_GetObjectItem(json, "results");
   assert(cJSON_IsArray(run_results));
   cJSON *run_row = cJSON_GetArrayItem(run_results, 0);
   assert(cJSON_GetObjectItem(run_row, "rescue_recoveries")->valueint == 2);
   cJSON_Delete(json);

   eval_reply_build();
   module_bus_stub_reply_bytes(g_eval_reply, g_eval_reply_len);
   json = dispatch_json(ctx, conn, "{\"method\":\"eval.results\"}",
                        strlen("{\"method\":\"eval.results\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "status")->valuestring, "ok") == 0);
   cJSON *rows = cJSON_GetObjectItem(json, "results");
   assert(cJSON_IsArray(rows));
   cJSON *row = cJSON_GetArrayItem(rows, 0);
   assert(cJSON_GetObjectItem(row, "rescue_recoveries")->valueint == 2);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn, "{\"method\":\"cron.run\",\"job_id\":\"pulse\"}",
                        strlen("{\"method\":\"cron.run\",\"job_id\":\"pulse\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "cron.run") == 0);
   assert(strcmp(g_last_handler, "cron.run") == 0);
   cJSON_Delete(json);

   json = dispatch_json(ctx, conn,
                        "{\"method\":\"cron.add\",\"job_id\":\"pulse\",\"schedule\":\"every "
                        "10m\",\"mode\":\"script\",\"script\":\"echo OK\"}",
                        strlen("{\"method\":\"cron.add\",\"job_id\":\"pulse\",\"schedule\":\"every "
                               "10m\",\"mode\":\"script\",\"script\":\"echo OK\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "route")->valuestring, "cron.add") == 0);
   assert(strcmp(g_last_handler, "cron.add") == 0);
   cJSON_Delete(json);

   free(conn);
   free(ctx);
}

static void test_init_route_through_server_to_kb(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   conn->capabilities = CAPS_AUTHENTICATED;

   g_last_exec_cmd[0] = '\0';
   g_exec_timeout_ms = 0;
   cJSON *json =
       dispatch_json(ctx, conn, "{\"method\":\"init.run\"}", strlen("{\"method\":\"init.run\"}"));
   assert(strcmp(cJSON_GetObjectItem(json, "status")->valuestring, "ok") == 0);
   assert(strstr(g_last_exec_cmd, "aimee-kb") != NULL);
   assert(strstr(g_last_exec_cmd, "--bootstrap-postgres --json") != NULL);
   assert(g_exec_timeout_ms == 300000);
   cJSON_Delete(json);

   free(conn);
   free(ctx);
}

static void test_launch_run_returns_provider_metadata(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   conn->capabilities = CAPS_AUTHENTICATED;

   /* No-arg `aimee` launch issues launch.run. With configuration stubbed to
    * zero-init, the response should still carry a session_id and the
    * default "claude" provider rather than the unported-command error. */
   snprintf(g_git_repo_root_prefix, sizeof(g_git_repo_root_prefix), "%s", "/tmp/proj");
   snprintf(g_git_repo_root_value, sizeof(g_git_repo_root_value), "%s", "/tmp/proj");
   memset(&g_saved_state, 0, sizeof(g_saved_state));
   g_session_state_save_calls = 0;

   cJSON *json = dispatch_json(ctx, conn, "{\"method\":\"launch.run\",\"cwd\":\"/tmp/proj/src\"}",
                               strlen("{\"method\":\"launch.run\",\"cwd\":\"/tmp/proj/src\"}"));
   cJSON *status = cJSON_GetObjectItem(json, "status");
   assert(status != NULL && cJSON_IsString(status));
   assert(strcmp(status->valuestring, "ok") == 0);
   cJSON *provider = cJSON_GetObjectItem(json, "provider");
   assert(provider != NULL && cJSON_IsString(provider));
   assert(strcmp(provider->valuestring, "claude") == 0);
   cJSON *sid = cJSON_GetObjectItem(json, "session_id");
   assert(sid != NULL && cJSON_IsString(sid));
   assert(strlen(sid->valuestring) > 0);
   cJSON *builtin = cJSON_GetObjectItem(json, "builtin");
   assert(builtin != NULL);
   assert(cJSON_IsBool(builtin) && cJSON_IsTrue(builtin));
   cJSON *worktree_cwd = cJSON_GetObjectItem(json, "worktree_cwd");
   assert(worktree_cwd != NULL && cJSON_IsString(worktree_cwd));
   assert(strstr(worktree_cwd->valuestring, "/tmp/proj/.aimee/worktrees/") != NULL);
   assert(strstr(worktree_cwd->valuestring, "/main/src") != NULL);
   assert(g_session_state_save_calls > 0);
   assert(g_saved_state.worktree_count == 1);
   cJSON_Delete(json);

   g_git_repo_root_prefix[0] = '\0';
   g_git_repo_root_value[0] = '\0';
   free(conn);
   free(ctx);
}

static cJSON *hook_test_register_workspace(const char *path)
{
   cJSON *saved = cJSON_CreateObject();
   cJSON_AddItemToObject(saved, "workspaces", config_client_value_copy("workspaces"));
   cJSON_AddNumberToObject(saved, "workspace_count", config_workspace_count());
   cJSON *paths = cJSON_CreateArray();
   cJSON_AddItemToArray(paths, cJSON_CreateString(path));
   assert(config_client_set_value("workspaces", paths) == 0);
   assert(config_set_workspace_count(1) == 0);
   return saved;
}

static void hook_test_restore_workspaces(cJSON *saved)
{
   cJSON *paths = cJSON_DetachItemFromObjectCaseSensitive(saved, "workspaces");
   assert(config_client_set_value("workspaces", paths ? paths : cJSON_CreateArray()) == 0);
   assert(config_set_workspace_count(cJSON_GetObjectItem(saved, "workspace_count")->valueint) == 0);
   cJSON_Delete(saved);
}

static void test_hooks_pre_recovers_worktree_mapping_from_cwd(void)
{
   cJSON *saved_workspaces = hook_test_register_workspace("/workspace/project");
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);

   snprintf(g_git_repo_root_prefix, sizeof(g_git_repo_root_prefix), "%s", "/workspace/project");
   snprintf(g_git_repo_root_value, sizeof(g_git_repo_root_value), "%s", "/workspace/project");
   memset(&g_saved_state, 0, sizeof(g_saved_state));
   memset(&g_pre_tool_state, 0, sizeof(g_pre_tool_state));
   g_session_state_save_calls = 0;
   g_pre_tool_seen_state = 0;

   const char *req = "{\"method\":\"hooks.pre\",\"session_id\":\"sessabcdef\","
                     "\"tool_name\":\"Read\",\"tool_input\":{},\"cwd\":\"/workspace/project/src\"}";
   cJSON *json = dispatch_json(ctx, conn, req, strlen(req));
   assert(strcmp(cJSON_GetObjectItem(json, "status")->valuestring, "ok") == 0);
   assert(g_pre_tool_seen_state == 1);
   assert(g_pre_tool_state.worktree_count == 1);
   assert(strcmp(g_pre_tool_state.worktrees[0].git_root, "/workspace/project") == 0);
   assert(strcmp(g_pre_tool_state.worktrees[0].worktree_path,
                 "/workspace/project/.aimee/worktrees/sessabcd/main") == 0);
   assert(g_session_state_save_calls == 1);
   assert(g_saved_state.worktree_count == 1);
   cJSON_Delete(json);

   g_git_repo_root_prefix[0] = '\0';
   g_git_repo_root_value[0] = '\0';
   free(conn);
   free(ctx);
   hook_test_restore_workspaces(saved_workspaces);
}

static void test_hooks_pre_unregistered_workspace(void)
{
   cJSON *saved_workspaces = hook_test_register_workspace("/workspace/project");
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx && conn);
   g_pre_tool_seen_state = 0;
   g_session_state_save_calls = 0;
   const char *req = "{\"method\":\"hooks.pre\",\"session_id\":\"outside\","
                     "\"tool_name\":\"Read\",\"tool_input\":{},"
                     "\"cwd\":\"/workspace/project-other\",\"request_id\":\"scope-test\"}";
   cJSON *json = dispatch_json(ctx, conn, req, strlen(req));
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(json, "status")), "ok") == 0);
   assert(cJSON_GetObjectItem(json, "exit_code")->valueint == 0);
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(json, "request_id")), "scope-test") == 0);
   assert(g_pre_tool_seen_state == 0);
   assert(g_session_state_save_calls == 0);
   cJSON_Delete(json);
   free(conn);
   free(ctx);
   hook_test_restore_workspaces(saved_workspaces);
}

static void test_hooks_pre_remote_workspace_scope(void)
{
   cJSON *saved_workspaces = hook_test_register_workspace("/client/only/repo");
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx && conn);
   const char *tools[] = {"Bash", "exec_command", "functions.exec_command"};
   const char *keys[] = {"workdir", "cwd", "working_dir", "working_directory"};
   g_hook_remote = 1;
   cJSON *saved_git_policy = config_client_value_copy("require_aimee_git");
   assert(config_client_set_value("require_aimee_git", cJSON_CreateFalse()) == 0);
   g_hook_probe_calls = 0;
   for (size_t t = 0; t < sizeof(tools) / sizeof(tools[0]); t++)
      for (size_t k = 0; k <= sizeof(keys) / sizeof(keys[0]); k++)
         for (int deny = 0; deny < 2; deny++)
         {
            g_hook_guard_result = deny ? 2 : 0;
            run_cmd_set_cwd("/previous/request");
            cJSON *req = cJSON_CreateObject();
            cJSON_AddStringToObject(req, "method", "hooks.pre");
            cJSON_AddStringToObject(req, "session_id", "remote-hook-test");
            cJSON_AddStringToObject(req, "cwd", k == 4 ? "/client/only/repo" : "/launcher/cwd");
            cJSON_AddStringToObject(req, "tool_name", tools[t]);
            cJSON *input = cJSON_CreateObject();
            cJSON_AddStringToObject(input, t ? "cmd" : "command", "git push origin feature");
            if (k < 4)
               cJSON_AddStringToObject(input, keys[k], "/client/only/repo");
            else
               cJSON_AddStringToObject(input, "workdir", "");
            /* Both wire encodings are accepted by the production hook. */
            if (deny)
            {
               char *encoded = cJSON_PrintUnformatted(input);
               cJSON_AddStringToObject(req, "tool_input", encoded);
               free(encoded);
               cJSON_Delete(input);
            }
            else
               cJSON_AddItemToObject(req, "tool_input", input);
            char *encoded = cJSON_PrintUnformatted(req);
            cJSON *reply = dispatch_json(ctx, conn, encoded, strlen(encoded));
            assert(cJSON_GetObjectItem(reply, "exit_code")->valueint == g_hook_guard_result);
            assert(strcmp(g_hook_bound_cwd, "/client/only/repo") == 0);
            assert(strcmp(run_cmd_get_cwd(), "/previous/request") == 0);
            assert(!g_hook_bound);
            free(encoded);
            cJSON_Delete(reply);
            cJSON_Delete(req);
         }
   assert(g_hook_probe_calls == 30);
   g_hook_remote = 2;
   g_hook_bound = 1; /* A native callback already holds its producer's source. */
   g_hook_guard_result = 0;
   run_cmd_set_cwd("/previous/request");
   const char *mirror = "{\"method\":\"hooks.pre\",\"session_id\":\"mirror-hook-test\","
                        "\"cwd\":\"/client/only/repo\",\"tool_name\":\"Read\",\"tool_input\":{}}";
   cJSON *mirror_reply = dispatch_json(ctx, conn, mirror, strlen(mirror));
   assert(cJSON_GetObjectItem(mirror_reply, "exit_code")->valueint == 0);
   assert(g_hook_bound == 1 && g_hook_probe_calls == 31);
   assert(!strcmp(run_cmd_get_cwd(), "/previous/request"));
   cJSON_Delete(mirror_reply);
   const char *held = "{\"method\":\"hooks.pre\",\"session_id\":\"held-hook-test\","
                      "\"cwd\":\"/server/approved/repo\",\"tool_name\":\"Read\",\"tool_input\":{}}";
   mirror_reply = dispatch_json(ctx, conn, held, strlen(held));
   assert(cJSON_GetObjectItem(mirror_reply, "exit_code")->valueint == 0);
   assert(g_hook_bound == 1 && g_hook_probe_calls == 32);
   cJSON_Delete(mirror_reply);
   g_hook_bound = 0;
   g_hook_remote = -1; /* A registered mirror failed reconstruction. */
   g_pre_tool_seen_state = 0;
   g_session_state_save_calls = 0;
   run_cmd_set_cwd("/previous/request");
   const char *failed = "{\"method\":\"hooks.pre\",\"session_id\":\"remote-hook-test\","
                        "\"cwd\":\"/client/only/repo\",\"tool_name\":\"Read\","
                        "\"tool_input\":{},\"request_id\":\"failed-mirror\"}";
   cJSON *refused = dispatch_json(ctx, conn, failed, strlen(failed));
   assert(cJSON_GetObjectItem(refused, "exit_code")->valueint == 2);
   assert(
       !strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(refused, "request_id")), "failed-mirror"));
   assert(!g_pre_tool_seen_state && !g_session_state_save_calls && !g_hook_bound);
   assert(g_hook_probe_calls == 32);
   assert(!strcmp(run_cmd_get_cwd(), "/previous/request"));
   cJSON_Delete(refused);
   g_hook_remote = g_hook_guard_result = 0;
   assert(config_client_set_value("require_aimee_git",
                                  saved_git_policy ? saved_git_policy : cJSON_CreateTrue()) == 0);
   run_cmd_set_cwd(NULL);
   free(conn);
   free(ctx);
   hook_test_restore_workspaces(saved_workspaces);
}

static void test_hook_identity_session_binding(void)
{
   cJSON *saved_workspaces = hook_test_register_workspace("/tmp");
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx && conn);
   conn->peer_uid = 1000;
   hook_session_token_registry_reset();

   const char *start = "{\"method\":\"hooks.session_start\",\"session_id\":\"bound-session\","
                       "\"harness_client\":\"claude\",\"hook_input\":\"{}\"}";
   cJSON *json = dispatch_json(ctx, conn, start, strlen(start));
   const char *token = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "hook_token"));
   assert(token && strlen(token) == HOOK_SESSION_TOKEN_HEX_LEN);
   char saved[HOOK_SESSION_TOKEN_CAP];
   snprintf(saved, sizeof(saved), "%s", token);
   cJSON_Delete(json);

   g_policy_session_calls = 0;
   char pre[1024];
   snprintf(pre, sizeof(pre),
            "{\"method\":\"hooks.pre\",\"session_id\":\"bound-session\","
            "\"harness_client\":\"claude\",\"hook_token\":\"%s\","
            "\"client_non_git_workspace\":true,\"tool_name\":\"Read\",\"tool_input\":{},\"cwd\":\"/"
            "tmp\"}",
            saved);
   json = dispatch_json(ctx, conn, pre, strlen(pre));
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "hook_identity")),
                 "trusted") == 0);
   assert(g_client_non_git_workspace == 1);
   assert(g_policy_session_calls == 1);
   cJSON_Delete(json);

   g_policy_session_reject = 1;
   json = dispatch_json(ctx, conn, pre, strlen(pre));
   assert(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(json, "exit_code")) == 2);
   assert(g_policy_session_calls == 2);
   cJSON_Delete(json);
   g_policy_session_reject = 0;

   /* The canonical transport must retain the real policy attempt identity and
    * use the same authenticated harness/session decision owner. */
   cJSON *canonical = cJSON_Parse(pre);
   cJSON_DeleteItemFromObjectCaseSensitive(canonical, "tool_name");
   cJSON_DeleteItemFromObjectCaseSensitive(canonical, "tool_input");
   assert(cJSON_AddNumberToObject(canonical, "ir_version", 1));
   cJSON *intent = cJSON_AddObjectToObject(canonical, "hook");
   cJSON *call = cJSON_AddObjectToObject(intent, "call");
   assert(cJSON_AddStringToObject(call, "type", "tool_use"));
   assert(cJSON_AddStringToObject(call, "name", "Read"));
   char opaque_id[401];
   memset(opaque_id, 'x', 400);
   opaque_id[400] = 0;
   assert(cJSON_AddStringToObject(call, "tool_id", opaque_id));
   assert(cJSON_AddItemToObject(call, "input", cJSON_Parse("{\"value\":9007199254740993}")));
   char *encoded = cJSON_PrintUnformatted(canonical);
   json = dispatch_json(ctx, conn, encoded, strlen(encoded));
   assert(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(json, "exit_code")) == 0);
   assert(!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(json, "hook_identity")), "trusted"));
   assert(g_policy_session_calls == 3);
   assert(!strcmp(g_policy_attempt, opaque_id));
   assert(strstr(g_policy_arguments, "9007199254740993"));
   cJSON_Delete(json);
   free(encoded);
   assert(cJSON_AddStringToObject(call, "namespace", "foreign"));
   encoded = cJSON_PrintUnformatted(canonical);
   g_session_state_save_calls = 0;
   json = dispatch_json(ctx, conn, encoded, strlen(encoded));
   assert(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(json, "exit_code")) == 2);
   assert(g_policy_session_calls == 3 && !g_session_state_save_calls);
   cJSON_Delete(json);
   free(encoded);
   cJSON_Delete(canonical);

   /* The same secret cannot claim a different harness or session. */
   char mismatch[1024];
   snprintf(mismatch, sizeof(mismatch),
            "{\"method\":\"hooks.pre\",\"session_id\":\"other-session\","
            "\"harness_client\":\"claude\",\"hook_token\":\"%s\","
            "\"client_non_git_workspace\":true,\"tool_name\":\"Read\",\"tool_input\":{},\"cwd\":\"/"
            "tmp\"}",
            saved);
   json = dispatch_json(ctx, conn, mismatch, strlen(mismatch));
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "hook_identity")),
                 "untrusted") == 0);
   assert(g_client_non_git_workspace == 0);
   assert(g_policy_session_calls == 3);
   cJSON_Delete(json);

   hook_session_token_registry_reset();
   free(conn);
   free(ctx);
   hook_test_restore_workspaces(saved_workspaces);
}

/* Regression: the /v1 HTTP workers (server_http.c) build a memset-zeroed
 * server_conn_t, so conn->evloop is NULL and its fd is never registered with
 * any epoll set. Flushing a buffered response must NOT route that NULL loop
 * into the event layer — conn_update_events used to call
 * platform_evloop_mod(conn->evloop, ...) unconditionally, so epoll_ctl
 * dereferenced NULL and segfaulted the whole server on every buffered /v1
 * response (a crash-restart loop). conn_update_events now no-ops on NULL. */
static void test_conn_update_events_null_evloop(void)
{
   int fds[2];
   assert(pipe(fds) == 0);

   /* Case 1: NULL evloop (the HTTP-worker shape). Preload pending bytes so
    * server_send_response drains them via conn_flush, which is the path that
    * calls conn_update_events. The event layer must never see the NULL loop. */
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(conn != NULL);
   conn->fd = fds[1];
   conn->evloop = NULL;
   memcpy(conn->write_buf, "hello", 5);
   conn->write_len = 5;
   conn->write_pos = 0;

   g_evloop_mod_null_loop = 0;
   g_evloop_mod_nonnull_loop = 0;
   cJSON *resp = cJSON_CreateObject();
   cJSON_AddStringToObject(resp, "status", "ok");
   int rc = server_send_response(conn, resp);
   cJSON_Delete(resp);
   assert(rc == 0);                     /* response actually written */
   assert(g_evloop_mod_null_loop == 0); /* the fix: NULL loop never used */
   free(conn);

   /* Case 2 (positive control): an epoll-registered conn (non-NULL evloop)
    * must still have its interest set updated — the fix must not disable that
    * for real event-loop connections. */
   char marker;
   conn = calloc(1, sizeof(*conn));
   assert(conn != NULL);
   conn->fd = fds[1];
   conn->evloop = (platform_evloop_t *)&marker; /* non-NULL; stub never derefs */
   memcpy(conn->write_buf, "world", 5);
   conn->write_len = 5;
   conn->write_pos = 0;

   g_evloop_mod_null_loop = 0;
   g_evloop_mod_nonnull_loop = 0;
   resp = cJSON_CreateObject();
   cJSON_AddStringToObject(resp, "status", "ok");
   rc = server_send_response(conn, resp);
   cJSON_Delete(resp);
   assert(rc == 0);
   assert(g_evloop_mod_null_loop == 0);
   assert(g_evloop_mod_nonnull_loop == 1); /* registration still happens */
   free(conn);

   close(fds[0]);
   close(fds[1]);
   printf("test_conn_update_events_null_evloop: PASS\n");
}

/* Generic config RPCs may report whether a Vault record is configured, but
 * must never return the credential or route its mutation through aimee.yaml. */
static void test_config_secret_redaction_and_vault_write(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   conn->capabilities = CAP_SESSION_ADMIN;

   assert(vault_runtime_secret_set("AIMEE_KB_API_BEARER_TOKEN", "never-echo-config-secret") == 0);
   config_secret_writer_set(test_config_secret_store);
   g_config_secret_store_calls = 0;
   g_config_secret_store_configured = 0;

   const char *get_req = "{\"method\":\"config.get\",\"key\":\"kb_api_bearer_token\"}";
   cJSON *got = dispatch_json(ctx, conn, get_req, strlen(get_req));
   cJSON *value = cJSON_GetObjectItemCaseSensitive(got, "value");
   cJSON *secret = cJSON_GetObjectItemCaseSensitive(got, "secret");
   assert(cJSON_IsBool(value) && cJSON_IsTrue(value));
   assert(cJSON_IsBool(secret) && cJSON_IsTrue(secret));
   char *serialized = cJSON_PrintUnformatted(got);
   assert(serialized && strstr(serialized, "never-echo-config-secret") == NULL);
   free(serialized);
   cJSON_Delete(got);

   const char *set_req = "{\"method\":\"config.set\",\"key\":\"kb_api_bearer_token\","
                         "\"value\":\"never-echo-new-secret\"}";
   cJSON *set = dispatch_json(ctx, conn, set_req, strlen(set_req));
   assert(g_config_secret_store_calls == 1 && g_config_secret_store_configured == 1);
   value = cJSON_GetObjectItemCaseSensitive(set, "value");
   secret = cJSON_GetObjectItemCaseSensitive(set, "secret");
   assert(cJSON_IsBool(value) && cJSON_IsTrue(value));
   assert(cJSON_IsBool(secret) && cJSON_IsTrue(secret));
   serialized = cJSON_PrintUnformatted(set);
   assert(serialized && strstr(serialized, "never-echo-new-secret") == NULL);
   free(serialized);
   cJSON_Delete(set);
   const char *extra[] = {"kb_connection_string", "kb_service_identity_token"};
   for (size_t i = 0; i < 2; i++)
   {
      char request[256];
      snprintf(request, sizeof(request),
               "{\"method\":\"config.set\",\"key\":\"%s\",\"value\":\"synthetic-private-value\"}",
               extra[i]);
      cJSON *reply = dispatch_json(ctx, conn, request, strlen(request));
      assert(cJSON_IsTrue(cJSON_GetObjectItem(reply, "secret")));
      assert(cJSON_IsTrue(cJSON_GetObjectItem(reply, "value")));
      if (i == 0)
         assert(strcmp(cJSON_GetObjectItem(reply, "reload")->valuestring, "restart") == 0);
      serialized = cJSON_PrintUnformatted(reply);
      assert(serialized && !strstr(serialized, "synthetic-private-value"));
      free(serialized);
      cJSON_Delete(reply);
      int count = g_config_secret_store_calls;
      snprintf(request, sizeof(request),
               "{\"method\":\"config.set\",\"key\":\"%s\",\"value\":true}", extra[i]);
      reply = dispatch_json(ctx, conn, request, strlen(request));
      assert(g_config_secret_store_calls == count);
      cJSON_Delete(reply);
   }
   assert(vault_runtime_secret_delete("AIMEE_KB_CONN") == 0);
   assert(vault_runtime_secret_delete("AIMEE_KB_SERVICE_IDENTITY_TOKEN") == 0);
   assert(vault_runtime_secret_delete("AIMEE_KB_API_BEARER_TOKEN") == 0);
   config_secret_writer_set(NULL);
   free(conn);
   free(ctx);
   printf("test_config_secret_redaction_and_vault_write: PASS\n");
}

/* Regression: API bearer enrollment is Vault-owned and sequential enrollment
 * must not overwrite the first token or write credentials to configuration. */
static void test_api_enroll_preserves_sequential_bearers(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   conn->capabilities = CAP_SESSION_ADMIN;

   assert(vault_runtime_secret_set("AIMEE_API_BEARER_TOKEN", "primary-test-bearer") == 0);
   server_http_set_bearer_extra(NULL, 0);

   const char *request = "{\"method\":\"api.enroll_bearer\"}";
   cJSON *first = dispatch_json(ctx, conn, request, strlen(request));
   assert(strcmp(cJSON_GetObjectItem(first, "status")->valuestring, "ok") == 0);
   assert(cJSON_GetObjectItem(first, "enrolled_count")->valueint == 1);
   char first_bearer[256];
   snprintf(first_bearer, sizeof(first_bearer), "%s",
            cJSON_GetObjectItem(first, "bearer_token")->valuestring);
   cJSON_Delete(first);

   cJSON *second = dispatch_json(ctx, conn, request, strlen(request));
   assert(strcmp(cJSON_GetObjectItem(second, "status")->valuestring, "ok") == 0);
   assert(cJSON_GetObjectItem(second, "enrolled_count")->valueint == 2);
   char second_bearer[256];
   snprintf(second_bearer, sizeof(second_bearer), "%s",
            cJSON_GetObjectItem(second, "bearer_token")->valuestring);
   cJSON_Delete(second);

   assert(strcmp(first_bearer, second_bearer) != 0);
   /* Enrolling touches Vault only; the configuration contract carries no
    * credential values. */
   char stored[256];
   assert(runtime_secret_get("AIMEE_API_BEARER_TOKEN_EXTRA_0", stored, sizeof(stored)) == 1);
   assert(strcmp(stored, first_bearer) == 0);
   assert(runtime_secret_get("AIMEE_API_BEARER_TOKEN_EXTRA_1", stored, sizeof(stored)) == 1);
   assert(strcmp(stored, second_bearer) == 0);
   assert(server_http_enrolled_bearer_count() == 2);

   server_http_set_bearer_extra(NULL, 0);
   assert(vault_runtime_secret_delete("AIMEE_API_BEARER_TOKEN") == 0);
   assert(vault_runtime_secret_delete("AIMEE_API_BEARER_TOKEN_EXTRA_0") == 0);
   assert(vault_runtime_secret_delete("AIMEE_API_BEARER_TOKEN_EXTRA_1") == 0);
   free(conn);
   free(ctx);
   printf("test_api_enroll_preserves_sequential_bearers: PASS\n");
}

/* session.brief_assemble (Proposal 1 Phase 1): the remote thin-client
 * SessionStart brief op. Asserts the response is the minimal versioned envelope
 * {schema_version:1, output} and that the assembled brief (here the stub's
 * marker) flows into output — the contract the thin client depends on. */
static void test_session_brief_assemble(void)
{
   server_ctx_t *ctx = calloc(1, sizeof(*ctx));
   server_conn_t *conn = calloc(1, sizeof(*conn));
   assert(ctx != NULL && conn != NULL);
   g_memory_scope_begin_calls = 0;
   g_memory_scope_clear_calls = 0;
   const char *msg = "{\"method\":\"session.brief_assemble\"}";
   cJSON *json = dispatch_json(ctx, conn, msg, strlen(msg));
   cJSON *sv = cJSON_GetObjectItem(json, "schema_version");
   cJSON *out = cJSON_GetObjectItem(json, "output");
   assert(cJSON_IsNumber(sv) && sv->valueint == 1);
   assert(cJSON_IsString(out) && strstr(out->valuestring, "STUB_BRIEF_CONTENT") != NULL);
   assert(g_memory_scope_begin_calls == 1);
   assert(g_memory_scope_clear_calls == 1);
   cJSON_Delete(json);
   free(conn);
   free(ctx);
   printf("test_session_brief_assemble: PASS\n");
}

static void test_mcp_span_shorthand_batch_parse(void)
{
   const char *items[] = {"app/items.py:1-260", "tests/test_items.py:7-42", "malformed"};
   int valid = 0;
   for (size_t i = 0; i < sizeof(items) / sizeof(items[0]); i++)
   {
      char path[128] = "";
      int start = 0, end = 0;
      int parsed = server_mcp_span_shorthand_parse(items[i], path, sizeof(path), &start, &end);
      if (i == 0)
         assert(parsed && strcmp(path, "app/items.py") == 0 && start == 1 && end == 260);
      else if (i == 1)
         assert(parsed && strcmp(path, "tests/test_items.py") == 0 && start == 7 && end == 42);
      else
         assert(!parsed);
      valid += parsed;
   }
   assert(valid == 2);
   char path[8];
   int start = 0, end = 0;
   assert(!server_mcp_span_shorthand_parse("x.py:0-4", path, sizeof(path), &start, &end));
   assert(!server_mcp_span_shorthand_parse("x.py:9-4", path, sizeof(path), &start, &end));
   assert(!server_mcp_span_shorthand_parse("x.py:1-4-extra", path, sizeof(path), &start, &end));
   printf("test_mcp_span_shorthand_batch_parse: PASS\n");
}

/* The kb block in server.health is where "accepted, reports healthy, cannot work"
 * became visible to users: `status` was `reachable ? "ok" : "unreachable"`, and
 * every capability the kb reported sat beside it as a sibling that nothing read.
 * `aimee status` printed "aimee-kb: ok" one line above "embedder: not
 * configured" and both were true.
 *
 * These pin the three states apart, because the failure mode is not that any one
 * of them is wrong — it is that two of them used to collapse into one. */
static const char *kb_status_of(cJSON *resp)
{
   cJSON *kb = cJSON_GetObjectItemCaseSensitive(resp, "kb");
   cJSON *s = kb ? cJSON_GetObjectItemCaseSensitive(kb, "status") : NULL;
   return cJSON_IsString(s) ? s->valuestring : NULL;
}

static void test_health_kb_verdict_states(void)
{
   /* An optional, unconfigured KB must not be reported as an outage. */
   g_kb_configured = 0;
   cJSON *standalone = cJSON_CreateObject();
   server_health_add_kb(standalone);
   assert(strcmp(kb_status_of(standalone), "disabled") == 0);
   cJSON_Delete(standalone);
   /* Shared-knowledge surfaces on that Server name the cause with a typed 503,
    * instead of the "rules backend unavailable" 502 that read as an outage. */
   char *absent = server_kb_required_error("rules");
   assert(absent && strstr(absent, "rules needs a connected KB"));
   assert(server_http_declared_status(absent) == 503);
   free(absent);
   g_kb_configured = 1;
   assert(server_kb_required_error("rules") == NULL);
   /* 1. Nothing answered — the only case that may say unreachable. */
   kb_health_stub_reset();
   cJSON *resp = cJSON_CreateObject();
   server_health_add_kb(resp);
   assert(strcmp(kb_status_of(resp), "unreachable") == 0);
   cJSON_Delete(resp);

   /* 2. Answered and capable. */
   kb_health_stub_reset();
   g_kb_health_rc = 0;
   g_kb_health.process_ok = 1;
   snprintf(g_kb_health.status, sizeof(g_kb_health.status), "ok");
   resp = cJSON_CreateObject();
   server_health_add_kb(resp);
   assert(strcmp(kb_status_of(resp), "ok") == 0);
   cJSON_Delete(resp);

   /* 3. Answered and told us it cannot work. This is the case that used to
    * report "ok"; it must be degraded, NOT unreachable — the kb is up, and
    * sending an operator to debug the network would be a fresh wrong answer. */
   kb_health_stub_reset();
   g_kb_health_rc = 0;
   g_kb_health.process_ok = 1;
   snprintf(g_kb_health.status, sizeof(g_kb_health.status), "degraded");
   snprintf(g_kb_health.blockers, sizeof(g_kb_health.blockers),
            "no embedder configured: set embedder_model\nvector table missing");
   resp = cJSON_CreateObject();
   server_health_add_kb(resp);
   assert(strcmp(kb_status_of(resp), "degraded") == 0);
   /* The reasons reach the client, split back into one string per blocker. */
   cJSON *kb = cJSON_GetObjectItemCaseSensitive(resp, "kb");
   cJSON *blockers = cJSON_GetObjectItemCaseSensitive(kb, "blockers");
   assert(cJSON_IsArray(blockers) && cJSON_GetArraySize(blockers) == 2);
   assert(strcmp(cJSON_GetArrayItem(blockers, 0)->valuestring,
                 "no embedder configured: set embedder_model") == 0);
   assert(strcmp(cJSON_GetArrayItem(blockers, 1)->valuestring, "vector table missing") == 0);
   cJSON_Delete(resp);

   /* Warnings travel even though they do not move the verdict. This block used to
    * drop the kb's warnings array entirely, so an advisory finding reached no
    * operator: a typed-fact backlog nothing could drain sat unreported for hours
    * behind a status of "ok". Publishing a finding into a field no surface renders
    * is the same defect as never computing it. */
   kb_health_stub_reset();
   g_kb_health_rc = 0;
   g_kb_health.process_ok = 1;
   snprintf(g_kb_health.status, sizeof(g_kb_health.status), "ok");
   snprintf(g_kb_health.warnings, sizeof(g_kb_health.warnings),
            "typed-fact extraction: 4 job(s) queued with nothing to drain them\nKB not ingested "
            "in over 7 days");
   resp = cJSON_CreateObject();
   server_health_add_kb(resp);
   assert(strcmp(kb_status_of(resp), "ok") == 0); /* advisory: verdict unchanged */
   kb = cJSON_GetObjectItemCaseSensitive(resp, "kb");
   cJSON *warns = cJSON_GetObjectItemCaseSensitive(kb, "warnings");
   assert(cJSON_IsArray(warns) && cJSON_GetArraySize(warns) == 2);
   assert(strstr(cJSON_GetArrayItem(warns, 0)->valuestring, "typed-fact extraction") != NULL);
   /* No blockers key at all when there are none, rather than an empty array. */
   assert(cJSON_GetObjectItemCaseSensitive(kb, "blockers") == NULL);
   cJSON_Delete(resp);

   /* 4. An open transport breaker refuses every call locally, so a kb that
    * considers itself perfectly healthy still cannot be queried. The breaker is
    * part of the verdict rather than a flag beside it. */
   kb_health_stub_reset();
   g_kb_health_rc = 0;
   g_kb_health.process_ok = 1;
   snprintf(g_kb_health.status, sizeof(g_kb_health.status), "ok");
   g_kb_breaker_state = "open";
   resp = cJSON_CreateObject();
   server_health_add_kb(resp);
   assert(strcmp(kb_status_of(resp), "degraded") == 0);
   kb = cJSON_GetObjectItemCaseSensitive(resp, "kb");
   assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(kb, "queries_suppressed")));
   cJSON_Delete(resp);
   g_kb_breaker_state = "closed";

   /* 5. An older kb sends no verdict. Absence is not a blocker, and must not be
    * read as one — inventing "degraded" out of silence would make every
    * pre-upgrade install look broken. */
   kb_health_stub_reset();
   g_kb_health_rc = 0;
   g_kb_health.process_ok = 1;
   resp = cJSON_CreateObject();
   server_health_add_kb(resp);
   assert(strcmp(kb_status_of(resp), "ok") == 0);
   cJSON_Delete(resp);

   kb_health_stub_reset();
}

int main(void)
{
   test_health_kb_verdict_states();
   test_invalid_json();
   test_invalid_json_utf8();
   test_session_brief_assemble();
   test_mcp_span_shorthand_batch_parse();
   test_conn_update_events_null_evloop();
   test_config_secret_redaction_and_vault_write();
   test_api_enroll_preserves_sequential_bearers();
   test_missing_method();
   test_oversized_payload();
   test_excessive_json_depth_is_invalid_argument();
   test_large_delegate_payload_within_limit();
   test_large_roundtable_payload_within_limit();
   test_large_mcp_call_payload_within_limit();
   test_unknown_method();
   test_removed_storage_named_migration_alias();
   test_authz_denied_shape();
   test_routing();
   test_init_route_through_server_to_kb();
   test_launch_run_returns_provider_metadata();
   test_hooks_pre_recovers_worktree_mapping_from_cwd();
   test_hooks_pre_unregistered_workspace();
   test_hooks_pre_remote_workspace_scope();
   test_hook_identity_session_binding();
   printf("server_dispatch: all tests passed\n");
   return 0;
}
