/* dstr.h: lightweight dynamic string library (forwarded to ouroboros-codec) */
#ifndef DEC_DSTR_H
#define DEC_DSTR_H 1

#include <ouroboros/codec/dstr.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

typedef struct
{
   char *data;
   size_t len;
   size_t cap;
} dstr_t;

_Static_assert(sizeof(dstr_t) == sizeof(ouro_dstr_t), "dstr_t size mismatch");
_Static_assert(offsetof(dstr_t, data) == offsetof(ouro_dstr_t, data), "dstr_t.data offset");
_Static_assert(offsetof(dstr_t, len) == offsetof(ouro_dstr_t, len), "dstr_t.len offset");
_Static_assert(offsetof(dstr_t, cap) == offsetof(ouro_dstr_t, cap), "dstr_t.cap offset");

static inline void dstr_init(dstr_t *s)
{
   ouro_dstr_init((ouro_dstr_t *)s);
}

static inline void dstr_free(dstr_t *s)
{
   ouro_dstr_free((ouro_dstr_t *)s);
}

static inline void dstr_append(dstr_t *s, const char *data, size_t len)
{
   ouro_dstr_append((ouro_dstr_t *)s, data, len);
}

static inline void dstr_append_str(dstr_t *s, const char *str)
{
   ouro_dstr_append_str((ouro_dstr_t *)s, str);
}

static inline void dstr_append_char(dstr_t *s, char c)
{
   ouro_dstr_append_char((ouro_dstr_t *)s, c);
}

__attribute__((format(printf, 2, 3))) static inline void dstr_appendf(dstr_t *s, const char *fmt,
                                                                      ...)
{
   va_list ap;
   va_start(ap, fmt);
   ouro_dstr_vappendf((ouro_dstr_t *)s, fmt, ap);
   va_end(ap);
}

static inline void dstr_vappendf(dstr_t *s, const char *fmt, va_list ap)
{
   ouro_dstr_vappendf((ouro_dstr_t *)s, fmt, ap);
}

static inline void dstr_reset(dstr_t *s)
{
   ouro_dstr_reset((ouro_dstr_t *)s);
}

static inline void dstr_reserve(dstr_t *s, size_t additional)
{
   ouro_dstr_reserve((ouro_dstr_t *)s, additional);
}

static inline char *dstr_steal(dstr_t *s)
{
   return ouro_dstr_steal((ouro_dstr_t *)s);
}

static inline int dstr_read_stream(dstr_t *s, FILE *fp)
{
   return ouro_dstr_read_stream((ouro_dstr_t *)s, fp);
}

static inline int dstr_read_file(dstr_t *s, const char *path)
{
   return ouro_dstr_read_file((ouro_dstr_t *)s, path);
}

static inline int dstr_equals_cstr(const dstr_t *s, const char *cstr)
{
   return ouro_dstr_equals_cstr((const ouro_dstr_t *)s, cstr);
}

/* Return the string data (always NUL-terminated, never NULL). */
static inline const char *dstr_cstr(const dstr_t *s)
{
   return s->data ? s->data : "";
}

/* Return the current length. */
static inline size_t dstr_len(const dstr_t *s)
{
   return s->len;
}

#endif /* DEC_DSTR_H */
