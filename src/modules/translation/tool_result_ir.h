/* tool_result_ir.h -- canonical IR block envelope for multimodal TOOL_RESULT
 * content inside b->tool_result (no aimee_ir.h ABI change, no cross-protocol
 * leakage between frontends and backends). */
#ifndef AIMEE_TRANSLATION_TOOL_RESULT_IR_H
#define AIMEE_TRANSLATION_TOOL_RESULT_IR_H

#include <aimee/translation/aimee_frontend.h>
#include "cJSON.h"

#include <stdlib.h>
#include <string.h>

static inline cJSON *tool_result_ir_encode(const aimee_block_t *blocks, int n_blocks)
{
   if (!blocks || n_blocks <= 0)
      return NULL;
   cJSON *env = cJSON_CreateObject();
   if (!env)
      return NULL;
   cJSON *arr = cJSON_AddArrayToObject(env, "$aimee_ir_blocks");
   if (!arr)
   {
      cJSON_Delete(env);
      return NULL;
   }
   for (int i = 0; i < n_blocks; i++)
   {
      const aimee_block_t *b = &blocks[i];
      cJSON *item = cJSON_CreateObject();
      if (!item)
      {
         cJSON_Delete(env);
         return NULL;
      }
      if (b->type == AIMEE_BLK_TEXT)
      {
         cJSON_AddStringToObject(item, "kind", "text");
         cJSON_AddStringToObject(item, "text", b->text ? b->text : "");
      }
      else if (b->type == AIMEE_BLK_IMAGE || b->type == AIMEE_BLK_DOCUMENT)
      {
         cJSON_AddStringToObject(item, "kind", b->type == AIMEE_BLK_IMAGE ? "image" : "document");
         if (b->media_type && b->media_type[0])
            cJSON_AddStringToObject(item, "media_type", b->media_type);
         cJSON_AddStringToObject(item, "media_ref", b->media_ref ? b->media_ref : "");
      }
      else
      {
         cJSON_AddStringToObject(item, "kind", "text");
         char *raw = b->raw ? cJSON_PrintUnformatted(b->raw) : NULL;
         cJSON_AddStringToObject(item, "text", raw ? raw : "");
         free(raw);
      }
      cJSON_AddItemToArray(arr, item);
   }
   return env;
}

static inline int tool_result_ir_decode(const cJSON *val, aimee_message_t *out)
{
   memset(out, 0, sizeof *out);
   if (!val || !cJSON_IsObject(val))
      return -1;
   const cJSON *arr = cJSON_GetObjectItemCaseSensitive(val, "$aimee_ir_blocks");
   if (!arr || !cJSON_IsArray(arr))
      return -1;
   int n = cJSON_GetArraySize(arr);
   if (n <= 0 || n > AIMEE_IR_MAX_BLOCKS)
      return -1;
   aimee_block_t *blocks = calloc((size_t)n, sizeof *blocks);
   if (!blocks)
      return -1;
   for (int i = 0; i < n; i++)
   {
      const cJSON *it = cJSON_GetArrayItem(arr, i);
      const char *kind = cJSON_IsObject(it)
                             ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "kind"))
                             : NULL;
      if (kind && (strcmp(kind, "image") == 0 || strcmp(kind, "document") == 0))
      {
         blocks[i].type = strcmp(kind, "image") == 0 ? AIMEE_BLK_IMAGE : AIMEE_BLK_DOCUMENT;
         const char *mt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "media_type"));
         const char *mr = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "media_ref"));
         blocks[i].media_type = mt ? strdup(mt) : NULL;
         blocks[i].media_ref = mr ? strdup(mr) : NULL;
      }
      else
      {
         blocks[i].type = AIMEE_BLK_TEXT;
         const char *txt = cJSON_IsObject(it)
                               ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "text"))
                               : NULL;
         blocks[i].text = strdup(txt ? txt : "");
      }
   }
   out->blocks = blocks;
   out->n_blocks = n;
   return 0;
}

#endif /* AIMEE_TRANSLATION_TOOL_RESULT_IR_H */
