#ifndef DEC_CLI_CLIENT_H
#define DEC_CLI_CLIENT_H 1

#include <stddef.h>
#include <signal.h>

#define CLIENT_DEFAULT_TIMEOUT_MS 5000
#define CLIENT_CONNECT_TIMEOUT_MS 1000
#define CLIENT_READ_BUF_SIZE      (256 * 1024) /* 256KB */
#define CLIENT_MAX_RESPONSE_SIZE  (16 * 1024 * 1024)

/* Forward declaration -- cJSON.h included by .c files */
typedef struct cJSON cJSON;

/* Connection handle */
typedef struct
{
   int fd;
   char read_buf[CLIENT_READ_BUF_SIZE];
   size_t read_len;
} cli_conn_t;

/* Connect to server. Returns 0 on success, -1 on failure.
 * socket_path may be NULL for default (~/.config/aimee/aimee.sock). */
int cli_connect(cli_conn_t *conn, const char *socket_path);

/* Send a JSON request and receive a JSON response.
 * Caller owns the returned cJSON object (must cJSON_Delete).
 * Returns NULL on error (timeout, disconnect, parse failure). */
cJSON *cli_request(cli_conn_t *conn, cJSON *request, int timeout_ms);

/* Callback for streaming events. Called for each intermediate JSON message
 * that has an "event" field. Return 0 to continue, non-zero to abort. */
/* NDJSON callbacks borrow each admitted frame. NULL reports malformed framing;
 * nonzero stops delivery from the shared subscriber. */
typedef int (*cli_stream_cb)(cJSON *event, void *userdata);

/* Check if server is available (GET /v1/health over the local HTTP UDS).
 * Returns 1 if available, 0 if not. The socket_path argument is ignored (the
 * co-located server is reached over aimee-http.sock). */
int cli_server_available(const char *socket_path);

/* Run a unary {method,...} dispatch by resolving the method to its first-class
 * /v1 route and sending it to the co-located server (local aimee-http.sock on
 * POSIX; the configured remote on Windows). Returns the parsed dispatch response
 * (caller cJSON_Delete()s it), or NULL on transport failure or when the method
 * has no /v1 route. The local UDS is filesystem-trusted (server_dispatch still
 * enforces per-method caps); dispatch-level errors come back as a
 * {status:"error",...} body. Replaces the legacy NDJSON
 * connect/authenticate/request sequence with first-class /v1 dispatch routes. */
cJSON *cli_v1_dispatch_local(cJSON *req, int timeout_ms);
/* Remote-aware sibling of cli_v1_dispatch_local: routes to a configured remote /v1
 * endpoint when one is set, else the co-located local server. Used by flows (e.g.
 * `agent setup`) that must run against the same server that stores the result. */
cJSON *cli_v1_dispatch(cJSON *req, int timeout_ms);
void cli_v1_set_cache_invalidator(void (*fn)(const char *method));

/* ── /v1 HTTP transport (aimee.api.client_transport) ───────────────────────
 * First-party clients can reach aimee-server over its /v1 HTTP surface
 * (UDS or 127.0.0.1:port) instead of the private NDJSON socket. */

/* How a client should reach the server. */
typedef enum
{
   CLI_TRANSPORT_SOCKET = 0, /* legacy NDJSON Unix socket (default) */
   CLI_TRANSPORT_HTTP,       /* /v1 HTTP surface only */
   CLI_TRANSPORT_AUTO,       /* prefer HTTP, fall back to the socket */
} cli_transport_t;

/* Map a config string ("socket"/"http"/"auto") to a cli_transport_t. NULL or
 * empty or any unrecognized value ⇒ CLI_TRANSPORT_SOCKET (safe default). */
cli_transport_t cli_transport_parse(const char *s);

/* First-class /v1 REST route for a dispatch method whose server route is
 * dispatch-backed (rh_dispatch_op), so an HTTP call returns byte-identical
 * results to the NDJSON socket. Returns the request path and sets *verb_out
 * ("GET"/"POST"); returns NULL (with *verb_out defaulted to "POST") when the
 * method has no parity-safe REST route. Only POST routes and no-argument GET
 * reads are mapped. */
const char *cli_v1_route_for_method(const char *method, const char **verb_out);

/* The queued sibling: a method whose POST returns a run handle to poll at
 * GET /v1/runs/{id} rather than a final response. NULL when the method is not
 * async. A method is in exactly one of the two, so a caller cannot mistake a run
 * handle for a result. */
const char *cli_v1_async_route_for_method(const char *method, const char **verb_out);

/* {id}-bearing /v1 routes (PREFIX{id}SUFFIX, e.g. /v1/workspaces/{path},
 * /v1/sessions/{id}/attach). Returns the static prefix and fills the verb, the
 * suffix after {id}, and the request field carrying the id ("session_id"; NULL
 * means the first positional arg). NULL if `method` is not a path-id route. */
const char *cli_v1_pathid_route_for_method(const char *method, const char **verb_out,
                                           const char **suffix_out, const char **id_field_out);

/* Percent-encode `in` into `out` (cap incl. NUL) for a path-id URL segment;
 * 0 on success, -1 on overflow. */
int cli_v1_pct_encode(const char *in, char *out, size_t cap);

/* Issue an HTTP/1.1 request to aimee-server's /v1 surface and return the parsed
 * JSON response body (caller cJSON_Delete()s it). `endpoint` is a UDS path
 * ("/run/aimee/http.sock" or "unix:<path>") or a TCP target ("host:port" or
 * "tcp:host:port"). `method`/`path` are the HTTP verb and request target
 * (e.g. "GET", "/v1/models"); `body_json` is an optional request body; `bearer`
 * is sent as Authorization when non-empty. On success the parsed body is
 * returned and *http_status (when non-NULL) is set to the HTTP status code.
 * Returns NULL on connect / transport / parse failure (and sets *http_status to
 * 0); a non-2xx response still returns the parsed error body with *http_status
 * set, so callers can distinguish transport failure from an application error. */
cJSON *cli_http_request(const char *endpoint, const char *method, const char *path,
                        const char *body_json, const char *bearer, int timeout_ms,
                        int *http_status);

/* Shared raw thinclient transport. Bodies are bytes; no domain/model schema is
 * imposed here. Explicit metadata is request-local and never changes identity. */
typedef struct cli_http_stream cli_http_stream_t;
typedef struct
{
   const char *name, *value;
} cli_http_header_t;
typedef struct
{
   const char *endpoint, *method, *path, *bearer;
   const cli_http_header_t *headers;
   size_t header_count;
   const void *body;
   size_t body_length;
   /* Zero IO timeout has no idle bound; connect remains finite. */
   int connect_timeout_ms, io_timeout_ms;
   const char *tls_home;
} cli_http_options_t;
typedef struct
{
   char *endpoint, *bearer, *tls_home;
} cli_http_profile_t;
/* Read the normal enrolled client configuration without changing environment,
 * process remote state, credentials or enrollment. Explicit home wins; NULL
 * uses the existing AIMEE_HOME/HOME/profile resolver. Caller frees the result. */
int cli_http_profile_resolve(const char *client_home, const char *profile, cli_http_profile_t *out);
void cli_http_profile_free(cli_http_profile_t *profile);
int cli_remote_read_at_home(const char *home, char *url, size_t url_size, char *token,
                            size_t token_size);
char *cli_http_endpoint_normalize(const char *endpoint);
cli_http_stream_t *cli_http_stream_new(void);
int cli_http_stream_open(cli_http_stream_t *stream, const cli_http_options_t *options);
int cli_http_stream_status(const cli_http_stream_t *stream);
const char *cli_http_stream_headers(const cli_http_stream_t *stream);
long cli_http_stream_read(cli_http_stream_t *stream, void *buffer, size_t length);
/* Cancellation shuts down only this connection; it never cancels a host turn.
 * Stop/join concurrent cancellation and readers before freeing the handle. */
void cli_http_stream_cancel(cli_http_stream_t *stream);
void cli_http_stream_free(cli_http_stream_t *stream);
int cli_http_request_stream_ndjson_on(cli_http_stream_t *stream, const cli_http_options_t *options,
                                      int *http_status, cli_stream_cb cb, void *userdata);

/* Canonical NDJSON delivery: 0 for EOF/subscriber stop, -1 on transport/framing
 * failure. Only a validated subscriber terminal authorizes successful output.
 * Every frame reaches the required callback; no flat final object bypasses it. */
int cli_http_request_stream_ndjson(const char *endpoint, const char *method, const char *path,
                                   const char *body_json, const char *bearer, int timeout_ms,
                                   int *http_status, cli_stream_cb cb, void *userdata);

/* Close connection. */
void cli_close(cli_conn_t *conn);

/* Connect with a custom timeout (ms). socket_path may be NULL for default. */
int cli_connect_timeout(cli_conn_t *conn, const char *socket_path, int timeout_ms);

/* Last low-level socket connection failure observed by cli_connect_timeout().
 * Used only for diagnostics after cli_ensure_server* returns NULL. */
int cli_last_connect_errno(void);
const char *cli_last_connect_path(void);
int cli_connect_errno_is_permission_denied(int err);

/* Default socket path: ~/.config/aimee/aimee.sock */
const char *cli_default_socket_path(void);

/* Ensure a server is running. Tries AIMEE_SOCK, then well-known socket,
 * then auto-starts a server. Sets active_socket_path.
 * Returns the socket path to use, or NULL on failure. */
const char *cli_ensure_server(void);
const char *cli_ensure_server_for_method(const char *method);

/* cli_workspace_serve.c: run the client-side detached-workspace runner serve
 * loop (poll -> execute locally -> respond) until interrupted. Returns 0 on a
 * clean stop, non-zero on a usage / connection error. */
int cmd_workspace_serve(const char *workspace_id);

/* The serve loop without signal handling, for callers that drive it on a
 * background thread with their own stop flag (e.g. mcp-serve's reverse-channel).
 * Either `sock` (local) or `endpoint`+`bearer` (remote) selects the transport. */
int cli_workspace_serve_loop(const char *workspace_id, const char *sock, const char *endpoint,
                             const char *bearer, volatile sig_atomic_t *stop);

/* Scope a detached-workspace runner to one synchronous remote Git CLI call.
 * POSIX clients register an uncovered local Git root without indexing it;
 * existing workspace providers remain authoritative.
 * Returns 1 when a runner thread started, 0 when no detached runner is needed,
 * and -1 when the remote workspace registry could not be resolved. */
void cli_v1_set_git_runner(int (*start)(const char *), void (*stop)(void));
/* Send `channel` as X-Aimee-Runner on every later request this process makes
 * ("" or NULL stops). The server routes the request's detached-workspace ops
 * to that runner channel, which only this process polls. */
void cli_http_set_runner_channel(const char *channel);
int cli_workspace_git_runner_start(const char *target);
/* Long-lived private runner channel for `aimee proxy` / `aimee launch`, so
 * server-side provider-cli turns (e.g. agy) can forward host commands back to
 * this machine over /v1/runner/poll + /v1/runner/respond. */
int cli_workspace_proxy_runner_start(void);
void cli_workspace_proxy_runner_stop(void);
const char *cli_workspace_proxy_runner_channel(void);
/* Create a clone's destination, register it as a detached workspace when none
 * covers it, and point the request's path/cwd at it. 0, or -1 with the reason
 * printed. POSIX only. */
int cli_workspace_git_clone_prepare(cJSON *args);
void cli_workspace_git_runner_stop(void);

/* Reverse-channel for interactive/bridge commands (mcp-serve, chat) against a
 * remote aimee-server: register the client's cwd as a `detached` workspace and
 * serve it on a background thread so the server's file/exec tools route back to
 * this client. start() returns 1 if a channel was started (remote configured),
 * 0 otherwise (incl. co-located). stop() tears it down. One channel per process. */
int cli_workspace_reverse_channel_start(void);
/* Refresh the active mirror snapshot from the client's current Git tree.
 * Remote Git calls use this immediately before dispatch so a long-lived MCP
 * bridge cannot keep operating on the checkout it saw at process startup. */
int cli_workspace_reverse_channel_sync(void);
void cli_workspace_reverse_channel_stop(void);
/* Register the cwd's Git checkout with its remote/base and ship its working-tree
 * patch so a server-side delegate can be given that tree. 1 published, 0 nothing
 * to do, -1 failed (reason printed). */
int cli_workspace_publish_delegate_source(void);
/* Install the publisher cli_v1_forward runs before a delegate is dispatched. */
void cli_v1_set_delegate_source_publisher(int (*publish)(void));
/* Run that publisher when `method` dispatches a delegate to a network server. */
void cli_v1_publish_delegate_source_for(const char *method);

/* Return the path to an already-running compatible server, or NULL if none
 * is available. Unlike cli_ensure_server(), this does not auto-start. */
const char *cli_existing_server(void);
const char *cli_existing_server_for_method(const char *method);

/* Explicitly terminate the running aimee-server (if any) and spawn a
 * fresh one. This is the user-invoked path; the diagnostic try_server
 * path no longer signals the peer. Returns 0 on success, non-zero on
 * failure. */
int cli_restart_server(void);

/* Spawn aimee-server if it's not already running. The CLI no longer
 * auto-spawns on demand; this is the explicit one-shot for boxes
 * where systemd / launchd / SCM isn't the lifecycle owner. Returns 0
 * if a server is up (already-running OR newly-spawned), non-zero on
 * spawn failure. */
int cli_start_server(void);

/* Thin-client /v1 routing.
 * Looks up the /v1 HTTP route for a CLI command+subcommand combination. */
typedef struct
{
   const char *method;        /* logical route/formatter name */
   const char *server_method; /* actual server /v1 method (NULL = method) */
   const char *extract;       /* response field to extract (NULL = return object minus "status") */
   int skip_subcmd;           /* number of leading sub-args consumed by route match (0, 1, or 2) */
   int timeout_ms;            /* request timeout (0 = CLIENT_DEFAULT_TIMEOUT_MS) */
} cli_v1_route_t;

/* Returns 1 if a matching /v1 route was found, 0 otherwise.
 * Tries compound sub-commands first (e.g. "ingest status") before single ones. */
int cli_native_bridge_enabled(void);
int cli_native_bridge_main(int argc, char **argv);

int cli_v1_lookup(const char *cmd, int sub_argc, char **sub_argv, cli_v1_route_t *route);
/* Comma-separated list of the subcommands registered for `cmd`; returns how many
 * exist. Lets a failed lookup distinguish "unknown subcommand" from "this command
 * has no /v1 route at all". */
int cli_v1_subcommands(const char *cmd, char *out, size_t cap);

/* Forward a CLI command to the server over its /v1 HTTP surface.
 * Returns 0 on success, >0 on application error, -1 on transport/protocol
 * error (caller should fall back to in-process execution). In JSON mode an
 * application error prints the complete server envelope (including "status")
 * to stdout and returns nonzero; successful JSON omits the top-level "status".
 * Error JSON may retain the server's legacy string "error" alongside the
 * normalized "message". Human mode prints the best available message to stderr.
 * argc/argv are the args AFTER the command name (e.g., for "aimee memory search foo",
 * argv = ["search", "foo"]). The route's skip_subcmd controls whether the first
 * arg is stripped before marshaling. */
int cli_v1_forward(const char *socket_path, const cli_v1_route_t *route, int json_output,
                   const char *json_fields, const char *response_profile, int argc, char **argv);

/* True when the thin client is configured to reach a remote aimee-server /v1
 * endpoint (client_transport != socket AND AIMEE_API_ENDPOINT /
 * aimee.api.client_endpoint set). Callers skip the local-socket preflight. */
int cli_v1_has_remote_endpoint(void);

/* True only when the configured endpoint is a remote network endpoint —
 * "tcp:host:port" (http) or "tls:host:port" (https) — not a local "unix:" path.
 * Interactive commands (chat/launch) refuse a remote endpoint because the
 * agent/tools/worktree run on the client host; the thin-client workspace/index
 * push uses it to know the server cannot read this host's files. */
int cli_v1_remote_endpoint_is_network(void);

/* Resolve the remote /v1 endpoint ("tcp:host:port" / "unix:path") and bearer for
 * the HTTP transport (env AIMEE_API_ENDPOINT / AIMEE_API_BEARER, else aimee.yaml
 * client_endpoint / bearer_token). Caller frees. NULL when unset. POSIX only. */
char *cli_v1_client_endpoint(void);
char *cli_v1_client_bearer(void);

/* Report (once per process, on stderr) that a command needs an aimee-server and
 * none is configured. There is no co-located fallback to take instead — see
 * cli_v1_send. */
void cli_v1_warn_no_endpoint(const char *method);

/* The command catalogue the server sent: an array of
 * {name, summary, tier, hidden_default?, subcommands?}, or NULL when no server
 * answered. The client RENDERS this; it does not keep its own catalogue, so a
 * command added server-side is discoverable without rebuilding the client.
 * Borrowed — owned by the cached manifest. */
const struct cJSON *cli_v1_manifest_commands(void);

/* The dispatch rows the server sent: an array of
 * {cmd, sub?, method, server_method?, extract?, timeout_ms?} mapping the words a
 * user types to a method. An ABSENT `sub` is the NULL wildcard; a present, empty
 * one matches only when no subcommand was given. NULL when no server answered.
 * Borrowed -- owned by the cached manifest. */
const struct cJSON *cli_v1_manifest_dispatch(void);

/* 1 when the server says this method's request body is empty. Only an explicit
 * "args":"none" counts; anything else leaves the decision to the client's own
 * marshaller rather than sending an empty body for a command needing arguments. */
int cli_v1_manifest_method_takes_no_args(const char *method);

/* The server's argument spec for `method` (the `args` object of its marshal
 * row), or NULL when it sent none or sent a shape this build cannot read.
 * Borrowed from the cached manifest; do not free. */
const struct cJSON *cli_v1_manifest_argspec(const char *method);

/* TEST ONLY. Install a command manifest instead of fetching one from the server,
 * so a unit test can exercise route lookup without a server. Takes ownership of
 * `doc`. Never called outside tests; real invocations always fetch. */
void cli_v1_manifest_set_for_test(struct cJSON *doc);

/* TEST ONLY. Forget the manifest, so the next lookup fetches it again. */
void cli_v1_manifest_reset_for_test(void);

/* Thin-client workspace push: when the configured endpoint is a remote
 * "tcp:host:port" the server cannot see this host's filesystem, so
 * `aimee workspace add <path>` resolves the path locally, registers it as a
 * `detached` workspace, and pushes the file contents to POST /v1/index/ingest;
 * `aimee index scan [path]` re-pushes (all detached workspaces when no path).
 * Return 0 on success. POSIX only (no-op error on Windows). */
int cli_workspace_add_remote(const char *path, int prepare, int json_output);
int cli_index_scan_remote(int argc, char **argv);

/* Ensure a local repository is present in a remote server's code index. This
 * is intentionally narrower than `workspace add`: it does not register the
 * caller's live tree as an executable workspace; it only pushes source files
 * when the remote index does not already contain this project/root pair. */
int cli_index_ensure_remote(const char *root);

/* Bind one session id and worktree, then exec the client in place. */
int client_launch_exec(int argc, char **argv);

/* Start any interactive client inside an Aimee-owned session worktree. The
 * command after an optional `--` is exec'd in place, inheriting one stable
 * AIMEE_SESSION_ID. This is the client-neutral cwd boundary; SessionStart hooks
 * only rehydrate context and cannot mutate their parent process directory. */
int client_launch_exec(int argc, char **argv);

/* Client-local command handlers (run in the client so they see its working
 * tree). Defined in cmd_profile.c / cmd_manuscript.c. */
int cmd_profile_run(int argc, char **argv, int json_output);
int cmd_manuscript_run(int argc, char **argv, int json_output);
/* `aimee optimize` — bandit optimization loop (points/baseline/replay).
 * Dispatches optimize.export to GET /v1/optimize/export. Defined in cmd_optimize.c. */
int cmd_optimize_run(int argc, char **argv, int json_output);

/* `aimee persona <list|show|edit|add|rm>` — manage personas over the server's
 * /v1 HTTP API. Defined in cli_persona.c. */
int cmd_persona_client_run(int argc, char **argv, int json_output);

/* `aimee workflow <blocks|validate|show|list|new>` — inspect/validate workflow
 * definitions locally. Defined in cmd_workflow.c. */
int cmd_workflow_client_run(int argc, char **argv, int json_output);

/* `aimee roles <list|show|edit|rm>` — manage delegate role templates over the
 * server's /v1 HTTP API. Defined in cli_roles.c. */
int cmd_roles_client_run(int argc, char **argv, int json_output);

#endif /* DEC_CLI_CLIENT_H */
