/* kb_http_ws.c: RFC 6455 WebSocket streams for the aimee-kb /v1 API (Phase-2).
 * See kb_http_ws.h. Server frames are unmasked text; client frames are
 * unmasked on read; ping → pong; close ends the stream. */
#include "aimee.h"
#include "kb_http_ws.h"
#include "kb_http_jobs.h"
#include "log.h"
#include <ouroboros/connection/ws.h>

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/sha.h>

extern void write_all(int fd, const char *buf, int len);

int kb_ws_is_upgrade(const char *req_buf)
{
   return ouro_ws_is_upgrade(req_buf);
}

int kb_ws_is_ws_path(const char *clean_path)
{
   if (!clean_path)
      return 0;
   if (strcmp(clean_path, "/v1/events") == 0)
      return 1;
   /* /v1/jobs/<id>/stream */
   if (strncmp(clean_path, "/v1/jobs/", 9) == 0)
   {
      size_t n = strlen(clean_path);
      return n > 7 && strcmp(clean_path + n - 7, "/stream") == 0;
   }
   return 0;
}

int kb_ws_handshake(int fd, const char *req_buf)
{
   return ouro_ws_handshake(fd, req_buf);
}

static int ws_send(int fd, unsigned char opcode, const char *payload, size_t len)
{
   return ouro_ws_send(fd, opcode, payload, len);
}

static int ws_recv(int fd, char *out, int cap, int timeout_ms)
{
   return ouro_ws_recv(fd, out, cap, timeout_ms);
}

/* ── /v1/events: invalidation subscriber registry ───────────────────────── */

#define WS_MAX_SUBS 64
static int g_subs[WS_MAX_SUBS];
static int g_sub_count = 0;
static pthread_mutex_t g_sub_mtx = PTHREAD_MUTEX_INITIALIZER;

static int subs_add(int fd)
{
   pthread_mutex_lock(&g_sub_mtx);
   int ok = 0;
   if (g_sub_count < WS_MAX_SUBS)
   {
      g_subs[g_sub_count++] = fd;
      ok = 1;
   }
   pthread_mutex_unlock(&g_sub_mtx);
   return ok;
}

static void subs_remove(int fd)
{
   pthread_mutex_lock(&g_sub_mtx);
   for (int i = 0; i < g_sub_count; i++)
   {
      if (g_subs[i] == fd)
      {
         g_subs[i] = g_subs[--g_sub_count];
         break;
      }
   }
   pthread_mutex_unlock(&g_sub_mtx);
}

static void json_escape_into(const char *s, char *out, size_t cap)
{
   size_t o = 0;
   for (const char *p = s ? s : ""; *p && o + 2 < cap; p++)
   {
      if (*p == '"' || *p == '\\')
         out[o++] = '\\';
      out[o++] = *p;
   }
   out[o] = '\0';
}

void kb_ws_publish_invalidation(const char *kind, const char *scope_kind, const char *scope_id)
{
   char k[64], sk[64], si[128];
   json_escape_into(kind ? kind : "", k, sizeof(k));
   json_escape_into(scope_kind ? scope_kind : "", sk, sizeof(sk));
   json_escape_into(scope_id ? scope_id : "", si, sizeof(si));
   char msg[512];
   int n = snprintf(msg, sizeof(msg),
                    "{\"type\":\"invalidation\",\"kind\":\"%s\",\"scope_kind\":\"%s\","
                    "\"scope_id\":\"%s\",\"ts\":%lld}",
                    k, sk, si, (long long)time(NULL));

   /* Send under g_sub_mtx rather than snapshotting fds and releasing first: a
    * concurrent serve_events() must not subs_remove() + close() a subscriber fd
    * while we are mid-send, or this frame could be written to a closed or
    * OS-recycled fd — a stray event delivered to an unrelated connection.
    * ws_send takes only g_write_mtx, so the lock order g_sub_mtx -> g_write_mtx
    * is consistent and deadlock-free. Frames are tiny and subscribers few
    * (<= WS_MAX_SUBS); the only added cost is brief contention with
    * subscriber connect/disconnect during a publish. */
   pthread_mutex_lock(&g_sub_mtx);
   for (int i = 0; i < g_sub_count; i++)
      ws_send(g_subs[i], 0x1, msg, (size_t)n);
   pthread_mutex_unlock(&g_sub_mtx);
}

static void serve_events(int fd)
{
   if (!subs_add(fd))
   {
      ws_send(fd, 0x8, NULL, 0);
      return;
   }
   /* Greet so the client knows the stream is live, then idle until close.
    * The publisher writes events to this fd from other threads. */
   const char *hello = "{\"type\":\"subscribed\",\"stream\":\"invalidations\"}";
   ws_send(fd, 0x1, hello, strlen(hello));
   char in[1024];
   for (;;)
   {
      int r = ws_recv(fd, in, sizeof(in), 30000);
      if (r == 0 || r == -1) /* client close / error */
         break;
      /* r == -2 (timeout/ping) or r > 0 (ignored client text): keep streaming */
   }
   subs_remove(fd);
   ws_send(fd, 0x8, NULL, 0);
}

/* ── /v1/jobs/{id}/stream ────────────────────────────────────────────────── */

static int job_is_terminal(const char *json)
{
   /* job status JSON carries "status":"<state>"; treat done/failed/etc as end. */
   const char *s = strstr(json, "\"status\":\"");
   if (!s)
      return 0;
   s += strlen("\"status\":\"");
   return strncmp(s, "done", 4) == 0 || strncmp(s, "failed", 6) == 0 ||
          strncmp(s, "complete", 8) == 0 || strncmp(s, "error", 5) == 0 ||
          strncmp(s, "cancelled", 9) == 0 || strncmp(s, "canceled", 8) == 0;
}

static void serve_job_stream(int fd, const char *clean_path)
{
   /* clean_path = /v1/jobs/<id>/stream → build /v1/jobs/<id> for the status fn. */
   char jobpath[128] = {0};
   size_t n = strlen(clean_path);
   if (n < 7 || n - 7 >= sizeof(jobpath))
   {
      ws_send(fd, 0x8, NULL, 0);
      return;
   }
   memcpy(jobpath, clean_path, n - 7); /* strip "/stream" */
   jobpath[n - 7] = '\0';

   char js[8192];
   char in[256];
   for (int i = 0; i < 600; i++) /* bounded: ~600 * 0.5s = 5 min ceiling */
   {
      int st = handle_get_job_status(jobpath, js, sizeof(js));
      ws_send(fd, 0x1, js, strlen(js));
      if (st != 200 || job_is_terminal(js))
         break;
      int r = ws_recv(fd, in, sizeof(in), 500); /* doubles as the poll interval */
      if (r == 0 || r == -1)                    /* client closed / error */
         break;
   }
   ws_send(fd, 0x8, NULL, 0);
}

void kb_ws_serve(int fd, const char *clean_path)
{
   aimee_log(LOG_INFO, "kb.ws", "stream opened path=%s", clean_path);
   if (strcmp(clean_path, "/v1/events") == 0)
      serve_events(fd);
   else
      serve_job_stream(fd, clean_path);
   aimee_log(LOG_INFO, "kb.ws", "stream closed path=%s", clean_path);
}

/* The kb HTTP listener is single-threaded, so a long-lived stream must run on
 * its own thread or it blocks every other request. We dup the connection fd
 * (the listener closes its own copy when handle_connection returns) and let a
 * detached thread own the dup'd fd for the stream's lifetime. */
typedef struct
{
   int fd;
   char *req;
   char *path;
} ws_spawn_arg_t;

static void *ws_thread(void *p)
{
   ws_spawn_arg_t *a = (ws_spawn_arg_t *)p;
   if (kb_ws_handshake(a->fd, a->req) == 0)
      kb_ws_serve(a->fd, a->path);
   close(a->fd);
   free(a->req);
   free(a->path);
   free(a);
   return NULL;
}

void kb_ws_spawn(int fd, const char *req_buf, const char *clean_path)
{
   ws_spawn_arg_t *a = calloc(1, sizeof(*a));
   if (!a)
      return;
   a->fd = dup(fd); /* listener closes its copy; this thread owns the dup */
   a->req = strdup(req_buf ? req_buf : "");
   a->path = strdup(clean_path ? clean_path : "");
   if (a->fd < 0 || !a->req || !a->path)
   {
      if (a->fd >= 0)
         close(a->fd);
      free(a->req);
      free(a->path);
      free(a);
      return;
   }
   pthread_t t;
   if (pthread_create(&t, NULL, ws_thread, a) != 0)
   {
      close(a->fd);
      free(a->req);
      free(a->path);
      free(a);
      return;
   }
   pthread_detach(t);
}
