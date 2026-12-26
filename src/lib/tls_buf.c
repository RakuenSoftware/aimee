#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tls_buf.h"

#include <pthread.h>
#include <stdlib.h>

#define AIMEE_TLS_BUF_RSS_RELEASE_THRESHOLD (256u * 1024u)

struct aimee_tls_buf_slot
{
   void *buf;
   size_t cap;
   int in_use;
};

static pthread_key_t g_tls_buf_key;
static pthread_once_t g_tls_buf_once = PTHREAD_ONCE_INIT;

static void tls_buf_destroy(void *p)
{
   struct aimee_tls_buf_slot *slot = (struct aimee_tls_buf_slot *)p;
   if (!slot)
      return;
   free(slot->buf);
   free(slot);
}

static void tls_buf_init_key(void)
{
   (void)pthread_key_create(&g_tls_buf_key, tls_buf_destroy);
}

void *aimee_tls_buf_acquire(size_t need, aimee_tls_buf_slot_t **slot_out)
{
   if (slot_out)
      *slot_out = NULL;
   if (need == 0)
      need = 1;
   (void)pthread_once(&g_tls_buf_once, tls_buf_init_key);
   struct aimee_tls_buf_slot *slot =
       (struct aimee_tls_buf_slot *)pthread_getspecific(g_tls_buf_key);
   if (!slot)
   {
      slot = calloc(1, sizeof(*slot));
      if (!slot)
         return malloc(need);
      if (pthread_setspecific(g_tls_buf_key, slot) != 0)
      {
         free(slot);
         return malloc(need);
      }
   }
   /* Re-entrant call on the same thread: fall back to a dedicated heap buffer. */
   if (slot->in_use)
      return malloc(need);
   if (slot->cap < need)
   {
      void *fresh = malloc(need);
      if (!fresh)
         return NULL;
      free(slot->buf);
      slot->buf = fresh;
      slot->cap = need;
   }
   slot->in_use = 1;
   if (slot_out)
      *slot_out = slot;
   return slot->buf;
}

void aimee_tls_buf_release(aimee_tls_buf_slot_t *slot, void *buf, size_t touched)
{
   if (!slot)
   {
      free(buf);
      return;
   }
   slot->in_use = 0;
   if (touched > AIMEE_TLS_BUF_RSS_RELEASE_THRESHOLD)
   {
      free(slot->buf);
      slot->buf = NULL;
      slot->cap = 0;
   }
}
