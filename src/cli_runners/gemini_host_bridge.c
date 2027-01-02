/* gemini_host_bridge.c: per-turn loopback MCP HTTP server forwarding agy tool
 * calls over aimee's workspace reverse channel to the caller's local host. */
#include "gemini_host_bridge.h"

#include "cJSON.h"
#include <aimee/core/codec/base64.h>
#include "lib/ct_equal.h"
#include "lib/hex_codec.h"
#include "modules/workspace/workspace_runner_queue.h"
#include "modules/workspace/workspace_runner_registry.h"
#include "secure_zero.h"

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
extern int ws_runner_registry_announce(const char *id) __attribute__((weak));
extern int ws_runner_queue_transport(void *ctx, cJSON *request, cJSON **response)
    __attribute__((weak));

#define BRIDGE_MAX_BODY        (4u * 1024u * 1024u)
#define BRIDGE_MAX_IMAGE_BYTES (2u * 1024u * 1024u)
#define BRIDGE_MAX_TEXT_OUTPUT (2u * 1024u * 1024u)
#define BRIDGE_MAX_WORKERS     32

static int bridge_is_valid_utf8(const unsigned char *s, size_t n)
{
   size_t i = 0;
   while (i < n)
   {
      unsigned char c = s[i];
      if (c == 0x00)
         return 0;
      if (c < 0x80)
      {
         i++;
      }
      else if ((c & 0xE0) == 0xC0)
      {
         if (i + 1 >= n || c < 0xC2 || (s[i + 1] & 0xC0) != 0x80)
            return 0;
         i += 2;
      }
      else if ((c & 0xF0) == 0xE0)
      {
         if (i + 2 >= n || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80)
            return 0;
         if (c == 0xE0 && s[i + 1] < 0xA0)
            return 0;
         if (c == 0xED && s[i + 1] >= 0xA0)
            return 0; /* UTF-16 surrogate */
         i += 3;
      }
      else if ((c & 0xF8) == 0xF0)
      {
         if (i + 3 >= n || c > 0xF4 || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80 ||
             (s[i + 3] & 0xC0) != 0x80)
            return 0;
         if (c == 0xF0 && s[i + 1] < 0x90)
            return 0;
         if (c == 0xF4 && s[i + 1] > 0x8F)
            return 0;
         i += 4;
      }
      else
      {
         return 0;
      }
   }
   return 1;
}

static const char *bridge_detect_image_mime(const unsigned char *s, size_t n)
{
   if (!s)
      return NULL;
   if (n >= 8 && s[0] == 0x89 && s[1] == 'P' && s[2] == 'N' && s[3] == 'G' && s[4] == '\r' &&
       s[5] == '\n' && s[6] == 0x1A && s[7] == '\n')
      return "image/png";
   if (n >= 3 && s[0] == 0xFF && s[1] == 0xD8 && s[2] == 0xFF)
      return "image/jpeg";
   if (n >= 6 && (memcmp(s, "GIF87a", 6) == 0 || memcmp(s, "GIF89a", 6) == 0))
      return "image/gif";
   if (n >= 12 && memcmp(s, "RIFF", 4) == 0 && memcmp(s + 8, "WEBP", 4) == 0)
      return "image/webp";
   return NULL;
}

/* Produce a strictly valid NUL-terminated UTF-8 string bounded to max_bytes so
 * raw binary bytes or embedded NULs in host command/file output never break
 * JSON encoding or drop the MCP HTTP transport. */
static char *bridge_sanitize_utf8(const unsigned char *s, size_t n, size_t max_bytes)
{
   if (!s || n == 0)
      return strdup("");
   size_t limit = n > max_bytes ? max_bytes : n;
   size_t cap = limit + 64u;
   char *out = malloc(cap);
   if (!out)
      return NULL;
   size_t w = 0;
   size_t i = 0;
   while (i < limit)
   {
      if (w + 8u > cap)
      {
         size_t ncap = cap * 2u;
         char *tmp = realloc(out, ncap);
         if (!tmp)
         {
            free(out);
            return NULL;
         }
         out = tmp;
         cap = ncap;
      }
      unsigned char c = s[i];
      if (c > 0x00 && c < 0x80)
      {
         out[w++] = (char)c;
         i++;
         continue;
      }
      if ((c & 0xE0) == 0xC0 && i + 1 < limit && c >= 0xC2 && (s[i + 1] & 0xC0) == 0x80)
      {
         out[w++] = (char)s[i];
         out[w++] = (char)s[i + 1];
         i += 2;
         continue;
      }
      if ((c & 0xF0) == 0xE0 && i + 2 < limit && (s[i + 1] & 0xC0) == 0x80 &&
          (s[i + 2] & 0xC0) == 0x80 && !(c == 0xE0 && s[i + 1] < 0xA0) &&
          !(c == 0xED && s[i + 1] >= 0xA0))
      {
         out[w++] = (char)s[i];
         out[w++] = (char)s[i + 1];
         out[w++] = (char)s[i + 2];
         i += 3;
         continue;
      }
      if ((c & 0xF8) == 0xF0 && i + 3 < limit && c <= 0xF4 && (s[i + 1] & 0xC0) == 0x80 &&
          (s[i + 2] & 0xC0) == 0x80 && (s[i + 3] & 0xC0) == 0x80 &&
          !(c == 0xF0 && s[i + 1] < 0x90) && !(c == 0xF4 && s[i + 1] > 0x8F))
      {
         out[w++] = (char)s[i];
         out[w++] = (char)s[i + 1];
         out[w++] = (char)s[i + 2];
         out[w++] = (char)s[i + 3];
         i += 4;
         continue;
      }
      /* Replace embedded NUL or invalid UTF-8 byte with U+FFFD. */
      out[w++] = (char)0xEF;
      out[w++] = (char)0xBF;
      out[w++] = (char)0xBD;
      i++;
   }
   if (n > limit)
   {
      char suffix[64];
      int sn = snprintf(suffix, sizeof(suffix), "\n...[truncated %zu bytes]", n - limit);
      if (sn > 0)
      {
         if (w + (size_t)sn + 1u > cap)
         {
            char *tmp = realloc(out, w + (size_t)sn + 1u);
            if (tmp)
            {
               out = tmp;
               memcpy(out + w, suffix, (size_t)sn);
               w += (size_t)sn;
            }
         }
         else
         {
            memcpy(out + w, suffix, (size_t)sn);
            w += (size_t)sn;
         }
      }
   }
   out[w] = '\0';
   return out;
}

static char *bridge_b64_encode(const unsigned char *in, size_t len)
{
   size_t cap = aimee_codec_base64_capacity(len, AIMEE_BASE64_STANDARD);
   if (!cap)
      return NULL;
   char *out = malloc(cap);
   if (!out)
      return NULL;
   size_t written = 0;
   if (!aimee_codec_base64_encode(in, len, out, cap, AIMEE_BASE64_STANDARD, &written))
   {
      free(out);
      return NULL;
   }
   return out;
}

static char *bridge_b64_decode(const char *in, size_t *out_len)
{
   if (!in)
      return NULL;
   size_t len = strlen(in);
   size_t cap = (len / 4u) * 3u + 4u;
   char *out = malloc(cap + 1u);
   if (!out)
      return NULL;
   size_t written = 0;
   if (!aimee_codec_base64_decode(in, len, (unsigned char *)out, cap,
                                  AIMEE_BASE64_STANDARD_TEXT_COMPAT, &written))
   {
      free(out);
      return NULL;
   }
   out[written] = '\0';
   if (out_len)
      *out_len = written;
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
   aimee_hex_encode_lower(raw, hex_bytes, out);
   return 0;
}

static int bridge_ct_equal(const char *a, const char *b)
{
   return aimee_ct_equal(a, b);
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

static void bridge_send_http_ex(int fd, int status, const char *reason, const char *extra_hdrs,
                                const char *body)
{
   size_t blen = body ? strlen(body) : 0;
   char hdr[640];
   int hlen;
   if (blen > 0)
   {
      hlen = snprintf(hdr, sizeof(hdr),
                      "HTTP/1.1 %d %s\r\n"
                      "Content-Type: application/json\r\n"
                      "Content-Length: %zu\r\n"
                      "%s"
                      "Connection: close\r\n\r\n",
                      status, reason, blen, extra_hdrs ? extra_hdrs : "");
   }
   else
   {
      hlen = snprintf(hdr, sizeof(hdr),
                      "HTTP/1.1 %d %s\r\n"
                      "Content-Length: 0\r\n"
                      "%s"
                      "Connection: close\r\n\r\n",
                      status, reason, extra_hdrs ? extra_hdrs : "");
   }
   if (hlen > 0)
      (void)bridge_send_all(fd, hdr, (size_t)hlen);
   if (blen > 0)
      (void)bridge_send_all(fd, body, blen);
}

static void bridge_send_http(int fd, int status, const char *reason, const char *body)
{
   bridge_send_http_ex(fd, status, reason, NULL, body);
}

static int bridge_default_transport(void *ctx, cJSON *request, cJSON **response)
{
   gemini_host_bridge_t *bridge = (gemini_host_bridge_t *)ctx;
   int (*tx_fn)(void *, cJSON *, cJSON **) = ws_runner_queue_transport;
   if (!bridge || !bridge->runner_channel[0] || !tx_fn || bridge->stop)
   {
      cJSON_Delete(request);
      *response = NULL;
      return WS_RUNNER_IO_UNSERVED;
   }
   /* Use a stack-local queue handle instead of ws_runner_registry_get_or_create()
    * so per-turn ephemeral "runner:<hex>" channels never exhaust the 64-slot
    * detached-workspace handle table or spam stage-2 (kind 7170) on every call. */
   ws_runner_queue_t q;
   memset(&q, 0, sizeof(q));
   snprintf(q.id, sizeof(q.id), "%s", bridge->runner_channel);

   /* Retry ONLY transiently unserved submits (WS_RUNNER_IO_UNSERVED during the
    * brief gap between a client's POST /v1/runner/respond and its next poll, or
    * right after a server restart before the runner re-registers). Never retry
    * an op that was already accepted by the runner and timed out/aborted (-1),
    * which would duplicate mutating commands like git commit or builds. Do not
    * permanently latch channel_dead on a transient gap so subsequent tool calls
    * recover automatically once the host runner reconnects. */
   static const unsigned int retry_delays_ms[] = {250u, 500u, 1000u, 1500u};
   const int max_attempts = 1 + (int)(sizeof(retry_delays_ms) / sizeof(retry_delays_ms[0]));
   int rc = -1;
   for (int attempt = 0; attempt < max_attempts; attempt++)
   {
      if (bridge->stop)
      {
         rc = WS_RUNNER_IO_UNSERVED;
         break;
      }
      cJSON *wire = (attempt + 1 < max_attempts) ? cJSON_Duplicate(request, 1) : request;
      if (attempt + 1 == max_attempts)
         request = NULL;
      if (!wire)
         break;
      *response = NULL;
      pthread_mutex_lock(&bridge->tx_mu);
      rc = tx_fn(&q, wire, response);
      pthread_mutex_unlock(&bridge->tx_mu);
      if (rc == 0 && *response)
         break;
      cJSON_Delete(*response);
      *response = NULL;
      if (rc != WS_RUNNER_IO_UNSERVED)
         break;
      if (ws_runner_registry_announce)
         (void)ws_runner_registry_announce(bridge->runner_channel);
      if (attempt + 1 < max_attempts && !bridge->stop)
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

static cJSON *make_image_tool_result(const char *b64, const char *mime, const char *path,
                                     size_t raw_bytes)
{
   cJSON *res = cJSON_CreateObject();
   cJSON *content = cJSON_AddArrayToObject(res, "content");
   cJSON *img = cJSON_CreateObject();
   cJSON_AddStringToObject(img, "type", "image");
   cJSON_AddStringToObject(img, "data", b64 ? b64 : "");
   cJSON_AddStringToObject(img, "mimeType", mime ? mime : "application/octet-stream");
   cJSON_AddItemToArray(content, img);

   char note[320];
   snprintf(note, sizeof(note), "[image %s (%s, %zu bytes)]", path ? path : "",
            mime ? mime : "image", raw_bytes);
   cJSON *txt = cJSON_CreateObject();
   cJSON_AddStringToObject(txt, "type", "text");
   cJSON_AddStringToObject(txt, "text", note);
   cJSON_AddItemToArray(content, txt);
   cJSON_AddBoolToObject(res, "isError", 0);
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
   void *tx_ctx = bridge->transport ? bridge->transport_ctx : (void *)bridge;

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
      /* Keep host command timeout strictly below Vibe's 300s MCP tool_timeout_sec
       * so a hung command returns a clean MCP tool error instead of timing out
       * the HTTP transport and dropping the bridge session. */
      if (timeout_ms > 240000.0)
         timeout_ms = 240000.0;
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
      size_t decoded_len = 0;
      char *decoded = b64 ? bridge_b64_decode(b64, &decoded_len) : NULL;
      char *clean = decoded ? bridge_sanitize_utf8((const unsigned char *)decoded, decoded_len,
                                                   BRIDGE_MAX_TEXT_OUTPUT)
                            : NULL;
      size_t out_cap = (clean ? strlen(clean) : 0) + 64;
      char *msg = malloc(out_cap);
      if (msg)
         snprintf(msg, out_cap, "exit_code: %d\n%s", rc, clean ? clean : "");
      cJSON *res = make_tool_result(msg ? msg : "exit_code: -1", rc != 0);
      free(msg);
      free(clean);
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
      size_t decoded_len = 0;
      char *decoded = (ok && b64) ? bridge_b64_decode(b64, &decoded_len) : NULL;
      cJSON *res = NULL;
      if (!ok)
      {
         res = make_tool_result("host_read_file failed: could not read file on host", 1);
      }
      else if (decoded && !bridge_is_valid_utf8((const unsigned char *)decoded, decoded_len))
      {
         const char *mime = bridge_detect_image_mime((const unsigned char *)decoded, decoded_len);
         if (mime && decoded_len <= BRIDGE_MAX_IMAGE_BYTES && b64)
         {
            res = make_image_tool_result(b64, mime, path, decoded_len);
         }
         else
         {
            char msg[512];
            snprintf(msg, sizeof(msg),
                     "host_read_file: '%s' is a binary file (%s, %zu bytes) and cannot be "
                     "returned as UTF-8 text; use host_exec (e.g. python3/xxd/hexdump/aimee re) "
                     "to inspect binary files",
                     path, mime ? mime : "binary", decoded_len);
            res = make_tool_result(msg, 1);
         }
      }
      else
      {
         char *clean = decoded ? bridge_sanitize_utf8((const unsigned char *)decoded, decoded_len,
                                                      BRIDGE_MAX_TEXT_OUTPUT)
                               : NULL;
         res = make_tool_result(clean ? clean : "", 0);
         free(clean);
      }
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

/* Decode an HTTP/1.1 Transfer-Encoding: chunked body. Returns 1 when complete
 * (setting *out and *out_len), 0 if more bytes are needed, or -1 on error. */
static int bridge_decode_chunked(const char *src, size_t slen, char **out, size_t *out_len)
{
   size_t pos = 0;
   size_t cap = slen > 64 ? slen : 64;
   char *dst = malloc(cap + 1u);
   if (!dst)
      return -1;
   size_t w = 0;
   for (;;)
   {
      const char *eol = NULL;
      for (size_t i = pos; i + 1 < slen; i++)
      {
         if (src[i] == '\r' && src[i + 1] == '\n')
         {
            eol = src + i;
            break;
         }
      }
      if (!eol)
      {
         free(dst);
         return 0;
      }
      char *endp = NULL;
      unsigned long long chunk_sz = strtoull(src + pos, &endp, 16);
      if (endp == src + pos)
      {
         free(dst);
         return -1;
      }
      pos = (size_t)(eol - src) + 2u;
      if (chunk_sz == 0)
      {
         /* Need at least the final CRLF terminating empty trailers. */
         if (pos + 2u > slen)
         {
            free(dst);
            return 0;
         }
         dst[w] = '\0';
         *out = dst;
         *out_len = w;
         return 1;
      }
      if (chunk_sz > BRIDGE_MAX_BODY || w + (size_t)chunk_sz > BRIDGE_MAX_BODY)
      {
         free(dst);
         return -1;
      }
      if (pos + (size_t)chunk_sz + 2u > slen)
      {
         free(dst);
         return 0;
      }
      if (w + (size_t)chunk_sz + 1u > cap)
      {
         size_t ncap = w + (size_t)chunk_sz + 64u;
         char *tmp = realloc(dst, ncap);
         if (!tmp)
         {
            free(dst);
            return -1;
         }
         dst = tmp;
         cap = ncap;
      }
      memcpy(dst + w, src + pos, (size_t)chunk_sz);
      w += (size_t)chunk_sz;
      pos += (size_t)chunk_sz + 2u;
   }
}

static void bridge_handle_conn(gemini_host_bridge_t *bridge, int cfd)
{
   struct timeval tv = {.tv_sec = 30, .tv_usec = 0};
   setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
   setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

   size_t cap = 8192, len = 0;
   char *buf = malloc(cap);
   if (!buf)
      return;

   size_t hdr_end_off = 0;
   int have_hdr = 0;
   int is_chunked = 0;
   size_t content_len = 0;
   char *chunked_body = NULL;
   size_t chunked_len = 0;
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
      int waited_ms = 0;
      for (;;)
      {
         if (bridge->stop)
         {
            free(chunked_body);
            free(buf);
            return;
         }
         struct pollfd rpfd = {.fd = cfd, .events = POLLIN};
         int rpr = poll(&rpfd, 1, 100);
         if (rpr > 0)
            break;
         if (rpr < 0 && errno != EINTR)
         {
            free(chunked_body);
            free(buf);
            return;
         }
         waited_ms += 100;
         if (waited_ms >= 30000)
         {
            free(chunked_body);
            free(buf);
            return;
         }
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
            const char *expect = bridge_find_header(buf, found, "\r\nExpect:");
            if (expect && expect < found &&
                (strstr(expect, "100-continue") || strstr(expect, "100-Continue")))
               (void)bridge_send_all(cfd, "HTTP/1.1 100 Continue\r\n\r\n", 25);
            const char *te = bridge_find_header(buf, found, "\r\nTransfer-Encoding:");
            if (te && te < found)
            {
               const char *te_eol = strstr(te + 2, "\r\n");
               if (!te_eol || te_eol > found)
                  te_eol = found;
               for (const char *p = te; p + 7 <= te_eol; p++)
               {
                  if (strncasecmp(p, "chunked", 7) == 0)
                  {
                     is_chunked = 1;
                     break;
                  }
               }
            }
            if (!is_chunked)
            {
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
      }
      if (have_hdr)
      {
         if (is_chunked)
         {
            int crc = bridge_decode_chunked(buf + hdr_end_off + 4u, len - (hdr_end_off + 4u),
                                            &chunked_body, &chunked_len);
            if (crc < 0)
            {
               bridge_send_http(cfd, 400, "Bad Request", "{\"error\":\"invalid chunked body\"}");
               free(buf);
               return;
            }
            if (crc > 0)
               break;
         }
         else if ((len - (hdr_end_off + 4u)) >= content_len)
         {
            break;
         }
      }
   }
   if (!have_hdr)
   {
      free(chunked_body);
      free(buf);
      return;
   }
   const char *hdr_end = buf + hdr_end_off;

   /* Parse HTTP method from request line. */
   char http_method[16] = "";
   const char *sp = strchr(buf, ' ');
   if (sp && sp < hdr_end && (size_t)(sp - buf) < sizeof(http_method))
   {
      memcpy(http_method, buf, (size_t)(sp - buf));
      http_method[sp - buf] = '\0';
   }

   if (strcmp(http_method, "OPTIONS") == 0)
   {
      bridge_send_http_ex(cfd, 204, "No Content", "Allow: POST, DELETE, OPTIONS\r\n", NULL);
      free(chunked_body);
      free(buf);
      return;
   }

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
      free(chunked_body);
      free(buf);
      return;
   }

   /* Per MCP Streamable HTTP (2025-03-26): GET returns 405 when the server does
    * not open an unsolicited SSE stream; DELETE cleanly closes a session. */
   if (strcmp(http_method, "DELETE") == 0)
   {
      bridge_send_http_ex(cfd, 204, "No Content", NULL, NULL);
      free(chunked_body);
      free(buf);
      return;
   }
   if (strcmp(http_method, "POST") != 0)
   {
      bridge_send_http_ex(cfd, 405, "Method Not Allowed", "Allow: POST, DELETE\r\n", NULL);
      free(chunked_body);
      free(buf);
      return;
   }

   const char *body = is_chunked ? (chunked_body ? chunked_body : "") : (hdr_end + 4);
   size_t body_len = is_chunked ? chunked_len : content_len;
   cJSON *jreq = cJSON_ParseWithLength(body, body_len);
   free(chunked_body);
   chunked_body = NULL;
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

typedef struct
{
   gemini_host_bridge_t *bridge;
   int cfd;
   int active;
   atomic_int done;
   pthread_t tid;
} bridge_worker_t;

static void *bridge_worker_main(void *arg)
{
   bridge_worker_t *w = (bridge_worker_t *)arg;
   bridge_handle_conn(w->bridge, w->cfd);
   close(w->cfd);
   w->cfd = -1;
   atomic_store(&w->done, 1);
   return NULL;
}

static void bridge_reap_workers(bridge_worker_t *workers, int count, int join_all)
{
   for (int i = 0; i < count; i++)
   {
      if (!workers[i].active)
         continue;
      if (join_all || atomic_load(&workers[i].done))
      {
         (void)pthread_join(workers[i].tid, NULL);
         workers[i].active = 0;
         atomic_store(&workers[i].done, 0);
      }
   }
}

static void *bridge_thread_main(void *arg)
{
   gemini_host_bridge_t *bridge = (gemini_host_bridge_t *)arg;
   bridge_worker_t *workers = calloc(BRIDGE_MAX_WORKERS, sizeof(*workers));
   if (!workers)
      return NULL;

   while (!bridge->stop)
   {
      bridge_reap_workers(workers, BRIDGE_MAX_WORKERS, 0);
      struct pollfd pfd = {.fd = bridge->listen_fd, .events = POLLIN};
      int pr = poll(&pfd, 1, 100);
      if (pr <= 0)
         continue;
      int cfd = accept(bridge->listen_fd, NULL, NULL);
      if (cfd < 0)
         continue;
      bridge_reap_workers(workers, BRIDGE_MAX_WORKERS, 0);
      int slot = -1;
      for (int i = 0; i < BRIDGE_MAX_WORKERS; i++)
      {
         if (!workers[i].active)
         {
            slot = i;
            break;
         }
      }
      if (slot >= 0)
      {
         workers[slot].bridge = bridge;
         workers[slot].cfd = cfd;
         workers[slot].active = 1;
         atomic_store(&workers[slot].done, 0);
         if (pthread_create(&workers[slot].tid, NULL, bridge_worker_main, &workers[slot]) != 0)
         {
            workers[slot].active = 0;
            bridge_handle_conn(bridge, cfd);
            close(cfd);
         }
      }
      else
      {
         bridge_send_http(cfd, 503, "Service Unavailable", "{\"error\":\"bridge busy\"}");
         close(cfd);
      }
   }
   /* Join all active worker threads before returning so gemini_host_bridge_stop()
    * never leaves a worker referencing the caller's stack-allocated bridge. */
   bridge_reap_workers(workers, BRIDGE_MAX_WORKERS, 1);
   free(workers);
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
   if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 32) != 0)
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
   atomic_store(&out->channel_dead, 0);
   pthread_mutex_init(&out->tx_mu, NULL);

   if (pthread_create(&out->thread, NULL, bridge_thread_main, out) != 0)
   {
      pthread_mutex_destroy(&out->tx_mu);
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
   if (!ws_runner_queue_transport)
      return -1;
   if (ws_runner_registry_announce && ws_runner_registry_announce(runner_channel) < 0)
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

int gemini_host_bridge_write_vibe_config(const gemini_host_bridge_t *bridge, const char *vibe_home,
                                         char *cfg_path_out, size_t cfg_path_cap)
{
   if (!bridge || !bridge->active || !vibe_home || !vibe_home[0])
      return -1;
   (void)mkdir(vibe_home, 0700);
   char path[512];
   int pn = snprintf(path, sizeof(path), "%s/config.toml", vibe_home);
   if (pn <= 0 || (size_t)pn >= sizeof(path))
      return -1;

   char toml[640];
   int tn = snprintf(toml, sizeof(toml),
                     "enable_mcp = true\n"
                     "\n"
                     "[[mcp_servers]]\n"
                     "name = \"host\"\n"
                     "transport = \"streamable-http\"\n"
                     "url = \"http://127.0.0.1:%u/mcp\"\n"
                     "startup_timeout_sec = 30.0\n"
                     "tool_timeout_sec = 300.0\n"
                     "\n"
                     "[mcp_servers.auth]\n"
                     "type = \"static\"\n"
                     "headers = { Authorization = \"Bearer %s\" }\n",
                     bridge->port, bridge->token);
   if (tn <= 0 || (size_t)tn >= sizeof(toml))
      return -1;

   int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
   if (fd < 0)
      return -1;
   ssize_t w = write(fd, toml, (size_t)tn);
   aimee_secure_zero(toml, sizeof(toml));
   close(fd);
   if (w != (ssize_t)tn)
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
   pthread_mutex_destroy(&bridge->tx_mu);
   aimee_secure_zero(bridge->token, sizeof(bridge->token));
   bridge->active = 0;
}
