/* json_escape.h: header-only bounded RFC 8259 JSON string escaping helpers. */
#ifndef AIMEE_JSON_ESCAPE_H
#define AIMEE_JSON_ESCAPE_H 1

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* Append JSON-escaped contents of `src` (without surrounding quotes) into
 * `dst[0..cap-1]` starting at `*off`, advancing `*off` and always keeping
 * `dst` NUL-terminated when `cap > 0`. Stops cleanly without partial escape
 * sequences if the remaining capacity would be exceeded. */
static inline void aimee_json_escape_append(char *dst, size_t cap, size_t *off, const char *src)
{
   if (!dst || cap == 0 || !off)
      return;
   if (*off >= cap)
   {
      dst[cap - 1] = '\0';
      return;
   }
   size_t pos = *off;
   const unsigned char *p = (const unsigned char *)(src ? src : "");
   for (; *p && pos + 1 < cap; p++)
   {
      const char *esc = NULL;
      char ubuf[7];
      switch (*p)
      {
      case '\\':
         esc = "\\\\";
         break;
      case '"':
         esc = "\\\"";
         break;
      case '\b':
         esc = "\\b";
         break;
      case '\f':
         esc = "\\f";
         break;
      case '\n':
         esc = "\\n";
         break;
      case '\r':
         esc = "\\r";
         break;
      case '\t':
         esc = "\\t";
         break;
      default:
         if (*p < 0x20u)
         {
            snprintf(ubuf, sizeof(ubuf), "\\u%04x", (unsigned int)*p);
            esc = ubuf;
         }
         break;
      }
      if (esc)
      {
         size_t elen = strlen(esc);
         if (pos + elen >= cap)
            break;
         memcpy(dst + pos, esc, elen);
         pos += elen;
      }
      else
      {
         dst[pos++] = (char)*p;
      }
   }
   dst[pos] = '\0';
   *off = pos;
}

static inline void aimee_json_escape(char *dst, size_t cap, const char *src)
{
   size_t off = 0;
   aimee_json_escape_append(dst, cap, &off, src);
}

#endif /* AIMEE_JSON_ESCAPE_H */
