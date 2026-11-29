/* Thin compatibility adapter forwarding dstr.h to ouroboros-codec. */
#include "dstr.h"

#include <ouroboros/codec/dstr.h>
#include <stddef.h>

_Static_assert(sizeof(dstr_t) == sizeof(ouro_dstr_t), "dstr_t size mismatch");
_Static_assert(offsetof(dstr_t, data) == offsetof(ouro_dstr_t, data), "dstr_t.data offset");
_Static_assert(offsetof(dstr_t, len) == offsetof(ouro_dstr_t, len), "dstr_t.len offset");
_Static_assert(offsetof(dstr_t, cap) == offsetof(ouro_dstr_t, cap), "dstr_t.cap offset");

void dstr_init(dstr_t *s)
{
   ouro_dstr_init((ouro_dstr_t *)s);
}

void dstr_free(dstr_t *s)
{
   ouro_dstr_free((ouro_dstr_t *)s);
}

void dstr_reserve(dstr_t *s, size_t additional)
{
   ouro_dstr_reserve((ouro_dstr_t *)s, additional);
}

void dstr_append(dstr_t *s, const char *data, size_t len)
{
   ouro_dstr_append((ouro_dstr_t *)s, data, len);
}

void dstr_append_str(dstr_t *s, const char *str)
{
   ouro_dstr_append_str((ouro_dstr_t *)s, str);
}

void dstr_append_char(dstr_t *s, char c)
{
   ouro_dstr_append_char((ouro_dstr_t *)s, c);
}

void dstr_vappendf(dstr_t *s, const char *fmt, va_list ap)
{
   ouro_dstr_vappendf((ouro_dstr_t *)s, fmt, ap);
}

void dstr_appendf(dstr_t *s, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   ouro_dstr_vappendf((ouro_dstr_t *)s, fmt, ap);
   va_end(ap);
}

void dstr_reset(dstr_t *s)
{
   ouro_dstr_reset((ouro_dstr_t *)s);
}

char *dstr_steal(dstr_t *s)
{
   return ouro_dstr_steal((ouro_dstr_t *)s);
}

int dstr_read_stream(dstr_t *s, FILE *fp)
{
   return ouro_dstr_read_stream((ouro_dstr_t *)s, fp);
}

int dstr_read_file(dstr_t *s, const char *path)
{
   return ouro_dstr_read_file((ouro_dstr_t *)s, path);
}

int dstr_equals_cstr(const dstr_t *s, const char *cstr)
{
   return ouro_dstr_equals_cstr((const ouro_dstr_t *)s, cstr);
}
