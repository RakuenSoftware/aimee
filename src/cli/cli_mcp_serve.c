/* cli_mcp_serve.c: MCP stdio proxy -- forwards tool traffic to aimee-server
 *
 * This replaces the retired standalone MCP binary. It handles MCP protocol
 * framing locally and forwards tools/list and tools/call to aimee-server
 * over the Unix socket. If the server disconnects, it reconnects
 * transparently. */
#include "aimee_home.h"
#include "code_local_tools.h"
#include "cli_local_re.h"
#include "cli_client.h"
#include "cli_mcp_serve.h"
#include "client_constants.h"
#include "platform_path.h"
#include "platform_random.h"
#include "util.h"
#include "cJSON.h"
#include <aimee/ir/aimee_ir.h>
#include <aimee/protocols/mcp/mcp_tools.h> /* mcp_compact_tool_prose */
#include <ctype.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define MCP_LINE_MAX         65536
#define MCP_PROTOCOL_VERSION "2024-11-05"
#define MCP_VERSION          AIMEE_VERSION

#define DEFAULT_TIMEOUT_MS  30000
#define GIT_TIMEOUT_MS      180000
#define DELEGATE_TIMEOUT_MS 300000
/* Reconnect: exponential backoff up to RECONNECT_RETRIES attempts.
 * Total budget covers a normal aimee-server restart cycle (~30s). 3 × 500ms
 * was too tight: a server restart between two MCP calls would surface as
 * "aimee-server unavailable" to the caller and leave Claude's tool list
 * marked stale until the next call happened to land cleanly. */
#define RECONNECT_RETRIES       8
#define RECONNECT_DELAY_INIT_US 250000  /* 250ms initial */
#define RECONNECT_DELAY_MAX_US  8000000 /* 8s cap */

/* --- MCP JSON-RPC helpers ---
 *
 * The MCP stdio transport spec requires newline-delimited JSON. Some older
 * test harnesses (and the original aimee MCP implementation) used LSP-style
 * Content-Length framing. We auto-detect which framing the client is using
 * based on the first message we read (see read_mcp_message) and mirror it on
 * output. Default is NDJSON, so spec-compliant clients work even if we have
 * to emit an error before reading anything. */

static int g_output_ndjson = 1;

static int mcp_schema_dialect_portable(void)
{
   const char *v = getenv("AIMEE_MCP_SCHEMA_DIALECT");
   if (v && strcasecmp(v, "raw") == 0)
      return 0;
   return 1;
}

#define MCP_CANCELLED_RING_CAP 64
static char g_cancelled_ids[MCP_CANCELLED_RING_CAP][64];
static int g_cancelled_ring_pos = 0;

static void mcp_format_id(const cJSON *id, char *out, size_t cap)
{
   if (!out || cap == 0)
      return;
   out[0] = '\0';
   if (cJSON_IsString(id) && id->valuestring)
      snprintf(out, cap, "s:%s", id->valuestring);
   else if (cJSON_IsNumber(id))
      snprintf(out, cap, "n:%.17g", id->valuedouble);
}

static void mcp_record_cancelled(const cJSON *params)
{
   if (!cJSON_IsObject(params))
      return;
   cJSON *rid = cJSON_GetObjectItemCaseSensitive(params, "requestId");
   if (!rid)
      return;
   char key[64];
   mcp_format_id(rid, key, sizeof(key));
   if (!key[0])
      return;
   snprintf(g_cancelled_ids[g_cancelled_ring_pos], sizeof(g_cancelled_ids[0]), "%s", key);
   g_cancelled_ring_pos = (g_cancelled_ring_pos + 1) % MCP_CANCELLED_RING_CAP;
}

static int mcp_consume_cancelled(const cJSON *id)
{
   char key[64];
   mcp_format_id(id, key, sizeof(key));
   if (!key[0])
      return 0;
   for (int i = 0; i < MCP_CANCELLED_RING_CAP; i++)
   {
      if (g_cancelled_ids[i][0] && strcmp(g_cancelled_ids[i], key) == 0)
      {
         g_cancelled_ids[i][0] = '\0';
         return 1;
      }
   }
   return 0;
}

/* When CLI is the preferred surface but the Runtime projection contains
 * MCP-only module capabilities, the generated Codex registration starts this
 * bridge with their exact tool names. An absent allowlist means ordinary/full
 * MCP mode; a present list is both presentation and dispatch policy, so hidden
 * dual-surface tools cannot still be invoked by guessing their names. */
static int mcp_tool_allowlisted(const char *name)
{
   const char *list = getenv("AIMEE_MCP_TOOL_ALLOWLIST");
   if (!list || !list[0])
      return 1;
   if (!name || !name[0])
      return 0;
   size_t want = strlen(name);
   for (const char *p = list; *p;)
   {
      const char *end = strchr(p, ',');
      size_t n = end ? (size_t)(end - p) : strlen(p);
      if (n == want && memcmp(p, name, n) == 0)
         return 1;
      if (!end)
         break;
      p = end + 1;
   }
   return 0;
}

static int mcp_filter_tool_allowlist(cJSON *tools)
{
   if (!cJSON_IsArray(tools) || !getenv("AIMEE_MCP_TOOL_ALLOWLIST"))
      return 0;
   int removed = 0;
   for (cJSON *tool = tools->child, *next = NULL; tool; tool = next)
   {
      next = tool->next;
      cJSON *name = cJSON_GetObjectItemCaseSensitive(tool, "name");
      if (!cJSON_IsString(name) || !mcp_tool_allowlisted(name->valuestring))
      {
         cJSON_Delete(cJSON_DetachItemViaPointer(tools, tool));
         removed++;
      }
   }
   return removed;
}

/* Serialises writes to stdout.
 *
 * The list-changed watcher below emits notifications from its own thread while
 * the main loop may be writing a response. Two interleaved writes produce one
 * corrupt frame and the client drops the session, so every frame goes out under
 * this lock. */
static pthread_mutex_t g_out_lock = PTHREAD_MUTEX_INITIALIZER;

static void mcp_send(cJSON *msg)
{
   char *s = cJSON_PrintUnformatted(msg);
   if (s)
   {
      pthread_mutex_lock(&g_out_lock);
      size_t len = strlen(s);
      if (g_output_ndjson)
      {
         fwrite(s, 1, len, stdout);
         fputc('\n', stdout);
      }
      else
      {
         fprintf(stdout, "Content-Length: %zu\r\n\r\n", len);
         fwrite(s, 1, len, stdout);
      }
      fflush(stdout);
      pthread_mutex_unlock(&g_out_lock);
      free(s);
   }
   cJSON_Delete(msg);
}

static void mcp_respond(cJSON *id, cJSON *result)
{
   cJSON *resp = cJSON_CreateObject();
   cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
   cJSON_AddItemToObject(resp, "id", cJSON_Duplicate(id, 1));
   cJSON_AddItemToObject(resp, "result", result);
   mcp_send(resp);
}

static void mcp_error(cJSON *id, int code, const char *message)
{
   cJSON *resp = cJSON_CreateObject();
   cJSON_AddStringToObject(resp, "jsonrpc", "2.0");
   if (id)
      cJSON_AddItemToObject(resp, "id", cJSON_Duplicate(id, 1));
   else
      cJSON_AddNullToObject(resp, "id");
   cJSON *err = cJSON_CreateObject();
   cJSON_AddNumberToObject(err, "code", code);
   cJSON_AddStringToObject(err, "message", message);
   cJSON_AddItemToObject(resp, "error", err);
   mcp_send(resp);
}

/* --- Server connection with auto-reconnect --- */

static cli_conn_t g_conn = {.fd = -1};
static const char *g_sock_path = NULL;

static const char *client_session_id(void)
{
   static char id[64];
   static int loaded = 0;
   if (loaded)
      return id[0] ? id : NULL;
   const char *env = getenv("AIMEE_SESSION_ID");
   if (env && env[0])
   {
      snprintf(id, sizeof(id), "%s", env);
      loaded = 1;
      return id;
   }

   const char *base = aimee_home();
   if (!base)
      return NULL;

   char path[MAX_PATH_LEN];
   snprintf(path, sizeof(path), "%s/session-ppid-%d", base, platform_getppid());
   FILE *fp = fopen(path, "r");
   if (!fp)
      return NULL;

   if (fgets(id, sizeof(id), fp))
   {
      size_t len = strlen(id);
      while (len > 0 && (id[len - 1] == '\n' || id[len - 1] == '\r' || id[len - 1] == ' '))
         id[--len] = '\0';
   }
   fclose(fp);
   loaded = id[0] != '\0';
   return id[0] ? id : NULL;
}

/* Read the session id published at `path` into out[cap]. 0 on success. */
static int session_id_read_published(const char *path, char *out, size_t cap)
{
   FILE *fp = fopen(path, "r");
   if (!fp)
      return -1;
   char buf[64] = "";
   if (fgets(buf, sizeof(buf), fp))
   {
      size_t len = strlen(buf);
      while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' '))
         buf[--len] = '\0';
   }
   fclose(fp);
   if (!buf[0])
      return -1;
   snprintf(out, cap, "%s", buf);
   return 0;
}

/* How long the proxy will wait for the host's SessionStart hook to publish the
 * real session id before minting one of its own, and how often it looks.
 *
 * Only paid when the parent IS the host (see session_id_host_parent), and only
 * on the first startup of a session -- once the id is published the read hits
 * immediately. Two seconds is far longer than the hook needs to reach its
 * publish, which happens before it chooses a transport or contacts a server. */
#define SESSION_ID_HOST_WAIT_MS 2000
#define SESSION_ID_HOST_POLL_MS 25

/* Is `pid` the agent host that runs a SessionStart hook? Same signal the hook's
 * own ancestor walk uses, so the writer and the waiter agree on who to expect.
 * Linux-only: elsewhere there is no /proc to ask and the proxy mints as before,
 * which is the pre-existing behaviour rather than a regression. */
static int session_id_host_parent(int pid)
{
#if defined(__linux__)
   char path[64];
   snprintf(path, sizeof(path), "/proc/%d/comm", pid);
   FILE *fp = fopen(path, "r");
   if (!fp)
      return 0;
   char buf[64] = "";
   if (!fgets(buf, sizeof(buf), fp))
   {
      fclose(fp);
      return 0;
   }
   fclose(fp);
   buf[strcspn(buf, "\r\n")] = '\0';
   return strcmp(buf, "claude") == 0;
#else
   (void)pid;
   return 0;
#endif
}

/* Mint this agent session's id and publish it at session-ppid-<ppid>, so every
 * process of the session (hook, this proxy, delegates) resolves the SAME id.
 * Mirrors config.c's session_id(), which the thin client does not link.
 *
 * The create is O_EXCL: when two sibling processes race, exactly one wins and
 * the loser re-reads the winner's id, so they converge instead of each keying a
 * worktree on its own invented string. ppid <= 1 means orphaned — refuse rather
 * than key on session-ppid-1, which unrelated daemons would all share.
 * Returns 0 and fills out[cap] on success, -1 when no stable id is available. */
static int client_session_id_ensure(char *out, size_t cap)
{
   if (!out || !cap)
      return -1;
   out[0] = '\0';

   /* Reads env and file directly rather than through client_session_id(), whose
    * result is memoised on first call — by the time this runs that cache may
    * already hold a "no id" answer from before the file existed. */
   const char *env = getenv("AIMEE_SESSION_ID");
   if (env && env[0])
   {
      snprintf(out, cap, "%s", env);
      return 0;
   }

   int ppid = (int)platform_getppid();
   const char *base = aimee_home();
   if (ppid <= 1 || !base)
      return -1;

   char path[MAX_PATH_LEN];
   snprintf(path, sizeof(path), "%s/session-ppid-%d", base, ppid);

   /* Already published by a sibling (or an earlier run of this session). */
   if (session_id_read_published(path, out, cap) == 0)
      return 0;

   /* Nothing published YET is not the same as nothing coming.
    *
    * The host fires its SessionStart hook and starts this proxy at roughly the
    * same moment, and only the hook knows the host's session id. Minting the
    * instant the file is missing loses that race about as often as it wins it,
    * and the loss is expensive: the proxy keys a SECOND worktree, so the
    * session runs on two and everything behind the proxy -- delegates, `aimee
    * git` -- operates on the empty one. Measured on a repro box, running the
    * proxy before the hook produced exactly that: two worktrees, one keyed on a
    * minted id and one on the host's.
    *
    * So wait briefly for the hook, but only when there is a hook to wait for:
    * the wait is gated on the parent being the host process, which is the same
    * signal client_session_id_publish walks to. Any other MCP host -- one with
    * no aimee hook installed -- mints immediately as before and pays nothing. */
   if (session_id_host_parent(ppid))
   {
      for (int waited_ms = 0; waited_ms < SESSION_ID_HOST_WAIT_MS;
           waited_ms += SESSION_ID_HOST_POLL_MS)
      {
         usleep(SESSION_ID_HOST_POLL_MS * 1000);
         if (session_id_read_published(path, out, cap) == 0)
            return 0;
      }
   }

   unsigned char rnd[16];
   if (platform_random_bytes(rnd, sizeof(rnd)) != 0)
      return -1;
   char id[64];
   snprintf(id, sizeof(id), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
            rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5], rnd[6], rnd[7], rnd[8], rnd[9], rnd[10],
            rnd[11], rnd[12], rnd[13], rnd[14], rnd[15]);

   int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
   if (fd >= 0)
   {
      ssize_t wrote = write(fd, id, strlen(id));
      close(fd);
      if (wrote == (ssize_t)strlen(id))
      {
         snprintf(out, cap, "%s", id);
         return 0;
      }
      return -1;
   }

   /* Lost the O_EXCL race: adopt the id the winner published. */
   return session_id_read_published(path, out, cap);
}

/* Ensure a co-located aimee-server is reachable over the /v1 HTTP UDS. The thin
 * client is connectionless per call now (each server_request is a one-shot /v1
 * dispatch), so this is a pure availability probe — no persistent socket. */
static int ensure_connection(void)
{
   if (!g_sock_path)
      g_sock_path = cli_ensure_server_for_method("mcp.call");
   return g_sock_path ? 0 : -1;
}

static cJSON *server_request(cJSON *req, int timeout_ms)
{
   int remote = cli_v1_has_remote_endpoint();
   if (cli_native_bridge_enabled() && !remote)
      return NULL; /* Revoked/malformed scoped authority never becomes a UID dial. */
   /* Remote aimee-server: POST mcp.call to its first-class /v1 route. The local
    * cli_v1_dispatch_local path only speaks the co-located UDS, so a thin client
    * configured with a remote endpoint must route here. Memory/kb/search tools
    * resolve on the server (which proxies KB_STORE to aimee-kb). File/exec tools whose
    * cwd is a registered detached workspace marshal back to this client over the
    * workspace reverse-channel (Phase 2b); on a non-served cwd they fail safe
    * server-side (the path does not exist there). */
   if (remote)
   {
      char *endpoint = cli_v1_client_endpoint();
      char *bearer = cli_v1_client_bearer();
      /* Route by the request's ACTUAL method, not a hardcoded "mcp.call": e.g.
       * mcp.tools_list -> GET /v1/mcp/tools_list, mcp.call -> POST /v1/mcp/call.
       * Hardcoding mcp.call sent tools/list to /v1/mcp/call (which needs a `tool`
       * arg) and failed with "Failed to list tools". */
      cJSON *jmethod = cJSON_GetObjectItemCaseSensitive(req, "method");
      const char *method =
          (cJSON_IsString(jmethod) && jmethod->valuestring[0]) ? jmethod->valuestring : "mcp.call";
      const char *verb = NULL;
      const char *path = NULL;
      if (cli_native_bridge_enabled())
      {
         /* A scoped MCP owner exposes exactly these protocol methods, never
          * the operator command manifest or an ambient UID route. */
         if (!strcmp(method, "mcp.tools_list"))
         {
            path = "/v1/mcp/tools_list";
            verb = "GET";
         }
         else if (!strcmp(method, "mcp.tools_wait"))
         {
            path = "/v1/mcp/tools_wait";
            verb = "POST";
         }
         else if (!strcmp(method, "mcp.call"))
         {
            path = "/v1/mcp/call";
            verb = "POST";
         }
      }
      else
         path = cli_v1_route_for_method(method, &verb);
      cJSON *resp = NULL;
      if (endpoint && path)
      {
         char *body = cJSON_PrintUnformatted(req);
         if (body)
         {
            /* Catalog/discovery GETs are safe to retry when a TLS accept worker
             * is momentarily saturated.  A burst of fresh MCP bridges used to
             * fail tools/list at roughly the server's 64-connection ceiling,
             * even though the listener recovered milliseconds later.  Never
             * retry POST tool calls here: a lost response must not duplicate a
             * mutation whose first attempt may have completed. */
            const char *http_verb = verb ? verb : "POST";
            int attempts = strcmp(http_verb, "GET") == 0 ? RECONNECT_RETRIES : 1;
            useconds_t delay = RECONNECT_DELAY_INIT_US;
            for (int attempt = 0; attempt < attempts; attempt++)
            {
               int status = 0;
               resp =
                   cli_http_request(endpoint, http_verb, path, body, bearer, timeout_ms, &status);
               if (resp)
                  break;
               if (attempt < attempts - 1)
               {
                  usleep(delay);
                  delay = delay * 2 < RECONNECT_DELAY_MAX_US ? delay * 2 : RECONNECT_DELAY_MAX_US;
               }
            }
            free(body);
         }
      }
      free(endpoint);
      free(bearer);
      return resp;
   }

   useconds_t delay = RECONNECT_DELAY_INIT_US;
   for (int retry = 0; retry < RECONNECT_RETRIES; retry++)
   {
      if (ensure_connection() != 0)
      {
         if (retry < RECONNECT_RETRIES - 1)
         {
            usleep(delay);
            delay = delay * 2 < RECONNECT_DELAY_MAX_US ? delay * 2 : RECONNECT_DELAY_MAX_US;
         }
         continue;
      }

      /* Each call is a one-shot /v1 dispatch to the co-located server (mcp.call
       * is reached over the local UDS, which permits the full dispatch surface). */
      cJSON *resp = cli_v1_dispatch_local(req, timeout_ms);
      if (resp)
         return resp;

      /* Server unreachable -- re-discover it on the next attempt. */
      g_sock_path = NULL;
      if (retry < RECONNECT_RETRIES - 1)
      {
         usleep(delay);
         delay = delay * 2 < RECONNECT_DELAY_MAX_US ? delay * 2 : RECONNECT_DELAY_MAX_US;
      }
   }
   return NULL;
}

static int mcp_tool_timeout_ms(const char *tool)
{
   if (!tool || !tool[0])
      return DEFAULT_TIMEOUT_MS;
   if (strcmp(tool, "delegate") == 0 || strcmp(tool, "call_tool") == 0)
      return DELEGATE_TIMEOUT_MS;
   if (strcmp(tool, "git") == 0 || strncmp(tool, "git_", 4) == 0 || strcmp(tool, "index") == 0)
      return GIT_TIMEOUT_MS;
   return DEFAULT_TIMEOUT_MS;
}

static cJSON *forward_to_server(const char *tool, cJSON *args, int timeout_ms)
{
   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "method", "mcp.call");
   cJSON_AddStringToObject(req, "tool", tool);
   const char *sid = client_session_id();
   if (sid)
      cJSON_AddStringToObject(req, "session_id", sid);
   char cwd[MAX_PATH_LEN] = "";
   if (getcwd(cwd, sizeof(cwd)) && cwd[0])
      cJSON_AddStringToObject(req, "cwd", cwd);

   cJSON *arguments = args ? cJSON_Duplicate(args, 1) : cJSON_CreateObject();
   if (!arguments)
      arguments = cJSON_CreateObject();
   /* cwd is transport identity, not a value the model must invent. This makes
    * ordinary no-override memory and code-intelligence calls local-first even
    * when the long-running server has a different process cwd. The transport
    * value is authoritative: a model-supplied cwd must not retarget an ordered
    * read to another checkout. Explicit project/workspace selectors remain
    * untouched. */
   if (cwd[0] && cJSON_IsObject(arguments))
   {
      cJSON_DeleteItemFromObjectCaseSensitive(arguments, "cwd");
      cJSON_AddStringToObject(arguments, "cwd", cwd);
   }
   cJSON_AddItemToObject(req, "arguments", arguments);

   cJSON *resp = server_request(req, timeout_ms);
   cJSON_Delete(req);
   return resp;
}

static int respond_json_resource(cJSON *id, const char *uri, cJSON *payload)
{
   char *text = cJSON_PrintUnformatted(payload);
   if (!text)
   {
      mcp_error(id, -32603, "Failed to serialize resource");
      return -1;
   }

   cJSON *contents = cJSON_CreateArray();
   cJSON *item = cJSON_CreateObject();
   cJSON_AddStringToObject(item, "uri", uri);
   cJSON_AddStringToObject(item, "mimeType", "application/json");
   cJSON_AddStringToObject(item, "text", text);
   cJSON_AddItemToArray(contents, item);

   cJSON *result = cJSON_CreateObject();
   cJSON_AddItemToObject(result, "contents", contents);
   mcp_respond(id, result);
   free(text);
   return 0;
}

static void add_prompt_message(cJSON *messages, const char *role, const char *text)
{
   cJSON *message = cJSON_CreateObject();
   cJSON *content = cJSON_CreateObject();
   cJSON_AddStringToObject(message, "role", role);
   cJSON_AddStringToObject(content, "type", "text");
   cJSON_AddStringToObject(content, "text", text);
   cJSON_AddItemToObject(message, "content", content);
   cJSON_AddItemToArray(messages, message);
}

/* --- Local protocol handlers --- */

/* Bootstrap the repository visible in the client-bound cwd before the first
 * remote code-index request. The helper uploads only when that project/root is
 * absent, so ordinary initialization remains one cheap readiness read. */
static void mcp_ensure_remote_repo_index(void)
{
   if (cli_native_bridge_enabled() || !cli_v1_remote_endpoint_is_network())
      return;

   char cwd[MAX_PATH_LEN];
   if (!getcwd(cwd, sizeof(cwd)) || !cwd[0])
      return;
   const char *const argv[] = {"git", "-C", cwd, "rev-parse", "--show-toplevel", NULL};
   char *root = NULL;
   if (safe_exec_capture(argv, &root, MAX_PATH_LEN) != 0 || !root)
   {
      free(root);
      return; /* not a repository: there is no project to index */
   }
   size_t len = strlen(root);
   while (len > 0 && (root[len - 1] == '\n' || root[len - 1] == '\r' || root[len - 1] == ' ' ||
                      root[len - 1] == '\t'))
      root[--len] = '\0';
   if (root[0] && cli_index_ensure_remote(root) != 0)
      fprintf(stderr, "aimee: warning: could not bootstrap the remote code index for %s\n", root);
   free(root);
}

static void handle_initialize(cJSON *id)
{
   cJSON *result = cJSON_CreateObject();
   cJSON_AddStringToObject(result, "protocolVersion", MCP_PROTOCOL_VERSION);

   cJSON *caps = cJSON_CreateObject();
   cJSON *tools_cap = cJSON_CreateObject();
   /* The presented list is dynamic (presentation profile + plugin/remote tools +
    * runtime config), so advertise listChanged: a client may re-list to pick up
    * changes. */
   cJSON_AddBoolToObject(tools_cap, "listChanged", 1);
   cJSON_AddItemToObject(caps, "tools", tools_cap);
   if (!cli_native_bridge_enabled())
   {
      cJSON *res_cap = cJSON_CreateObject();
      cJSON_AddBoolToObject(res_cap, "subscribe", 0);
      cJSON_AddBoolToObject(res_cap, "listChanged", 0);
      cJSON_AddItemToObject(caps, "resources", res_cap);
      cJSON *prompts_cap = cJSON_CreateObject();
      cJSON_AddBoolToObject(prompts_cap, "listChanged", 0);
      cJSON_AddItemToObject(caps, "prompts", prompts_cap);
   }
   cJSON_AddItemToObject(result, "capabilities", caps);

   cJSON *info = cJSON_CreateObject();
   cJSON_AddStringToObject(info, "name", "aimee");
   cJSON_AddStringToObject(info, "version", MCP_VERSION);
   cJSON_AddItemToObject(result, "serverInfo", info);

   /* Initialize describes capabilities, not desired model behaviour. Persona and
    * standing instructions belong to the first conversation message at shared
    * model ingress; lookup strategy belongs to the caller. */
   static const char *const surface_instructions =
       "Tools returned by tools/list are optional and directly callable by name. "
       "Use find_tools only to discover a capability that is not listed.";

   /* The canonical checkout must be known to the remote index before isolation
    * moves this process underneath its hidden .aimee/worktrees directory. */
   mcp_ensure_remote_repo_index();

   /* Session identity remains shared for MCP-only hosts, but cwd allocation is
    * not repeated here. The universal launcher has already entered the one
    * session worktree; an MCP child changing only its own cwd would split the
    * host shell and Aimee tools across two checkouts. */
   char prepared_sid[64];
   if (!client_session_id())
      (void)client_session_id_ensure(prepared_sid, sizeof(prepared_sid));
   /* MCP initialization describes the tool surface only. Persona content is
    * delivered at shared model ingress, so every client gets the same behavior. */
   cJSON_AddStringToObject(result, "instructions", surface_instructions);

   mcp_respond(id, result);
}

static void handle_tools_list(cJSON *id)
{
   cJSON *req = cJSON_CreateObject();
   cJSON_AddStringToObject(req, "method", "mcp.tools_list");

   cJSON *resp = server_request(req, DEFAULT_TIMEOUT_MS);
   cJSON_Delete(req);
   if (!resp)
   {
      mcp_error(id, -32000,
                "aimee-server unavailable after retries. Restart aimee-server and retry.");
      return;
   }

   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   cJSON *tools = cJSON_GetObjectItemCaseSensitive(resp, "tools");
   if (!cJSON_IsString(status) || strcmp(status->valuestring, "ok") != 0 || !cJSON_IsArray(tools))
   {
      /* Preserve an actionable /v1 error (notably authz failures) instead of
       * collapsing every non-list response to an opaque startup error. */
      const char *detail = NULL;
      cJSON *message = cJSON_GetObjectItemCaseSensitive(resp, "message");
      cJSON *error = cJSON_GetObjectItemCaseSensitive(resp, "error");
      if (cJSON_IsString(message))
         detail = message->valuestring;
      else if (cJSON_IsObject(error))
      {
         message = cJSON_GetObjectItemCaseSensitive(error, "message");
         if (cJSON_IsString(message))
            detail = message->valuestring;
      }

      char errmsg[640];
      snprintf(errmsg, sizeof(errmsg), "Failed to list tools%s%s", detail ? ": " : "",
               detail ? detail : "");
      cJSON_Delete(resp);
      mcp_error(id, -32603, errmsg);
      return;
   }

   (void)mcp_filter_tool_allowlist(tools);

   /* Trim guidance prose on the way out, when asked. The server applies the same
    * function at its own choke point, but this is the one that decides what THIS
    * consumer's context carries, and a thin client can face a server it does not
    * control. Hides no tool and alters no callable shape; see mcp_compact_tool_prose.
    * Off unless AIMEE_MCP_TOOL_PROSE=lean, so the default payload is unchanged. */
   if (mcp_schema_dialect_portable())
      (void)mcp_project_portable_schemas(tools);

   if (mcp_tool_prose_lean())
      (void)mcp_compact_tool_prose(tools);

   cJSON *result = cJSON_CreateObject();
   cJSON_AddItemToObject(result, "tools", cJSON_DetachItemFromObjectCaseSensitive(resp, "tools"));
   mcp_respond(id, result);
   cJSON_Delete(resp);
}

static void handle_tools_call(cJSON *id, cJSON *req)
{
   if (mcp_consume_cancelled(id))
   {
      mcp_error(id, -32800, "Request cancelled");
      return;
   }
   cJSON *params = cJSON_GetObjectItemCaseSensitive(req, "params");
   if (!params)
   {
      mcp_error(id, -32602, "Missing params");
      return;
   }
   cJSON *name = cJSON_GetObjectItemCaseSensitive(params, "name");
   cJSON *args = cJSON_GetObjectItemCaseSensitive(params, "arguments");

   if (!cJSON_IsString(name))
   {
      mcp_error(id, -32602, "Missing tool name");
      return;
   }

   const char *tool = name->valuestring;
   if (!mcp_tool_allowlisted(tool))
   {
      mcp_error(id, -32601, "Tool is not registered on this MCP-only capability surface");
      return;
   }

   /* Code intelligence is answered here, from the local index of the checkout
    * this session works in: its branch, uncommitted and untracked edits. The
    * server's index holds default branches only (for memory), so it answers just
    * what code_local_tool_call declines: scope=all, another project, and the
    * graph analytics. */
   {
      char cwd[MAX_PATH_LEN] = "";
      cJSON *local = getcwd(cwd, sizeof(cwd)) ? code_local_tool_call(tool, args, cwd) : NULL;
      if (local)
      {
         mcp_respond(id, local);
         return;
      }
      cJSON *local_re = cwd[0] ? cli_local_re_mcp_call(tool, args, cwd) : NULL;
      if (local_re)
      {
         mcp_respond(id, local_re);
         return;
      }
   }

   /* When connected to a remote server, auto-inline local regular files (up to
    * 2.5 MiB) for reverse-engineering (`re`) calls so agents can statically
    * inspect client-local artifacts without mounting them inside the server. */
   if (cJSON_IsObject(args) && cli_v1_remote_endpoint_is_network())
   {
      cJSON *re_args = NULL;
      if (strcmp(tool, "re") == 0)
         re_args = args;
      else if (strcmp(tool, "call_tool") == 0)
      {
         const char *inner = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "name"));
         if (!inner || !inner[0])
            inner = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "tool"));
         if (inner && strcmp(inner, "re") == 0)
            re_args = cJSON_GetObjectItemCaseSensitive(args, "arguments");
      }
      if (cJSON_IsObject(re_args))
      {
         char re_err[512] = "";
         if (cli_re_attach_local_file_b64(re_args, re_err, sizeof(re_err)) != 0)
         {
            cJSON *result = cJSON_CreateObject();
            cJSON *content = cJSON_AddArrayToObject(result, "content");
            cJSON *block = cJSON_CreateObject();
            cJSON_AddStringToObject(block, "type", "text");
            cJSON_AddStringToObject(block, "text",
                                    re_err[0] ? re_err : "could not read local artifact for re");
            cJSON_AddItemToArray(content, block);
            cJSON_AddBoolToObject(result, "isError", 1);
            mcp_respond(id, result);
            return;
         }
      }
   }

   /* Remote MCP Git calls on a local checkout (including session worktrees) use
    * the same private per-call runner channel as `aimee git`: the server runs
    * git against the caller's live tree instead of a server-side mirror, which
    * avoids syncing ignored session worktrees or stalling/dropping >16 MiB diffs.
    * When the target is server-local (runner start returns 0), fall back to the
    * mirror reverse channel and its fail-closed sync gate below. */
   int git_runner = 0;
   const char *git_cmd =
       (strcmp(tool, "git") == 0 && args)
           ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "command"))
           : NULL;
   int actions_cross_repo = git_cmd && strcmp(git_cmd, "actions") == 0 &&
                            (cJSON_GetObjectItemCaseSensitive(args, "repo") ||
                             cJSON_GetObjectItemCaseSensitive(args, "url"));
   if (!cli_native_bridge_enabled() && strcmp(tool, "git") == 0 && !actions_cross_repo &&
       cli_v1_remote_endpoint_is_network())
   {
      int is_clone = git_cmd && strcmp(git_cmd, "clone") == 0;
      const char *target = args ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                                      args, is_clone ? "cwd" : "path"))
                                : NULL;
      if (!target || !target[0])
         target = args ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "cwd")) : NULL;
      git_runner = cli_workspace_git_runner_start(target);
      if (git_runner < 0)
      {
         cJSON *result = cJSON_CreateObject();
         cJSON *content = cJSON_AddArrayToObject(result, "content");
         cJSON *block = cJSON_CreateObject();
         cJSON_AddStringToObject(block, "type", "text");
         cJSON_AddStringToObject(
             block, "text",
             "could not start the detached workspace runner for this Git command; no request was "
             "sent. Verify the Aimee server connection and retry.");
         cJSON_AddItemToArray(content, block);
         cJSON_AddBoolToObject(result, "isError", 1);
         mcp_respond(id, result);
         return;
      }
   }

   /* A remote bridge only needs the detached-workspace long poll once an
    * actual tool may touch its working tree. Starting it at process startup
    * consumed one TLS worker per short-lived discovery client; the abandoned
    * polls then filled the 64-worker cap and made an unrelated tools/list fail.
    * The helper is idempotent, so subsequent tool calls are cheap. */
   if (!cli_native_bridge_enabled() && !git_runner)
      cli_workspace_reverse_channel_start();

   /* A remote Git tool runs in the server's reconstructed mirror. Refresh its
    * immutable client snapshot on every call: unchanged trees reuse the same
    * generation (preserving server-side commits/index state), while local
    * commits or edits select a fresh worktree. Fail closed if the refresh cannot
    * be acknowledged; forwarding would knowingly act on stale source. */
   if (!cli_native_bridge_enabled() && !git_runner && !actions_cross_repo &&
       strcmp(tool, "git") == 0 && cli_workspace_reverse_channel_sync() != 0)
   {
      cJSON *result = cJSON_CreateObject();
      cJSON *content = cJSON_AddArrayToObject(result, "content");
      cJSON *block = cJSON_CreateObject();
      cJSON_AddStringToObject(block, "type", "text");
      cJSON_AddStringToObject(
          block, "text",
          "could not refresh the remote workspace mirror; refusing to run Git against a stale "
          "checkout. Verify the Aimee server connection and retry.");
      cJSON_AddItemToArray(content, block);
      cJSON_AddBoolToObject(result, "isError", 1);
      mcp_respond(id, result);
      return;
   }

   int timeout = mcp_tool_timeout_ms(tool);
   long long started_ms = util_now_ms();
   cJSON *resp = forward_to_server(tool, args, timeout);
   if (git_runner > 0)
      cli_workspace_git_runner_stop();
   if (!resp)
   {
      long long elapsed_ms = util_now_ms() - started_ms;
      if (elapsed_ms >= (long long)timeout - 1000)
      {
         char msg[256];
         snprintf(msg, sizeof msg,
                  "aimee-server request timed out after %ds waiting for '%s'; the server may still "
                  "be completing the operation -- check status before retrying.",
                  timeout / 1000, tool);
         mcp_error(id, -32000, msg);
      }
      else
         mcp_error(id, -32000,
                   "aimee-server unavailable after retries. Restart aimee-server and retry.");
      return;
   }

   const cJSON *tool_error = cJSON_GetObjectItemCaseSensitive(resp, "isError");
   if (tool_error && !cJSON_IsBool(tool_error))
   {
      mcp_error(id, -32603, "Server returned an invalid tool error status");
      cJSON_Delete(resp);
      return;
   }

   /* Check server response status */
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   cJSON *error = cJSON_GetObjectItemCaseSensitive(resp, "error");
   if ((cJSON_IsString(status) && strcmp(status->valuestring, "error") == 0) ||
       cJSON_IsObject(error))
   {
      cJSON *msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
      if (!cJSON_IsString(msg) && cJSON_IsObject(error))
         msg = cJSON_GetObjectItemCaseSensitive(error, "message");
      const char *errmsg = (msg && cJSON_IsString(msg)) ? msg->valuestring : "server error";
      cJSON *remed =
          cJSON_IsObject(error) ? cJSON_GetObjectItemCaseSensitive(error, "remediation") : NULL;
      cJSON *retry_cls =
          cJSON_IsObject(error) ? cJSON_GetObjectItemCaseSensitive(error, "retry_class") : NULL;

      /* Return as tool result with isError flag, preserving structured recovery
       * metadata alongside readable text for clients that inspect either. */
      cJSON *result = cJSON_CreateObject();
      cJSON *content = cJSON_CreateArray();
      cJSON *block = cJSON_CreateObject();
      cJSON_AddStringToObject(block, "type", "text");
      if (cJSON_IsString(remed) && remed->valuestring[0])
      {
         int has_retry = cJSON_IsString(retry_cls) && retry_cls->valuestring[0];
         char composed[2048];
         snprintf(composed, sizeof(composed), "%s%s%s%s%s", errmsg,
                  has_retry ? " [retry_class=" : "", has_retry ? retry_cls->valuestring : "",
                  has_retry ? "] " : " ", remed->valuestring);
         cJSON_AddStringToObject(block, "text", composed);
      }
      else
      {
         cJSON_AddStringToObject(block, "text", errmsg);
      }
      cJSON_AddItemToArray(content, block);
      cJSON_AddItemToObject(result, "content", content);
      if (cJSON_IsObject(error))
      {
         cJSON *sc = cJSON_CreateObject();
         cJSON_AddItemToObject(sc, "error", cJSON_Duplicate(error, 1));
         cJSON_AddItemToObject(result, "structuredContent", sc);
      }
      cJSON_AddBoolToObject(result, "isError", 1);
      mcp_respond(id, result);
      cJSON_Delete(resp);
      return;
   }

   /* Server returns {"status":"ok", "content":[...]} for synchronous tools.
    * For delegate (async), the server responds with the delegation result
    * which also has "status":"ok" and we wrap the response text. */
   cJSON *content = cJSON_DetachItemFromObjectCaseSensitive(resp, "content");
   if (!content)
   {
      /* Wrap the entire server response as text for non-standard formats */
      cJSON *response_text = cJSON_GetObjectItemCaseSensitive(resp, "response");
      content = cJSON_CreateArray();
      cJSON *block = cJSON_CreateObject();
      cJSON_AddStringToObject(block, "type", "text");
      if (response_text && cJSON_IsString(response_text))
         cJSON_AddStringToObject(block, "text", response_text->valuestring);
      else
      {
         char *raw = cJSON_PrintUnformatted(resp);
         cJSON_AddStringToObject(block, "text", raw ? raw : "{}");
         free(raw);
      }
      cJSON_AddItemToArray(content, block);
   }

   cJSON *result = cJSON_CreateObject();
   cJSON_AddItemToObject(result, "content", content);
   cJSON *error_flag = cJSON_DetachItemFromObjectCaseSensitive(resp, "isError");
   if (error_flag)
      cJSON_AddItemToObject(result, "isError", error_flag);
   cJSON *structured = cJSON_DetachItemFromObjectCaseSensitive(resp, "structuredContent");
   if (structured)
      cJSON_AddItemToObject(result, "structuredContent", structured);
   mcp_respond(id, result);
   cJSON_Delete(resp);
}

static void handle_resources_list(cJSON *id)
{
   cJSON *result = cJSON_CreateObject();
   cJSON *resources = cJSON_CreateArray();

   const char *tiers[] = {"L0", "L1", "L2", "L3"};
   for (int i = 0; i < 4; i++)
   {
      cJSON *r = cJSON_CreateObject();
      char uri[64], rname[64];
      snprintf(uri, sizeof(uri), "aimee://memories/%s", tiers[i]);
      snprintf(rname, sizeof(rname), "Memories (%s)", tiers[i]);
      cJSON_AddStringToObject(r, "uri", uri);
      cJSON_AddStringToObject(r, "name", rname);
      cJSON_AddStringToObject(r, "description",
                              "Tier-filtered memory entries for the selected aimee memory tier.");
      cJSON_AddStringToObject(r, "mimeType", "application/json");
      cJSON_AddItemToArray(resources, r);
   }

   cJSON *facts = cJSON_CreateObject();
   cJSON_AddStringToObject(facts, "uri", "aimee://facts");
   cJSON_AddStringToObject(facts, "name", "All stored facts");
   cJSON_AddStringToObject(facts, "description", "All long-term fact memories (L2/fact).");
   cJSON_AddStringToObject(facts, "mimeType", "application/json");
   cJSON_AddItemToArray(resources, facts);

   cJSON *cfg_res = cJSON_CreateObject();
   cJSON_AddStringToObject(cfg_res, "uri", "aimee://config");
   cJSON_AddStringToObject(cfg_res, "name", "Current configuration");
   cJSON_AddStringToObject(cfg_res, "description",
                           "Basic MCP proxy configuration and session metadata.");
   cJSON_AddStringToObject(cfg_res, "mimeType", "application/json");
   cJSON_AddItemToArray(resources, cfg_res);

   cJSON_AddItemToObject(result, "resources", resources);
   mcp_respond(id, result);
}

static void handle_resources_read(cJSON *id, cJSON *req)
{
   cJSON *params = cJSON_GetObjectItemCaseSensitive(req, "params");
   if (!params)
   {
      mcp_error(id, -32602, "Missing params");
      return;
   }
   cJSON *juri = cJSON_GetObjectItemCaseSensitive(params, "uri");
   if (!cJSON_IsString(juri))
   {
      mcp_error(id, -32602, "Missing uri parameter");
      return;
   }

   const char *uri = juri->valuestring;
   if (strcmp(uri, "aimee://config") == 0)
   {
      cJSON *cfg = cJSON_CreateObject();
      cJSON_AddStringToObject(cfg, "name", "aimee");
      cJSON_AddStringToObject(cfg, "version", AIMEE_VERSION);
      cJSON_AddStringToObject(cfg, "mcpVersion", MCP_VERSION);
      cJSON_AddStringToObject(cfg, "protocolVersion", MCP_PROTOCOL_VERSION);
      const char *sid = client_session_id();
      if (sid)
         cJSON_AddStringToObject(cfg, "sessionId", sid);
      respond_json_resource(id, uri, cfg);
      cJSON_Delete(cfg);
      return;
   }

   if (strncmp(uri, "aimee://memories/", 17) == 0)
   {
      const char *tier = uri + 17;
      if (strcmp(tier, "L0") != 0 && strcmp(tier, "L1") != 0 && strcmp(tier, "L2") != 0 &&
          strcmp(tier, "L3") != 0)
      {
         mcp_error(id, -32002, "Resource not found");
         return;
      }

      cJSON *sreq = cJSON_CreateObject();
      cJSON_AddStringToObject(sreq, "method", "memory.list");
      cJSON_AddStringToObject(sreq, "tier", tier);
      cJSON_AddNumberToObject(sreq, "limit", 50);

      cJSON *resp = server_request(sreq, DEFAULT_TIMEOUT_MS);
      cJSON_Delete(sreq);
      if (!resp)
      {
         mcp_error(id, -32603, "aimee server unavailable");
         return;
      }

      cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
      cJSON *memories = cJSON_GetObjectItemCaseSensitive(resp, "memories");
      if (!cJSON_IsString(status) || strcmp(status->valuestring, "ok") != 0 ||
          !cJSON_IsArray(memories))
      {
         cJSON_Delete(resp);
         mcp_error(id, -32603, "Failed to load resource");
         return;
      }

      cJSON *payload = cJSON_Duplicate(memories, 1);
      cJSON_Delete(resp);
      if (!payload)
      {
         mcp_error(id, -32603, "Failed to load resource");
         return;
      }

      respond_json_resource(id, uri, payload);
      cJSON_Delete(payload);
      return;
   }

   if (strcmp(uri, "aimee://facts") == 0)
   {
      cJSON *sreq = cJSON_CreateObject();
      cJSON_AddStringToObject(sreq, "method", "memory.list");
      cJSON_AddStringToObject(sreq, "tier", "L2");
      cJSON_AddStringToObject(sreq, "kind", "fact");
      cJSON_AddNumberToObject(sreq, "limit", 100);

      cJSON *resp = server_request(sreq, DEFAULT_TIMEOUT_MS);
      cJSON_Delete(sreq);
      if (!resp)
      {
         mcp_error(id, -32603, "aimee server unavailable");
         return;
      }

      cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
      cJSON *memories = cJSON_GetObjectItemCaseSensitive(resp, "memories");
      if (!cJSON_IsString(status) || strcmp(status->valuestring, "ok") != 0 ||
          !cJSON_IsArray(memories))
      {
         cJSON_Delete(resp);
         mcp_error(id, -32603, "Failed to load resource");
         return;
      }

      cJSON *payload = cJSON_Duplicate(memories, 1);
      cJSON_Delete(resp);
      if (!payload)
      {
         mcp_error(id, -32603, "Failed to load resource");
         return;
      }

      respond_json_resource(id, uri, payload);
      cJSON_Delete(payload);
      return;
   }

   if (strncmp(uri, "aimee://memory/", 15) == 0)
   {
      const char *id_text = uri + 15;
      char *end = NULL;
      long long memory_id = strtoll(id_text, &end, 10);
      if (!end || *end != '\0' || memory_id <= 0)
      {
         mcp_error(id, -32002, "Resource not found");
         return;
      }

      cJSON *sreq = cJSON_CreateObject();
      cJSON_AddStringToObject(sreq, "method", "memory.get");
      cJSON_AddStringToObject(sreq, "id", id_text);

      cJSON *resp = server_request(sreq, DEFAULT_TIMEOUT_MS);
      cJSON_Delete(sreq);
      if (!resp)
      {
         mcp_error(id, -32603, "aimee server unavailable");
         return;
      }

      cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
      if (!cJSON_IsString(status))
      {
         cJSON_Delete(resp);
         mcp_error(id, -32603, "Failed to load resource");
         return;
      }
      if (strcmp(status->valuestring, "ok") != 0)
      {
         cJSON_Delete(resp);
         mcp_error(id, -32002, "Resource not found");
         return;
      }

      cJSON *payload = cJSON_Duplicate(resp, 1);
      cJSON_Delete(resp);
      if (!payload)
      {
         mcp_error(id, -32603, "Failed to load resource");
         return;
      }
      cJSON_DeleteItemFromObjectCaseSensitive(payload, "status");
      respond_json_resource(id, uri, payload);
      cJSON_Delete(payload);
      return;
   }

   mcp_error(id, -32002, "Resource not found");
}

static void handle_resources_templates_list(cJSON *id)
{
   cJSON *result = cJSON_CreateObject();
   cJSON *templates = cJSON_CreateArray();

   cJSON *tier_template = cJSON_CreateObject();
   cJSON_AddStringToObject(tier_template, "uriTemplate", "aimee://memories/{tier}");
   cJSON_AddStringToObject(tier_template, "name", "Memories by Tier");
   cJSON_AddStringToObject(tier_template, "description",
                           "Read aimee memories for a specific tier (L0-L3).");
   cJSON_AddStringToObject(tier_template, "mimeType", "application/json");
   cJSON_AddItemToArray(templates, tier_template);

   cJSON *memory_template = cJSON_CreateObject();
   cJSON_AddStringToObject(memory_template, "uriTemplate", "aimee://memory/{id}");
   cJSON_AddStringToObject(memory_template, "name", "Memory by ID");
   cJSON_AddStringToObject(memory_template, "description",
                           "Read a single aimee memory record by numeric ID.");
   cJSON_AddStringToObject(memory_template, "mimeType", "application/json");
   cJSON_AddItemToArray(templates, memory_template);

   cJSON_AddItemToObject(result, "resourceTemplates", templates);
   mcp_respond(id, result);
}

static void handle_prompts_list(cJSON *id)
{
   cJSON *result = cJSON_CreateObject();
   cJSON *prompts = cJSON_CreateArray();

   {
      cJSON *p = cJSON_CreateObject();
      cJSON_AddStringToObject(p, "name", "search-and-summarize");
      cJSON_AddStringToObject(p, "description", "Search memories and summarize results");
      cJSON *a = cJSON_CreateArray();
      cJSON *a1 = cJSON_CreateObject();
      cJSON_AddStringToObject(a1, "name", "query");
      cJSON_AddStringToObject(a1, "description", "Search terms");
      cJSON_AddBoolToObject(a1, "required", 1);
      cJSON_AddItemToArray(a, a1);
      cJSON_AddItemToObject(p, "arguments", a);
      cJSON_AddItemToArray(prompts, p);
   }

   {
      cJSON *p = cJSON_CreateObject();
      cJSON_AddStringToObject(p, "name", "delegate-task");
      cJSON_AddStringToObject(p, "description", "Delegate a task through aimee");
      cJSON *a = cJSON_CreateArray();
      cJSON *a1 = cJSON_CreateObject();
      cJSON_AddStringToObject(a1, "name", "role");
      cJSON_AddStringToObject(a1, "description", "Agent role (execute, review, etc.)");
      cJSON_AddBoolToObject(a1, "required", 1);
      cJSON_AddItemToArray(a, a1);
      cJSON *a2 = cJSON_CreateObject();
      cJSON_AddStringToObject(a2, "name", "prompt");
      cJSON_AddStringToObject(a2, "description", "Task prompt for the delegate");
      cJSON_AddBoolToObject(a2, "required", 1);
      cJSON_AddItemToArray(a, a2);
      cJSON_AddItemToObject(p, "arguments", a);
      cJSON_AddItemToArray(prompts, p);
   }

   {
      cJSON *p = cJSON_CreateObject();
      cJSON_AddStringToObject(p, "name", "diagnose-issue");
      cJSON_AddStringToObject(p, "description", "Run a diagnostic workflow");
      cJSON *a = cJSON_CreateArray();
      cJSON *a1 = cJSON_CreateObject();
      cJSON_AddStringToObject(a1, "name", "description");
      cJSON_AddStringToObject(a1, "description", "Issue description");
      cJSON_AddBoolToObject(a1, "required", 1);
      cJSON_AddItemToArray(a, a1);
      cJSON_AddItemToObject(p, "arguments", a);
      cJSON_AddItemToArray(prompts, p);
   }

   cJSON_AddItemToObject(result, "prompts", prompts);
   mcp_respond(id, result);
}

static void handle_prompts_get(cJSON *id, cJSON *req)
{
   cJSON *params = cJSON_GetObjectItemCaseSensitive(req, "params");
   if (!params)
   {
      mcp_error(id, -32602, "Missing params");
      return;
   }

   cJSON *jname = cJSON_GetObjectItemCaseSensitive(params, "name");
   cJSON *jargs = cJSON_GetObjectItemCaseSensitive(params, "arguments");
   cJSON *orig_args = jargs;
   if (!cJSON_IsString(jname))
   {
      mcp_error(id, -32602, "Missing prompt name");
      return;
   }

   if (!jargs)
      jargs = cJSON_CreateObject();

   cJSON *result = cJSON_CreateObject();
   cJSON *messages = cJSON_CreateArray();
   char buf[4096];

   if (strcmp(jname->valuestring, "search-and-summarize") == 0)
   {
      cJSON *jq = cJSON_GetObjectItemCaseSensitive(jargs, "query");
      if (!cJSON_IsString(jq) || !jq->valuestring[0])
      {
         if (jargs != orig_args)
            cJSON_Delete(jargs);
         cJSON_Delete(result);
         cJSON_Delete(messages);
         mcp_error(id, -32602, "Missing required argument: query");
         return;
      }

      cJSON_AddStringToObject(result, "description", "Search aimee memories and summarize them.");
      snprintf(buf, sizeof(buf),
               "Use the aimee MCP tool `search_memory` with the query \"%s\". "
               "Summarize the relevant facts you find, call out uncertainty, and keep citations "
               "grounded in the returned memory content.",
               jq->valuestring);
      add_prompt_message(messages, "user", buf);
   }
   else if (strcmp(jname->valuestring, "delegate-task") == 0)
   {
      cJSON *jr = cJSON_GetObjectItemCaseSensitive(jargs, "role");
      cJSON *jp = cJSON_GetObjectItemCaseSensitive(jargs, "prompt");
      int missing_role = !cJSON_IsString(jr) || !jr->valuestring[0];
      int missing_prompt = !cJSON_IsString(jp) || !jp->valuestring[0];
      if (missing_role || missing_prompt)
      {
         if (jargs != orig_args)
            cJSON_Delete(jargs);
         cJSON_Delete(result);
         cJSON_Delete(messages);
         mcp_error(id, -32602, "Missing required arguments: role, prompt");
         return;
      }

      cJSON_AddStringToObject(result, "description", "Delegate a task through aimee.");
      snprintf(buf, sizeof(buf),
               "Use the aimee MCP tool `delegate` with role \"%s\" and prompt:\n\n%s\n\n"
               "Do not use provider-native sub-agent tools such as spawn_agent or Agent.",
               jr->valuestring, jp->valuestring);
      add_prompt_message(messages, "user", buf);
   }
   else if (strcmp(jname->valuestring, "diagnose-issue") == 0)
   {
      cJSON *jd = cJSON_GetObjectItemCaseSensitive(jargs, "description");
      if (!cJSON_IsString(jd) || !jd->valuestring[0])
      {
         if (jargs != orig_args)
            cJSON_Delete(jargs);
         cJSON_Delete(result);
         cJSON_Delete(messages);
         mcp_error(id, -32602, "Missing required argument: description");
         return;
      }

      cJSON_AddStringToObject(result, "description", "Investigate an issue with aimee.");
      snprintf(buf, sizeof(buf),
               "Diagnose the following issue with aimee:\n\n%s\n\n"
               "Start with `get_help()` if you need workflow guidance. Gather evidence first, "
               "identify the smallest credible root cause, then propose or apply a fix.",
               jd->valuestring);
      add_prompt_message(messages, "user", buf);
   }
   else
   {
      if (jargs != orig_args)
         cJSON_Delete(jargs);
      cJSON_Delete(result);
      cJSON_Delete(messages);
      mcp_error(id, -32602, "Invalid prompt name");
      return;
   }

   cJSON_AddItemToObject(result, "messages", messages);
   mcp_respond(id, result);
   if (jargs != orig_args)
      cJSON_Delete(jargs);
}

/* --- Request dispatch --- */

static void handle_request(cJSON *req)
{
   cJSON *method = cJSON_GetObjectItemCaseSensitive(req, "method");
   cJSON *id = cJSON_GetObjectItemCaseSensitive(req, "id");

   if (!cJSON_IsString(method))
   {
      if (id)
         mcp_error(id, -32600, "Invalid request: missing method");
      return;
   }

   const char *m = method->valuestring;

   /* Notifications (no id) */
   if (!id)
   {
      if (strcmp(m, "notifications/cancelled") == 0)
         mcp_record_cancelled(cJSON_GetObjectItemCaseSensitive(req, "params"));
      return;
   }
   if (cli_native_bridge_enabled() && (!strncmp(m, "resources/", 10) || !strncmp(m, "prompts/", 8)))
   {
      mcp_error(id, -32601, "This owned scope exposes tools only");
      return;
   }

   if (strcmp(m, "initialize") == 0)
      handle_initialize(id);
   else if (strcmp(m, "tools/list") == 0)
      handle_tools_list(id);
   else if (strcmp(m, "tools/call") == 0)
      handle_tools_call(id, req);
   else if (strcmp(m, "resources/list") == 0)
      handle_resources_list(id);
   else if (strcmp(m, "resources/templates/list") == 0)
      handle_resources_templates_list(id);
   else if (strcmp(m, "resources/read") == 0)
      handle_resources_read(id, req);
   else if (strcmp(m, "prompts/list") == 0)
      handle_prompts_list(id);
   else if (strcmp(m, "prompts/get") == 0)
      handle_prompts_get(id, req);
   else
      mcp_error(id, -32601, "Method not found");
}

static int read_json_line(FILE *in, int first_char, char **out)
{
   size_t cap = 4096;
   size_t len = 0;
   char *buf = malloc(cap);
   if (!buf)
      return -1;

   buf[len++] = (char)first_char;
   while (1)
   {
      int ch = fgetc(in);
      if (ch == EOF)
         break;
      if (ch == '\n')
         break;
      if (ch == '\r')
      {
         int next = fgetc(in);
         if (next != '\n' && next != EOF)
            ungetc(next, in);
         break;
      }
      if (len + 1 >= cap)
      {
         size_t new_cap = cap * 2;
         char *tmp = realloc(buf, new_cap);
         if (!tmp)
         {
            free(buf);
            return -1;
         }
         buf = tmp;
         cap = new_cap;
      }
      buf[len++] = (char)ch;
   }

   buf[len] = '\0';
   *out = buf;
   return 1;
}

static int read_framed_json(FILE *in, int first_char, char **out)
{
   size_t content_length = 0;
   int saw_content_length = 0;
   char header[MCP_LINE_MAX];

   if (first_char != EOF)
      ungetc(first_char, in);

   while (fgets(header, sizeof(header), in))
   {
      if (strcmp(header, "\n") == 0 || strcmp(header, "\r\n") == 0)
      {
         if (!saw_content_length)
            return -1;
         break;
      }

      if (strncasecmp(header, "Content-Length:", 15) == 0)
      {
         char *p = header + 15;
         while (*p && isspace((unsigned char)*p))
            p++;
         char *end = NULL;
         unsigned long n = strtoul(p, &end, 10);
         if (!end || n == 0)
            return -1;
         content_length = (size_t)n;
         saw_content_length = 1;
      }
   }

   if (!saw_content_length)
      return 0;

   char *buf = malloc(content_length + 1);
   if (!buf)
      return -1;

   size_t got = fread(buf, 1, content_length, in);
   if (got != content_length)
   {
      free(buf);
      return -1;
   }
   buf[content_length] = '\0';
   *out = buf;
   return 1;
}

static int read_mcp_message(FILE *in, char **out)
{
   int ch;

   do
   {
      ch = fgetc(in);
      if (ch == EOF)
         return 0;
   } while (ch == '\n' || ch == '\r');

   if (ch == '{' || ch == '[')
   {
      g_output_ndjson = 1;
      return read_json_line(in, ch, out);
   }

   g_output_ndjson = 0;
   return read_framed_json(in, ch, out);
}

/* --- tools/list_changed watcher ---------------------------------------------
 *
 * handle_initialize advertises tools.listChanged, which tells a client "I will
 * tell you when the list changes, you need not re-poll". Nothing ever sent that
 * notification, so a client that trusted the capability never re-listed: a
 * plugin module could attach, register its commands, and remain invisible for
 * the life of the session.
 *
 * The list is owned by aimee-server, not by this bridge, so the change signal
 * has to travel. mcp.tools_list now returns the command-registry `generation`;
 * this thread samples it and emits notifications/tools/list_changed whenever it
 * moves. Polling rather than a server push because the bridge has no inbound
 * channel of its own -- and from the CLIENT's side this is still push, which is
 * what the capability actually promises.
 *
 * A server that does not return `generation` (an older one) simply never
 * triggers a notification, which is exactly the behaviour before this existed. */
static atomic_int g_watch_stop;
static pthread_t g_watch_thread;
static int g_watch_running;

/* Seconds between samples. Slow on purpose: this costs one tools_list build per
 * tick per connected bridge, and a plugin appearing a few seconds late is not a
 * cost anyone can perceive.
 *
 * A variable rather than a constant so the watcher is testable at all -- a
 * 15-second loop cannot be driven by a unit test, and an untested background
 * thread in a shipped path is exactly the thing to avoid. Also lets an operator
 * tighten or loosen it without a rebuild. */
static int g_tools_watch_interval_sec = 15;

static void tools_watch_read_interval(void)
{
   const char *env = getenv("AIMEE_MCP_TOOLS_WATCH_SECONDS");
   if (!env || !env[0])
      return;
   int v = atoi(env);
   if (v > 0)
      g_tools_watch_interval_sec = v;
}

static int tools_generation_now(double *out)
{
   cJSON *req = cJSON_CreateObject();
   if (!req)
      return -1;
   cJSON_AddStringToObject(req, "method", "mcp.tools_list");
   cJSON *resp = server_request(req, DEFAULT_TIMEOUT_MS);
   cJSON_Delete(req);
   if (!resp)
      return -1;
   cJSON *gen = cJSON_GetObjectItemCaseSensitive(resp, "generation");
   int ok = cJSON_IsNumber(gen);
   if (ok && out)
      *out = gen->valuedouble;
   cJSON_Delete(resp);
   return ok ? 0 : -1;
}

/* How long the server holds one mcp.tools_wait, and how much longer the request
 * may take in transit before the bridge gives up on it. */
#define TOOLS_WAIT_MS       290000
#define TOOLS_WAIT_GRACE_MS 15000

/* Distinguish an older server that lacks mcp.tools_wait from a transient
 * error (502/503/timeout during a server restart). Only an explicit
 * unknown/unsupported method response should permanently disable long-poll;
 * transient errors keep long_poll enabled so the bridge recovers automatically
 * instead of degrading to 15-second GET /v1/mcp/tools_list polling forever. */
static int tools_wait_error_is_unsupported(const cJSON *resp)
{
   const cJSON *err = cJSON_GetObjectItemCaseSensitive(resp, "error");
   const cJSON *msg = NULL;
   if (cJSON_IsString(err))
      msg = err;
   else if (cJSON_IsObject(err))
      msg = cJSON_GetObjectItemCaseSensitive(err, "message");
   if (!cJSON_IsString(msg))
      msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
   if (!cJSON_IsString(msg) || !msg->valuestring)
      return 0;
   const char *s = msg->valuestring;
   return strstr(s, "unknown method") != NULL || strstr(s, "Unknown method") != NULL ||
          strstr(s, "no such method") != NULL || strstr(s, "method not found") != NULL ||
          strstr(s, "Method not found") != NULL || strstr(s, "not found") != NULL ||
          strstr(s, "Not Found") != NULL || strstr(s, "unsupported") != NULL;
}

/* mcp.tools_wait: 0 with the generation once it differs from `have` or the
 * server's hold expires, 1 if the server was too busy to hold the wait, -1 on
 * failure, -2 if the server predates the method. */
static int tools_generation_wait(double have, double *out)
{
   cJSON *req = cJSON_CreateObject();
   if (!req)
      return -1;
   cJSON_AddStringToObject(req, "method", "mcp.tools_wait");
   cJSON_AddNumberToObject(req, "generation", have);
   cJSON_AddNumberToObject(req, "timeout_ms", TOOLS_WAIT_MS);
   cJSON *resp = server_request(req, TOOLS_WAIT_MS + TOOLS_WAIT_GRACE_MS);
   cJSON_Delete(req);
   if (!resp)
      return -1;
   cJSON *gen = cJSON_GetObjectItemCaseSensitive(resp, "generation");
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   int rc = -1;
   if (cJSON_IsNumber(gen))
   {
      *out = gen->valuedouble;
      rc = cJSON_IsString(status) && strcmp(status->valuestring, "busy") == 0 ? 1 : 0;
   }
   else if (tools_wait_error_is_unsupported(resp))
      rc = -2; /* an older server: no such method */
   cJSON_Delete(resp);
   return rc;
}

/* Sleep the configured interval in short slices, so stop() is prompt. */
static void tools_watch_pause(void)
{
   for (int i = 0; i < g_tools_watch_interval_sec * 10 && !atomic_load(&g_watch_stop); i++)
      usleep(100000);
}

static void *tools_watch_run(void *unused)
{
   (void)unused;
   double last = 0;
   int have_last = 0;
   /* The server holds one wait open and answers when the tool list changes,
    * instead of the bridge asking every interval. Against a server without the
    * method, or one too busy to hold the wait, it falls back to asking. */
   int long_poll = 1;

   while (!atomic_load(&g_watch_stop))
   {
      double now = 0;
      if (have_last && long_poll)
      {
         int waited = tools_generation_wait(last, &now);
         if (atomic_load(&g_watch_stop))
            break;
         if (waited == -2)
            long_poll = 0;
         if (waited != 0)
         {
            tools_watch_pause(); /* busy, failed or unsupported: do not spin */
            continue;
         }
      }
      else
      {
         if (have_last)
            tools_watch_pause();
         if (atomic_load(&g_watch_stop))
            break;
         if (tools_generation_now(&now) != 0)
         {
            tools_watch_pause(); /* server down or too old to report it */
            continue;
         }
      }
      if (!have_last)
      {
         last = now;
         have_last = 1;
         continue; /* the first sample is a baseline, not a change */
      }
      if (now == last)
         continue;
      last = now;

      cJSON *note = cJSON_CreateObject();
      if (!note)
         continue;
      cJSON_AddStringToObject(note, "jsonrpc", "2.0");
      cJSON_AddStringToObject(note, "method", "notifications/tools/list_changed");
      mcp_send(note); /* a notification carries no id */
   }
   return NULL;
}

static void tools_watch_start(void)
{
   tools_watch_read_interval();
   atomic_store(&g_watch_stop, 0);
   g_watch_running = pthread_create(&g_watch_thread, NULL, tools_watch_run, NULL) == 0;
}

static void tools_watch_stop(void)
{
   if (!g_watch_running)
      return;
   atomic_store(&g_watch_stop, 1);
   /* Not joined: the watcher may be inside a wait the server holds for
    * minutes, and the bridge is exiting. It checks the flag before it sends. */
   pthread_detach(g_watch_thread);
   g_watch_running = 0;
}

/* --- Entry point --- */

int cli_mcp_serve(void)
{
   /* Unbuffered stdout for MCP protocol. SIGPIPE is ignored process-wide
    * by cli_main so write() to a dead server socket surfaces EPIPE rather
    * than killing the bridge. */
   setvbuf(stdout, NULL, _IONBF, 0);

   /* Honour the tools.listChanged capability handle_initialize advertises. */
   tools_watch_start();

   char *message = NULL;
   int rc;

   while ((rc = read_mcp_message(stdin, &message)) > 0)
   {
      cJSON *req = cJSON_Parse(message);
      free(message);
      message = NULL;
      if (!req)
      {
         mcp_error(NULL, -32700, "Parse error");
         continue;
      }

      handle_request(req);
      cJSON_Delete(req);
   }

   free(message);
   if (rc < 0)
      mcp_error(NULL, -32700, "Parse error");
   tools_watch_stop();
   cli_workspace_reverse_channel_stop();
   cli_close(&g_conn);
   return 0;
}
