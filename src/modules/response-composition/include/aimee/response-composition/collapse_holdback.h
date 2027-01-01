/* collapse_holdback.h: mechanical C streaming relay holdback adapter for the
 * repetition-collapse guardrail (docs/proposals/done/repetition-collapse-guardrail.md).
 *
 * Default-off, bounded-memory, zero-heap-leak, fail-open. Sits on the canonical
 * IR-delta relay (`AIMEE_DELTA_BLOCK_DELTA`) so `observe` forwards streams
 * byte-for-byte unchanged while recording counterfactual tokens saved, and
 * `truncate` cuts degenerate verbatim loops at the coherent sentence boundary
 * with the pinned standard stop reason + `x-aimee-stop-detail: repetition_collapse`. */
#ifndef AIMEE_RESPONSE_COMPOSITION_COLLAPSE_HOLDBACK_H
#define AIMEE_RESPONSE_COMPOSITION_COLLAPSE_HOLDBACK_H

/* Self-contained block/stop enums so this header carries no cross-module include. */
typedef enum
{
   AIMEE_COLLAPSE_BLK_TEXT = 0,
   AIMEE_COLLAPSE_BLK_THINKING = 1
} aimee_collapse_block_kind_t;

typedef enum
{
   AIMEE_COLLAPSE_STOP_NONE = 0,
   AIMEE_COLLAPSE_STOP_END_TURN = 1,
   AIMEE_COLLAPSE_STOP_MAX_TOKENS = 2
} aimee_collapse_stop_reason_t;

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define AIMEE_COLLAPSE_STOP_DETAIL_HEADER "x-aimee-stop-detail"
#define AIMEE_COLLAPSE_STOP_DETAIL_VALUE  "repetition_collapse"

typedef enum
{
   AIMEE_COLLAPSE_MODE_OFF = 0,
   AIMEE_COLLAPSE_MODE_OBSERVE = 1,
   AIMEE_COLLAPSE_MODE_TRUNCATE = 2
} aimee_collapse_mode_t;

typedef struct
{
   aimee_collapse_mode_t mode;
   size_t window_bytes;
   size_t min_span_bytes;
   int min_repeats;
   size_t holdback_bytes;
   int visible_text_started;
   int collapsed;
   int stopped;
   aimee_collapse_stop_reason_t stop_reason;
   size_t dropped_holdback_bytes;
   size_t post_detect_bytes;
   size_t total_bytes;
   size_t emitted_bytes;
   size_t window_len;
   size_t window_start;
   char *window;
   size_t holdback_len;
   size_t holdback_cap;
   char *holdback;
} aimee_collapse_relay_t;

static inline aimee_collapse_mode_t aimee_collapse_mode_from_env(void)
{
   const char *v = getenv("AIMEE_REPETITION_COLLAPSE_MODE");
   if (!v || !v[0] || strcmp(v, "off") == 0)
      return AIMEE_COLLAPSE_MODE_OFF;
   if (strcmp(v, "observe") == 0)
      return AIMEE_COLLAPSE_MODE_OBSERVE;
   if (strcmp(v, "truncate") == 0)
      return AIMEE_COLLAPSE_MODE_TRUNCATE;
   return AIMEE_COLLAPSE_MODE_OFF; /* fail closed to off on unknown mode */
}

static inline void aimee_collapse_relay_init(aimee_collapse_relay_t *r, aimee_collapse_mode_t mode)
{
   memset(r, 0, sizeof(*r));
   r->mode = mode;
   r->window_bytes = 4096;
   r->min_span_bytes = 60;
   r->min_repeats = 4;
   r->holdback_bytes = 384;
   r->stop_reason = AIMEE_COLLAPSE_STOP_NONE;
   if (mode != AIMEE_COLLAPSE_MODE_OFF)
   {
      r->window = (char *)malloc(r->window_bytes);
      r->holdback_cap = r->holdback_bytes + 1024;
      r->holdback = (char *)malloc(r->holdback_cap);
      if (!r->window || !r->holdback)
      {
         /* Fail-open on OOM: disable guardrail cleanly. */
         free(r->window);
         free(r->holdback);
         r->window = NULL;
         r->holdback = NULL;
         r->mode = AIMEE_COLLAPSE_MODE_OFF;
      }
   }
}

static inline void aimee_collapse_relay_free(aimee_collapse_relay_t *r)
{
   if (!r)
      return;
   free(r->window);
   free(r->holdback);
   r->window = NULL;
   r->holdback = NULL;
}

static inline aimee_collapse_stop_reason_t
aimee_collapse_pinned_stop_reason(aimee_collapse_block_kind_t kind, int visible_text_started)
{
   if (kind == AIMEE_COLLAPSE_BLK_THINKING && visible_text_started)
      return AIMEE_COLLAPSE_STOP_END_TURN;
   return AIMEE_COLLAPSE_STOP_MAX_TOKENS;
}

static inline size_t aimee_collapse_last_sentence_boundary(const char *buf, size_t limit)
{
   if (!buf || limit == 0)
      return 0;
   for (size_t i = limit; i > 0; i--)
   {
      char c = buf[i - 1];
      if (c == '\n')
         return i;
      if (c == '.' || c == '!' || c == '?')
      {
         if (i == limit || buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\n' || buf[i] == '\r')
            return i;
      }
   }
   return 0;
}

/* Returns 1 if span looks like structural markdown table/list/code/JSON repeat. */
static inline int aimee_collapse_is_structural_repeat(const char *span, size_t len)
{
   if (!span || len == 0)
      return 1;
   size_t pipe_lines = 0, list_lines = 0, total_lines = 0;
   size_t i = 0;
   while (i < len)
   {
      while (i < len && (span[i] == ' ' || span[i] == '\t' || span[i] == '\r'))
         i++;
      size_t start = i;
      while (i < len && span[i] != '\n')
         i++;
      size_t line_len = i - start;
      if (i < len && span[i] == '\n')
         i++;
      if (line_len == 0)
         continue;
      total_lines++;
      if (span[start] == '|')
         pipe_lines++;
      if ((line_len >= 2 && (span[start] == '-' || span[start] == '*') && span[start + 1] == ' ') ||
          (line_len >= 3 && span[start] >= '0' && span[start] <= '9' && span[start + 1] == '.' &&
           span[start + 2] == ' '))
         list_lines++;
      if (line_len >= 3 &&
          ((span[start] == '`' && span[start + 1] == '`' && span[start + 2] == '`') ||
           (span[start] == '~' && span[start + 1] == '~' && span[start + 2] == '~')))
         return 1;
   }
   if (total_lines == 0)
      return 1;
   return (pipe_lines * 2 >= total_lines) || (list_lines * 2 >= total_lines);
}

/* O(window) trailing verbatim periodicity check over r->window.
 * On hit, sets *loop_start_abs to stream byte offset of first repeat and returns 1. */
static inline int aimee_collapse_detect_verbatim(const aimee_collapse_relay_t *r,
                                                 size_t *loop_start_abs)
{
   size_t n = r->window_len;
   size_t min_span = r->min_span_bytes;
   int min_rep = r->min_repeats;
   if (n < min_span * (size_t)min_rep || !r->window)
      return 0;

   size_t max_p = n / (size_t)min_rep;
   for (size_t p = min_span; p <= max_p; p++)
   {
      size_t need = p * (size_t)min_rep;
      int ok = 1;
      for (size_t off = p; off < need; off += p)
      {
         if (memcmp(r->window + n - p, r->window + n - off - p, p) != 0)
         {
            ok = 0;
            break;
         }
      }
      if (!ok)
         continue;
      if (aimee_collapse_is_structural_repeat(r->window + n - p, p))
         continue;
      size_t start_in_win = n - need;
      while (start_in_win > 0 && r->window[start_in_win - 1] == r->window[start_in_win - 1 + p])
         start_in_win--;
      size_t first_repeat = start_in_win + p;
      if (first_repeat > n)
         first_repeat = start_in_win;
      if (loop_start_abs)
         *loop_start_abs = r->window_start + first_repeat;
      return 1;
   }
   return 0;
}

typedef void (*aimee_collapse_emit_fn)(const char *bytes, size_t len, void *ctx);

/* Feed one AIMEE_DELTA_BLOCK_DELTA text/thinking chunk.
 * Returns 1 if the stream should truncate/stop now, 0 to continue. */
static inline int aimee_collapse_relay_feed(aimee_collapse_relay_t *r,
                                            aimee_collapse_block_kind_t kind, const char *delta,
                                            size_t len, aimee_collapse_emit_fn emit_fn, void *ctx)
{
   if (!r || !delta || len == 0)
      return 0;
   if (r->stopped)
      return 1;
   if (kind == AIMEE_COLLAPSE_BLK_TEXT)
      r->visible_text_started = 1;
   if (r->mode == AIMEE_COLLAPSE_MODE_OFF || !r->window || !r->holdback)
   {
      r->emitted_bytes += len;
      if (emit_fn)
         emit_fn(delta, len, ctx);
      return 0;
   }

   /* Update bounded sliding window. */
   r->total_bytes += len;
   if (len >= r->window_bytes)
   {
      memcpy(r->window, delta + (len - r->window_bytes), r->window_bytes);
      r->window_len = r->window_bytes;
      r->window_start = r->total_bytes - r->window_bytes;
   }
   else
   {
      if (r->window_len + len > r->window_bytes)
      {
         size_t drop = r->window_len + len - r->window_bytes;
         memmove(r->window, r->window + drop, r->window_len - drop);
         r->window_len -= drop;
         r->window_start += drop;
      }
      memcpy(r->window + r->window_len, delta, len);
      r->window_len += len;
   }

   /* Append to holdback (fail-open grow or flush). */
   if (r->holdback_len + len > r->holdback_cap)
   {
      size_t new_cap = r->holdback_len + len + r->holdback_bytes;
      char *grown = (char *)realloc(r->holdback, new_cap);
      if (!grown)
      {
         /* Fail-open: flush held-back + incoming bytes unchanged and disable. */
         if (r->holdback_len > 0 && emit_fn)
            emit_fn(r->holdback, r->holdback_len, ctx);
         r->emitted_bytes += r->holdback_len + len;
         r->holdback_len = 0;
         if (emit_fn)
            emit_fn(delta, len, ctx);
         r->mode = AIMEE_COLLAPSE_MODE_OFF;
         return 0;
      }
      r->holdback = grown;
      r->holdback_cap = new_cap;
   }
   memcpy(r->holdback + r->holdback_len, delta, len);
   r->holdback_len += len;

   size_t loop_start = 0;
   int hit = aimee_collapse_detect_verbatim(r, &loop_start);

   if (r->mode == AIMEE_COLLAPSE_MODE_OBSERVE)
   {
      if (hit && !r->collapsed)
         r->collapsed = 1;
      else if (r->collapsed)
         r->post_detect_bytes += len;
      if (r->holdback_len > r->holdback_bytes)
      {
         size_t flush_n = r->holdback_len - r->holdback_bytes;
         if (emit_fn)
            emit_fn(r->holdback, flush_n, ctx);
         memmove(r->holdback, r->holdback + flush_n, r->holdback_len - flush_n);
         r->holdback_len -= flush_n;
         r->emitted_bytes += flush_n;
      }
      return 0;
   }

   if (hit)
   {
      r->collapsed = 1;
      size_t cut = 0;
      if (loop_start >= r->emitted_bytes)
      {
         size_t rel = loop_start - r->emitted_bytes;
         if (rel > r->holdback_len)
            rel = r->holdback_len;
         cut = aimee_collapse_last_sentence_boundary(r->holdback, rel);
      }
      else
      {
         cut = aimee_collapse_last_sentence_boundary(r->holdback, r->holdback_len);
      }
      if (cut > 0 && emit_fn)
         emit_fn(r->holdback, cut, ctx);
      r->dropped_holdback_bytes += (r->holdback_len - cut);
      r->emitted_bytes += cut;
      r->holdback_len = 0;
      r->stopped = 1;
      r->stop_reason = aimee_collapse_pinned_stop_reason(kind, r->visible_text_started);
      return 1;
   }

   if (r->holdback_len > r->holdback_bytes)
   {
      size_t flush_n = r->holdback_len - r->holdback_bytes;
      if (emit_fn)
         emit_fn(r->holdback, flush_n, ctx);
      memmove(r->holdback, r->holdback + flush_n, r->holdback_len - flush_n);
      r->holdback_len -= flush_n;
      r->emitted_bytes += flush_n;
   }
   return 0;
}

static inline void aimee_collapse_relay_finish(aimee_collapse_relay_t *r,
                                               aimee_collapse_emit_fn emit_fn, void *ctx)
{
   if (!r || r->stopped || r->holdback_len == 0)
      return;
   if (emit_fn)
      emit_fn(r->holdback, r->holdback_len, ctx);
   r->emitted_bytes += r->holdback_len;
   r->holdback_len = 0;
}

#endif /* AIMEE_RESPONSE_COMPOSITION_COLLAPSE_HOLDBACK_H */
