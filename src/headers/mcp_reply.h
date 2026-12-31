/* mcp_reply.h: shared MCP text/error content-array reply helpers. */
#ifndef AIMEE_MCP_REPLY_H
#define AIMEE_MCP_REPLY_H

#include "cJSON.h"

#include <stdarg.h>
#include <stdio.h>

static inline cJSON *mcp_text(const char *text)
{
   cJSON *arr = cJSON_CreateArray();
   cJSON *item = cJSON_CreateObject();
   cJSON_AddStringToObject(item, "type", "text");
   cJSON_AddStringToObject(item, "text", text ? text : "");
   cJSON_AddItemToArray(arr, item);
   return arr;
}

static inline cJSON *mcp_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static inline cJSON *mcp_error(const char *fmt, ...)
{
   char buf[1024];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(buf, sizeof(buf), fmt, ap);
   va_end(ap);
   return mcp_text(buf);
}

#endif /* AIMEE_MCP_REPLY_H */
