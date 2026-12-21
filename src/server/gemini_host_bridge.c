/* gemini_host_bridge.c: per-turn loopback MCP HTTP server forwarding agy tool
 * calls over aimee's workspace reverse channel to the caller's local host. */
#include "gemini_host_bridge.h"

#include "cJSON.h"
#include "modules/workspace/workspace_runner_queue.h"
#include "modules/workspace/workspace_runner_registry.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

/* Standalone unit tests may link without the workspace runner module. */
extern ws_runner_queue_t *ws_runner_registry_get_or_create(const char *id) __attribute__((weak));
extern int ws_runner_queue_transport(void *ctx, cJSON *request, cJSON **response)
    __attribute__((weak));

#define BRIDGE_MAX_BODY (4u * 1024u * 1024u)

static const char g_b64_enc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static char *bridge_b64_encode(const unsigned char *in, size_t len)
{
   size_t out_len = ((len + 2u) / 3u) * 4u;
   char *out = malloc(out_len + 1u);
   if (!out)
      return NULL;
   size_t i = 0, j = 0;
   while (i + 3u <= len)
   {
      uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
      out[j++] = g_b64_enc[(v >> 18) & 63u];
      out[j++] = g_b64_enc[(v >> 12) & 63u];
      out[j++] = g_b64_enc[(v >> 6) & 63u];
      out[j++] = g_b64_enc[v & 63u];
      i += 3u;
   }
   if (i < len)
   {
      uint32_t v = (uint32_t)in[i] << 16;
      if (i + 1u < len)
         v |= (uint32_t)in[i + 1u] << 8;
      out[j++] = g_b64_enc[(v >> 18) & 63u];
      out[j++] = g_b64_enc[(v >> 12) & 63u];
      out[j++] = (i + 1u < len) ? g_b64_enc[(v >> 6) & 63u] : '=';
      out[j++] = '=';
   }
   out[j] = '\0';
   return out;
}

static int b64_val(unsigned char c)
{
   if (c >= 'A' && c <= 'Z')
      return c - 'A';
   if (c >= 'a' && c <= 'z')
      return c - 'a' + 26;
   if (c >= '0' && c <= '9')
      return c - '0' + 52;
   if (c == '+')
      return 62;
   if (c == '/')
      return 63;
   return -1;
}

static char *bridge_b64_decode(const char *in, size_t *out_len)
{
   if (!in)
      return NULL;
   size_t len = strlen(in);
   char *out = malloc((len / 4u) * 3u + 4u);
   if (!out)
      return NULL;
   size_t j = 0;
   uint32_t buf = 0;
   int bits = 0;
   for (size_t i = 0; i < len; i++)
   {
      unsigned char c = (unsigned char)in[i];
      if (c == '=' || c == '\r' || c == '\n' || c == ' ' || c == '\t')
      {
         if (c == '=')
            break;
         continue;
      }
      int v = b64_val(c);
      if (v < 0)
      {
         free(out);
         return NULL;
      }
      buf = (buf << 6) | (uint32_t)v;
      bits += 6;
      if (bits >= 8)
      {
         bits -= 8;
         out[j++] = (char)((buf >> bits) & 0xffu);
      }
   }
   out[j] = '\0';
   if (out_len)
      *out_len = j;
   return out;
}

static int bridge_random_hex(char *out, size_t hex_bytes)
{
   unsigned char raw[32];
   if (hex_bytes > sizeof(raw))
      hex_bytes = sizeof(raw);
   int fd = open("/dev/urandom", O_RDONLY);
   if (fd < 0)
      return -1;
   size_t got = 0;
   while (got < hex_bytes)
   {
      ssize_t n = read(fd, raw + got, hex_bytes - got);
      if (n <= 0)
      {
         if (n < 0 && errno == EINTR)
            continue;
         close(fd);
         return -1;
      }
      got += (size_t)n;
   }
   close(fd);
   static const char hex[] = "0123456789abcdef";
   for (size_t i = 0; i < hex_bytes; i++)
   {
      out[2 * i] = hex[(raw[i] >> 4) & 0xf];
      out[2 * i + 1] = hex[raw[i] & 0xf];
   }
   out[2 * hex_bytes] = '\0';
   return 0;
}

static int bridge_ct_equal(const char *a, const char *b)
{
   size_t la = strlen(a), lb = strlen(b);
   size_t max = la > lb ? la : lb;
   unsigned char diff = (unsigned char)(la != lb);
   for (size_t i = 0; i < max; i++)
   {
      unsigned char ca = i < la ? (unsigned char)a[i] : 0;
      unsigned char cb = i < lb ? (unsigned char)b[i] : 0;
      diff |= (unsigned char)(ca ^ cb);
   }
   return diff == 0;
}

static int bridge_send_all(int fd, const char *buf, size_t len)
{
   size_t off = 0;
   while (off < len)
   {
      ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
      if (n < 0)
      {
         if (errno == EINTR)
            continue;
         return -1;
      }
      if (n == 0)
         return -1;
      off += (size_t)n;
   }
   return 0;
}

static void bridge_send_http(int fd, int status, const char *reason, const char *body)
{
   size_t blen = body ? strlen(body) : 0;
   char hdr[512];
   int hlen = snprintf(hdr, sizeof(hdr),
                       "HTTP/1.1 %d %s\r\n"
                       "Content-Type: application/json\r\n"
                       "Content-Length: %zu\r\n"
                       "Connection: close\r\n\r\n",
                       status, reason, blen);
   if (hlen > 0)
      (void)bridge_send_all(fd, hdr, (size_t)hlen);
   if (blen > 0)
      (void)bridge_send_all(fd, body, blen);
}

/* Stripe host-bridge serialization across 16 buckets keyed by runner channel so
 * concurrent agy sessions on different runner channels never block each other,
 * while same-channel calls stay serialized for the single-in-flight queue. */
#define BRIDGE_TX_BUCKETS 16
static pthread_mutex_t g_bridge_tx_mu[BRIDGE_TX_BUCKETS] = {
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER,
};

static size_t bridge_channel_bucket(const char *channel)
{
   uint32_t h = 2166136261u;
   for (const unsigned char *p = (const unsigned char *)channel; *p; p++)
   {
      h ^= *p;
      h *= 16777619u;
   }
   return (size_t)(h % BRIDGE_TX_BUCKETS);
}

static int bridge_default_transport(void *ctx, cJSON *request, cJSON **response)
{
   const char *channel = (const char *)ctx;
   ws_runner_queue_t *(*get_fn)(const char *) = ws_runner_registry_get_or_create;
   int (*tx_fn)(void *, cJSON *, cJSON **) = ws_runner_queue_transport;
   if (!channel || !channel[0] || !get_fn || !tx_fn)
   {
      cJSON_Delete(request);
      *response = NULL;
      return WS_RUNNER_IO_UNSERVED;
   }
   ws_runner_queue_t *q = get_fn(channel);
   if (!q)
   {
      cJSON_Delete(request);
      *response = NULL;
      return WS_RUNNER_IO_UNSERVED;
   }
   /* Retry ONLY transiently unserved submits (WS_RUNNER_IO_UNSERVED during the
    * brief gap between a client's POST /v1/runner/respond and its next poll, or
    * right after a server restart before the runner re-registers). Never retry
    * an op that was already accepted by the runner and timed out/aborted (-1),
    * which would duplicate mutating commands like git commit or builds. */
   static const unsigned int retry_delays_ms[] = {250u, 500u, 1000u};
   const int max_attempts = 1 + (int)(sizeof(retry_delays_ms) / sizeof(retry_delays_ms[0]));
   size_t bucket = bridge_channel_bucket(channel);
   int rc = -1;
   for (int attempt = 0; attempt < max_attempts; attempt++)
   {
      cJSON *wire = (attempt + 1 < max_attempts) ? cJSON_Duplicate(request, 1) : request;
      if (attempt + 1 == max_attempts)
         request = NULL;
      if (!wire)
         break;
      *response = NULL;
      pthread_mutex_lock(&g_bridge_tx_mu[bucket]);
      rc = tx_fn(q, wire, response);
      pthread_mutex_unlock(&g_bridge_tx_mu[bucket]);
      if (rc == 0 && *response)
         break;
      cJSON_Delete(*response);
      *response = NULL;
      if (rc != WS_RUNNER_IO_UNSERVED)
         break;
      if (attempt + 1 < max_attempts)
         usleep(retry_delays_ms[attempt] * 1000u);
   }
   cJSON_Delete(request);
   return rc;
}

static cJSON *make_tool_def(const char *name, const char *desc, cJSON *props, const char **required,
                            int n_req)
{
   cJSON *t = cJSON_CreateObject();
   cJSON_AddStringToObject(t, "name", name);
   cJSON_AddStringToObject(t, "description", desc);
   cJSON *schema = cJSON_AddObjectToObject(t, "inputSchema");
   cJSON_AddStringToObject(schema, "type", "object");
   cJSON_AddItemToObject(schema, "properties", props);
   cJSON *req = cJSON_AddArrayToObject(schema, "required");
   for (int i = 0; i < n_req; i++)
      cJSON_AddItemToArray(req, cJSON_CreateString(required[i]));
   return t;
}

static void add_prop(cJSON *props, const char *name, const char *type, const char *desc)
{
   cJSON *p = cJSON_AddObjectToObject(props, name);
   cJSON_AddStringToObject(p, "type", type);
   cJSON_AddStringToObject(p, "description", desc);
}

static cJSON *bridge_tools_list(void)
{
   cJSON *res = cJSON_CreateObject();
   cJSON *tools = cJSON_AddArrayToObject(res, "tools");

   {
      cJSON *p = cJSON_CreateObject();
      add_prop(p, "command", "string", "Shell command to execute on the user's local host");
      add_prop(p, "cwd", "string", "Working directory on the user's local host");
      add_prop(p, "timeout_ms", "integer", "Optional timeout in milliseconds");
      const char *req[] = {"command"};
      cJSON_AddItemToArray(
          tools, make_tool_def("host_exec",
                               "Execute a shell command on the user's local machine and return "
                               "its exit code and combined stdout/stderr.",
                               p, req, 1));
   }
   {
      cJSON *p = cJSON_CreateObject();
      add_prop(p, "path", "string", "Absolute or workspace path on the user's local host");
      const char *req[] = {"path"};
      cJSON_AddItemToArray(
          tools,
          make_tool_def("host_read_file", "Read a file from the user's local machine.", p, req, 1));
   }
   {
      cJSON *p = cJSON_CreateObject();
      add_prop(p, "path", "string", "Absolute or workspace path on the user's local host");
      add_prop(p, "content", "string", "Full file content to write");
      const char *req[] = {"path", "content"};
      cJSON_AddItemToArray(
          tools,
          make_tool_def("host_write_file", "Write a file on the user's local machine.", p, req, 2));
   }
   {
      cJSON *p = cJSON_CreateObject();
      add_prop(p, "path", "string", "Directory path on the user's local host");
      add_prop(p, "pattern", "string", "Optional filename glob/substring filter");
      const char *req[] = {"path"};
      cJSON_AddItemToArray(tools,
                           make_tool_def("host_list_dir",
                                         "List entries in a directory on the user's local machine.",
                                         p, req, 1));
   }
   return res;
}

static cJSON *make_tool_result(const char *text, int is_error)
{
   cJSON *res = cJSON_CreateObject();
   cJSON *content = cJSON_AddArrayToObject(res, "content");
   cJSON *blk = cJSON_CreateObject();
   cJSON_AddStringToObject(blk, "type", "text");
   cJSON_AddStringToObject(blk, "text", text ? text : "");
   cJSON_AddItemToArray(content, blk);
   cJSON_AddBoolToObject(res, "isError", is_error ? 1 : 0);
   return res;
}

static void bridge_emit_progress(const gemini_host_bridge_t *bridge, const char *verb,
                                 const char *detail)
{
   if (!bridge || !bridge->on_progress || !verb || !verb[0])
      return;
   char clean[144];
   size_t n = 0;
   if (detail)
   {
      for (const char *p = detail; *p && n + 4 < sizeof(clean); p++)
         clean[n++] = (*p == '\n' || *p == '\r' || *p == '\t') ? ' ' : *p;
      if (detail[n] != '\0')
      {
         clean[n++] = '.';
         clean[n++] = '.';
         clean[n++] = '.';
      }
   }
   clean[n] = '\0';
   char line[224];
   if (clean[0])
      snprintf(line, sizeof(line), "> `%s`: `%s`\n", verb, clean);
   else
      snprintf(line, sizeof(line), "> `%s`\n", verb);
   bridge->on_progress(line, bridge->progress_ctx);
}

static cJSON *bridge_handle_tool_call(gemini_host_bridge_t *bridge, const cJSON *params)
{
   const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(params, "name"));
   const cJSON *args = cJSON_GetObjectItemCaseSensitive(params, "arguments");
   if (!name || !name[0])
      return make_tool_result("missing tool name", 1);

   gemini_host_transport_fn tx = bridge->transport ? bridge->transport : bridge_default_transport;
   void *tx_ctx = bridge->transport ? bridge->transport_ctx : (void *)bridge->runner_channel;

   if (strcmp(name, "host_exec") == 0)
   {
      const char *cmd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "command"));
      const char *cwd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "cwd"));
      const cJSON *jt = cJSON_GetObjectItemCaseSensitive(args, "timeout_ms");
      if (!cmd || !cmd[0])
         return make_tool_result("host_exec requires 'command'", 1);
      cJSON *req = cJSON_CreateObject();
      cJSON_AddStringToObject(req, "op", "exec_shell");
      cJSON_AddStringToObject(req, "cmd", cmd);
      if (cwd && cwd[0])
         cJSON_AddStringToObject(req, "cwd", cwd);
      double timeout_ms = (cJSON_IsNumber(jt) && jt->valuedouble > 0) ? jt->valuedouble : 120000.0;
      if (timeout_ms > 300000.0)
         timeout_ms = 300000.0;
      cJSON_AddNumberToObject(req, "timeout_ms", timeout_ms);
      bridge_emit_progress(bridge, "host_exec", cmd);
      cJSON *resp = NULL;
      int trc = tx(tx_ctx, req, &resp);
      if (trc != 0 || !resp)
      {
         const char *reason = (trc == WS_RUNNER_IO_UNSERVED)
                                  ? "local host runner unavailable"
                                  : "timed out or aborted waiting for local host command";
         char note[96], msg_err[128];
         snprintf(note, sizeof(note), "failed: %s", reason);
         snprintf(msg_err, sizeof(msg_err), "host_exec failed: %s", reason);
         bridge_emit_progress(bridge, "host_exec", note);
         return make_tool_result(msg_err, 1);
      }
      const cJSON *jrc = cJSON_GetObjectItemCaseSensitive(resp, "rc");
      int rc = cJSON_IsNumber(jrc) ? (int)jrc->valuedouble : -1;
      if (rc != 0)
      {
         char rc_note[32];
         snprintf(rc_note, sizeof(rc_note), "exit %d", rc);
         bridge_emit_progress(bridge, "host_exec", rc_note);
      }
      const char *b64 = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp, "output"));
      char *decoded = b64 ? bridge_b64_decode(b64, NULL) : NULL;
      size_t out_cap = (decoded ? strlen(decoded) : 0) + 64;
      char *msg = malloc(out_cap);
      if (msg)
         snprintf(msg, out_cap, "exit_code: %d\n%s", rc, decoded ? decoded : "");
      cJSON *res = make_tool_result(msg ? msg : "exit_code: -1", rc != 0);
      free(msg);
      free(decoded);
      cJSON_Delete(resp);
      return res;
   }
   if (strcmp(name, "host_read_file") == 0)
   {
      const char *path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "path"));
      if (!path || !path[0])
         return make_tool_result("host_read_file requires 'path'", 1);
      cJSON *req = cJSON_CreateObject();
      cJSON_AddStringToObject(req, "op", "read_all");
      cJSON_AddStringToObject(req, "path", path);
      bridge_emit_progress(bridge, "host_read_file", path);
      cJSON *resp = NULL;
      int trc = tx(tx_ctx, req, &resp);
      if (trc != 0 || !resp)
         return make_tool_result(trc == WS_RUNNER_IO_UNSERVED
                                     ? "host_read_file failed: local host runner unavailable"
                                     : "host_read_file failed: timed out waiting for local host",
                                 1);
      int ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "ok"));
      const char *b64 = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp, "data"));
      char *decoded = (ok && b64) ? bridge_b64_decode(b64, NULL) : NULL;
      cJSON *res = make_tool_result(ok ? (decoded ? decoded : "")
                                       : "host_read_file failed: could not read file on host",
                                    !ok);
      free(decoded);
      cJSON_Delete(resp);
      return res;
   }
   if (strcmp(name, "host_write_file") == 0)
   {
      const char *path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "path"));
      const char *content = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "content"));
      if (!path || !path[0] || !content)
         return make_tool_result("host_write_file requires 'path' and 'content'", 1);
      char *enc = bridge_b64_encode((const unsigned char *)content, strlen(content));
      if (!enc)
         return make_tool_result("out of memory", 1);
      cJSON *req = cJSON_CreateObject();
      cJSON_AddStringToObject(req, "op", "write_all");
      cJSON_AddStringToObject(req, "path", path);
      cJSON_AddStringToObject(req, "data", enc);
      free(enc);
      bridge_emit_progress(bridge, "host_write_file", path);
      cJSON *resp = NULL;
      int trc = tx(tx_ctx, req, &resp);
      if (trc != 0 || !resp)
         return make_tool_result(trc == WS_RUNNER_IO_UNSERVED
                                     ? "host_write_file failed: local host runner unavailable"
                                     : "host_write_file failed: timed out waiting for local host",
                                 1);
      int ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "ok"));
      cJSON_Delete(resp);
      return make_tool_result(ok ? "ok" : "host_write_file failed on host", !ok);
   }
   if (strcmp(name, "host_list_dir") == 0)
   {
      const char *path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "path"));
      const char *pattern = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "pattern"));
      if (!path || !path[0])
         return make_tool_result("host_list_dir requires 'path'", 1);
      cJSON *req = cJSON_CreateObject();
      cJSON_AddStringToObject(req, "op", "list");
      cJSON_AddStringToObject(req, "dir", path);
      if (pattern && pattern[0])
         cJSON_AddStringToObject(req, "pattern", pattern);
      bridge_emit_progress(bridge, "host_list_dir", path);
      cJSON *resp = NULL;
      int trc = tx(tx_ctx, req, &resp);
      if (trc != 0 || !resp)
         return make_tool_result(trc == WS_RUNNER_IO_UNSERVED
                                     ? "host_list_dir failed: local host runner unavailable"
                                     : "host_list_dir failed: timed out waiting for local host",
                                 1);
      int ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(resp, "ok"));
      const cJSON *entries = cJSON_GetObjectItemCaseSensitive(resp, "entries");
      char *text = ok && cJSON_IsArray(entries) ? cJSON_PrintUnformatted(entries) : NULL;
      cJSON *res =
          make_tool_result(ok ? (text ? text : "[]") : "host_list_dir failed on host", !ok);
      free(text);
      cJSON_Delete(resp);
      return res;
   }
   return make_tool_result("unknown tool", 1);
}

static const char *bridge_find_header(const char *buf, const char *hdr_end, const char *prefix)
{
   size_t plen = strlen(prefix);
   for (const char *p = buf; p + plen <= hdr_end; p++)
   {
      if (strncasecmp(p, prefix, plen) == 0)
         return p;
   }
   return NULL;
}

static void bridge_handle_conn(gemini_host_bridge_t *bridge, int cfd)
{
   struct timeval tv = {.tv_sec = 5, .tv_usec = 0};
   setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
   setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

   size_t cap = 8192, len = 0;
   char *buf = malloc(cap);
   if (!buf)
      return;

   size_t hdr_end_off = 0;
   int have_hdr = 0;
   size_t content_len = 0;
   for (;;)
   {
      if (len + 4096 + 1 > cap)
      {
         size_t ncap = cap * 2;
         if (ncap > BRIDGE_MAX_BODY + 16384)
            ncap = BRIDGE_MAX_BODY + 16384;
         if (len + 1 >= ncap)
            break;
         char *tmp = realloc(buf, ncap);
         if (!tmp)
            break;
         buf = tmp;
         cap = ncap;
      }
      ssize_t n = recv(cfd, buf + len, cap - len - 1, 0);
      if (n <= 0)
      {
         if (n < 0 && errno == EINTR)
            continue;
         break;
      }
      len += (size_t)n;
      buf[len] = '\0';
      if (!have_hdr)
      {
         const char *found = strstr(buf, "\r\n\r\n");
         if (found)
         {
            have_hdr = 1;
            hdr_end_off = (size_t)(found - buf);
            const char *cl = bridge_find_header(buf, found, "\r\nContent-Length:");
            if (cl && cl < found)
               content_len = (size_t)strtoull(cl + 17, NULL, 10);
            if (content_len > BRIDGE_MAX_BODY)
            {
               bridge_send_http(cfd, 413, "Payload Too Large", "{\"error\":\"too large\"}");
               free(buf);
               return;
            }
         }
      }
      if (have_hdr && (len - (hdr_end_off + 4u)) >= content_len)
         break;
   }
   if (!have_hdr)
   {
      free(buf);
      return;
   }
   const char *hdr_end = buf + hdr_end_off;

   /* Verify Authorization: Bearer <bridge->token>. */
   char expected_auth[128];
   snprintf(expected_auth, sizeof(expected_auth), "Bearer %s", bridge->token);
   int authed = 0;
   const char *auth = bridge_find_header(buf, hdr_end, "\r\nAuthorization:");
   if (auth && auth < hdr_end)
   {
      auth += 16;
      while (*auth == ' ' || *auth == '\t')
         auth++;
      const char *eol = strstr(auth, "\r\n");
      if (eol && eol <= hdr_end)
      {
         size_t alen = (size_t)(eol - auth);
         while (alen > 0 && (auth[alen - 1] == ' ' || auth[alen - 1] == '\t'))
            alen--;
         char got[128];
         if (alen < sizeof(got))
         {
            memcpy(got, auth, alen);
            got[alen] = '\0';
            authed = bridge_ct_equal(got, expected_auth);
         }
      }
   }
   if (!authed)
   {
      bridge_send_http(cfd, 401, "Unauthorized", "{\"error\":\"unauthorized\"}");
      free(buf);
      return;
   }

   const char *body = hdr_end + 4;
   cJSON *jreq = cJSON_ParseWithLength(body, content_len);
   if (!jreq || !cJSON_IsObject(jreq))
   {
      cJSON_Delete(jreq);
      bridge_send_http(cfd, 400, "Bad Request", "{\"error\":\"invalid json\"}");
      free(buf);
      return;
   }

   const char *method = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(jreq, "method"));
   const cJSON *id = cJSON_GetObjectItemCaseSensitive(jreq, "id");
   const cJSON *params = cJSON_GetObjectItemCaseSensitive(jreq, "params");

   if (!id || (method && strncmp(method, "notifications/", 14) == 0))
   {
      cJSON_Delete(jreq);
      bridge_send_http(cfd, 202, "Accepted", "");
      free(buf);
      return;
   }

   cJSON *jresp = cJSON_CreateObject();
   cJSON_AddStringToObject(jresp, "jsonrpc", "2.0");
   cJSON_AddItemToObject(jresp, "id", cJSON_Duplicate(id, 1));

   if (method && strcmp(method, "initialize") == 0)
   {
      cJSON *res = cJSON_AddObjectToObject(jresp, "result");
      cJSON_AddStringToObject(res, "protocolVersion", "2025-03-26");
      cJSON *caps = cJSON_AddObjectToObject(res, "capabilities");
      (void)cJSON_AddObjectToObject(caps, "tools");
      cJSON *info = cJSON_AddObjectToObject(res, "serverInfo");
      cJSON_AddStringToObject(info, "name", "aimee-host-bridge");
      cJSON_AddStringToObject(info, "version", "1.0");
   }
   else if (method && strcmp(method, "ping") == 0)
   {
      (void)cJSON_AddObjectToObject(jresp, "result");
   }
   else if (method && strcmp(method, "tools/list") == 0)
   {
      cJSON_AddItemToObject(jresp, "result", bridge_tools_list());
   }
   else if (method && strcmp(method, "tools/call") == 0)
   {
      atomic_fetch_add(&bridge->in_flight, 1);
      cJSON *tool_res = bridge_handle_tool_call(bridge, params);
      atomic_fetch_sub(&bridge->in_flight, 1);
      cJSON_AddItemToObject(jresp, "result", tool_res);
   }
   else
   {
      cJSON *err = cJSON_AddObjectToObject(jresp, "error");
      cJSON_AddNumberToObject(err, "code", -32601);
      cJSON_AddStringToObject(err, "message", "method not found");
   }

   char *out = cJSON_PrintUnformatted(jresp);
   cJSON_Delete(jresp);
   cJSON_Delete(jreq);
   bridge_send_http(cfd, 200, "OK", out ? out : "{}");
   free(out);
   free(buf);
}

static void *bridge_thread_main(void *arg)
{
   gemini_host_bridge_t *bridge = (gemini_host_bridge_t *)arg;
   while (!bridge->stop)
   {
      struct pollfd pfd = {.fd = bridge->listen_fd, .events = POLLIN};
      int pr = poll(&pfd, 1, 100);
      if (pr <= 0)
         continue;
      int cfd = accept(bridge->listen_fd, NULL, NULL);
      if (cfd < 0)
         continue;
      bridge_handle_conn(bridge, cfd);
      close(cfd);
   }
   return NULL;
}

int gemini_host_bridge_start_with_transport(const char *runner_channel,
                                            gemini_host_transport_fn transport, void *transport_ctx,
                                            gemini_host_bridge_t *out)
{
   if (!out || !runner_channel || !runner_channel[0])
      return -1;
   memset(out, 0, sizeof(*out));
   out->listen_fd = -1;
   if (bridge_random_hex(out->token, 16) != 0)
      return -1;

   int fd = socket(AF_INET, SOCK_STREAM, 0);
   if (fd < 0)
      return -1;
   int one = 1;
   setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
   struct sockaddr_in addr = {0};
   addr.sin_family = AF_INET;
   addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   addr.sin_port = 0;
   if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 8) != 0)
   {
      close(fd);
      return -1;
   }
   socklen_t alen = sizeof(addr);
   if (getsockname(fd, (struct sockaddr *)&addr, &alen) != 0)
   {
      close(fd);
      return -1;
   }
   out->listen_fd = fd;
   out->port = (unsigned)ntohs(addr.sin_port);
   snprintf(out->runner_channel, sizeof(out->runner_channel), "%s", runner_channel);
   out->transport = transport;
   out->transport_ctx = transport_ctx;
   out->stop = 0;

   if (pthread_create(&out->thread, NULL, bridge_thread_main, out) != 0)
   {
      close(fd);
      out->listen_fd = -1;
      return -1;
   }
   out->active = 1;
   return 0;
}

int gemini_host_bridge_start(const char *runner_channel, gemini_host_bridge_t *out)
{
   if (!runner_channel || !runner_channel[0])
      return -1;
   if (!ws_runner_registry_get_or_create || !ws_runner_queue_transport)
      return -1;
   return gemini_host_bridge_start_with_transport(runner_channel, NULL, NULL, out);
}

int gemini_host_bridge_write_mcp_config(const gemini_host_bridge_t *bridge, const char *home,
                                        char *cfg_path_out, size_t cfg_path_cap)
{
   if (!bridge || !bridge->active || !home || !home[0])
      return -1;
   char gdir[512], cdir[512], path[512];
   snprintf(gdir, sizeof(gdir), "%s/.gemini", home);
   snprintf(cdir, sizeof(cdir), "%s/.gemini/config", home);
   snprintf(path, sizeof(path), "%s/.gemini/config/mcp_config.json", home);
   (void)mkdir(gdir, 0700);
   (void)mkdir(cdir, 0700);

   cJSON *root = cJSON_CreateObject();
   cJSON *servers = cJSON_AddObjectToObject(root, "mcpServers");
   cJSON *host = cJSON_AddObjectToObject(servers, "host");
   cJSON_AddBoolToObject(host, "disabled", 0);
   char url[128], auth[128];
   snprintf(url, sizeof(url), "http://127.0.0.1:%u/mcp", bridge->port);
   snprintf(auth, sizeof(auth), "Bearer %s", bridge->token);
   cJSON_AddStringToObject(host, "serverUrl", url);
   cJSON *headers = cJSON_AddObjectToObject(host, "headers");
   cJSON_AddStringToObject(headers, "Authorization", auth);

   char *json = cJSON_PrintUnformatted(root);
   cJSON_Delete(root);
   if (!json)
      return -1;

   int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
   if (fd < 0)
   {
      free(json);
      return -1;
   }
   size_t jlen = strlen(json);
   ssize_t w = write(fd, json, jlen);
   close(fd);
   free(json);
   if (w != (ssize_t)jlen)
   {
      unlink(path);
      return -1;
   }
   if (cfg_path_out && cfg_path_cap > 0)
      snprintf(cfg_path_out, cfg_path_cap, "%s", path);
   return 0;
}

void gemini_host_bridge_stop(gemini_host_bridge_t *bridge)
{
   if (!bridge || !bridge->active)
      return;
   bridge->stop = 1;
   if (bridge->listen_fd >= 0)
      shutdown(bridge->listen_fd, SHUT_RDWR);
   (void)pthread_join(bridge->thread, NULL);
   if (bridge->listen_fd >= 0)
   {
      close(bridge->listen_fd);
      bridge->listen_fd = -1;
   }
   memset(bridge->token, 0, sizeof(bridge->token));
   bridge->active = 0;
}
