/* cli_v1_workspace_push.c: detached-workspace push & chunked mirror-sync split from
 * cli_v1_routes_d.c. */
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

int cli_ws_ingest_tree(const char *remote, const char *bearer, const char *abs_root)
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
int cli_v1_mirror_sync_chunked(cJSON *req, int timeout, int json_output)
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
