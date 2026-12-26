/* module_json_call.c: see headers/module_json_call.h.
 *
 * Deliberately does not decide what a failure means. Whether an unreachable
 * module is a 502, an API error, or a silent no-op is the caller's policy, and
 * the three existing consumers answer it three different ways.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "module_json_call.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Thread-local reusable reply buffer so hot-path module calls with 16-24 MB
 * upper bounds do not trigger mmap/munmap + cross-core TLB shootdowns on every
 * small reply. When a reply actually touches more than 256 KB of physical pages
 * we release the buffer back to the OS so steady-state RSS stays minimal;
 * pthread_key_t ensures clean free on thread exit for LSan/ASan. */
typedef struct
{
   char *buf;
   size_t cap;
} tls_reply_buf_t;

#define TLS_REPLY_RSS_RELEASE_THRESHOLD (256u * 1024u)

static pthread_key_t g_reply_buf_key;
static pthread_once_t g_reply_buf_once = PTHREAD_ONCE_INIT;

static void tls_reply_buf_destroy(void *p)
{
   tls_reply_buf_t *slot = (tls_reply_buf_t *)p;
   if (!slot)
      return;
   free(slot->buf);
   free(slot);
}

static void tls_reply_buf_init_key(void)
{
   (void)pthread_key_create(&g_reply_buf_key, tls_reply_buf_destroy);
}

static char *tls_reply_buf_acquire(size_t need, tls_reply_buf_t **slot_out)
{
   *slot_out = NULL;
   (void)pthread_once(&g_reply_buf_once, tls_reply_buf_init_key);
   tls_reply_buf_t *slot = (tls_reply_buf_t *)pthread_getspecific(g_reply_buf_key);
   if (!slot)
   {
      slot = calloc(1, sizeof(*slot));
      if (!slot)
         return malloc(need);
      if (pthread_setspecific(g_reply_buf_key, slot) != 0)
      {
         free(slot);
         return malloc(need);
      }
   }
   if (slot->cap < need)
   {
      char *fresh = malloc(need);
      if (!fresh)
         return NULL;
      free(slot->buf);
      slot->buf = fresh;
      slot->cap = need;
   }
   *slot_out = slot;
   return slot->buf;
}

static void tls_reply_buf_release(tls_reply_buf_t *slot, char *buf, size_t touched)
{
   if (!slot)
   {
      free(buf);
      return;
   }
   if (touched > TLS_REPLY_RSS_RELEASE_THRESHOLD)
   {
      free(slot->buf);
      slot->buf = NULL;
      slot->cap = 0;
   }
}

uint64_t aimee_module_call_deadline_ns(int timeout_ms)
{
   if (timeout_ms <= 0)
      return 0;
   struct timespec ts;
   if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
      return 0; /* no clock: fall back to "no deadline" rather than a past one,
                 * which would fail every call instantly. */
   return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec +
          (uint64_t)timeout_ms * 1000000ull;
}

cJSON *aimee_module_json_call_raw(uint32_t event_kind, uint32_t stage_id, const char *body,
                                  size_t body_len, size_t max_body, int timeout_ms,
                                  ouro_module_call_result_t *result)
{
   if (result)
      *result = OURO_MODULE_CALL_INVALID_ARGUMENT;
   if (!body || max_body == 0 || max_body > UINT32_MAX)
      return NULL;

   if (body_len > max_body)
   {
      if (result)
         *result = OURO_MODULE_CALL_INVALID_REQUEST;
      return NULL;
   }

   /* A module that is not attached is the ordinary case for an optional one. */
   if (!obs_bus_module_available(event_kind))
   {
      if (result)
         *result = OURO_MODULE_CALL_CAPABILITY_ABSENT;
      return NULL;
   }

   tls_reply_buf_t *slot = NULL;
   char *response = tls_reply_buf_acquire(max_body, &slot);
   if (!response)
   {
      if (result)
         *result = OURO_MODULE_CALL_INTERNAL;
      return NULL;
   }

   uint32_t response_len = 0;
   ouro_module_call_result_t rc = obs_bus_module_call(
       event_kind, stage_id, 0, aimee_module_call_deadline_ns(timeout_ms), body, (uint32_t)body_len,
       response, (uint32_t)max_body, &response_len, NULL, NULL);
   if (result)
      *result = rc;
   if (rc != OURO_MODULE_CALL_OK)
   {
      tls_reply_buf_release(slot, response, response_len);
      return NULL;
   }

   cJSON *parsed = cJSON_ParseWithLength(response, response_len);
   tls_reply_buf_release(slot, response, response_len);
   /* rc stays OK on an unparseable body: the module answered, the payload was
    * the problem. The caller distinguishes the two by result vs NULL return. */
   return parsed;
}

cJSON *aimee_module_json_call(uint32_t event_kind, uint32_t stage_id, cJSON *request,
                              size_t max_body, int timeout_ms, ouro_module_call_result_t *result)
{
   if (result)
      *result = OURO_MODULE_CALL_INVALID_ARGUMENT;
   if (!request)
      return NULL;

   /* Ask before serializing. Printing a body for a module that is not attached
    * is pure waste, and this is the ordinary case for an optional module. */
   if (!obs_bus_module_available(event_kind))
   {
      cJSON_Delete(request);
      if (result)
         *result = OURO_MODULE_CALL_CAPABILITY_ABSENT;
      return NULL;
   }

   char *wire = cJSON_PrintUnformatted(request);
   cJSON_Delete(request);
   if (!wire)
   {
      if (result)
         *result = OURO_MODULE_CALL_INTERNAL;
      return NULL;
   }

   cJSON *parsed = aimee_module_json_call_raw(event_kind, stage_id, wire, strlen(wire), max_body,
                                              timeout_ms, result);
   free(wire);
   return parsed;
}
