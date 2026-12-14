#include "server_native_primitive.h"
#include <stdlib.h>
#include <string.h>

static int append_validated_row(cJSON *rows, const cJSON *row)
{
   if (!cJSON_IsObject(row))
      return -1;
   const cJSON *version = cJSON_GetObjectItemCaseSensitive(row, "version");
   const cJSON *content = cJSON_GetObjectItemCaseSensitive(row, "content");
   if (!cJSON_IsObject(version) || !cJSON_IsString(content))
      return -1;
   const cJSON *owner = cJSON_GetObjectItemCaseSensitive(version, "owner_id");
   const cJSON *record = cJSON_GetObjectItemCaseSensitive(version, "record_id");
   const cJSON *existing = NULL;
   cJSON_ArrayForEach(existing, rows)
   {
      const cJSON *prior = cJSON_GetObjectItemCaseSensitive(existing, "version");
      if (cJSON_Compare(owner, cJSON_GetObjectItemCaseSensitive(prior, "owner_id"), 1) &&
          cJSON_Compare(record, cJSON_GetObjectItemCaseSensitive(prior, "record_id"), 1))
      {
         if (!cJSON_Compare(version, prior, 1) ||
             !cJSON_Compare(content, cJSON_GetObjectItemCaseSensitive(existing, "content"), 1))
            return -1;
         return 0; /* exact duplicate */
      }
   }
   cJSON *copy = cJSON_Duplicate(row, 1);
   if (!copy || !cJSON_AddItemToArray(rows, copy))
   {
      cJSON_Delete(copy);
      return -1;
   }
   return 0;
}

static void cap_rows(cJSON *rows)
{
   while (cJSON_GetArraySize(rows) > 32)
      cJSON_DeleteItemFromArray(rows, cJSON_GetArraySize(rows) - 1);
}

cJSON *server_native_primitive_rows(const cJSON *recall)
{
   const char *groups[] = {"identity", "preferences", "active_context", "open_commitments"};
   cJSON *rows = cJSON_CreateArray();
   if (!cJSON_IsObject(recall) || !rows)
      goto invalid;
   for (size_t g = 0; g < sizeof(groups) / sizeof(groups[0]); ++g)
   {
      const cJSON *group = cJSON_GetObjectItemCaseSensitive(recall, groups[g]);
      if (!cJSON_IsArray(group))
         goto invalid;
      const cJSON *row = NULL;
      cJSON_ArrayForEach(row, group)
      {
         if (append_validated_row(rows, row) != 0)
            goto invalid;
      }
   }
   /* Validate the complete authorized view before truncating. Conflicts in a
    * later section must refuse export even when the selected bank is full. */
   cap_rows(rows);
   return rows;

invalid:
   cJSON_Delete(rows);
   return NULL;
}

cJSON *server_native_primitive_rows_from_envelope(const cJSON *envelope)
{
   if (!cJSON_IsObject(envelope))
      return NULL;
   const cJSON *recall = cJSON_GetObjectItemCaseSensitive(envelope, "recall");
   if (cJSON_IsObject(recall))
      return server_native_primitive_rows(recall);
   const cJSON *list = cJSON_GetObjectItemCaseSensitive(envelope, "records");
   if (!cJSON_IsArray(list))
      list = cJSON_GetObjectItemCaseSensitive(envelope, "facts");
   if (!cJSON_IsArray(list))
      return NULL;
   cJSON *rows = cJSON_CreateArray();
   if (!rows)
      return NULL;
   const cJSON *row = NULL;
   cJSON_ArrayForEach(row, list)
   {
      if (append_validated_row(rows, row) != 0)
      {
         cJSON_Delete(rows);
         return NULL;
      }
   }
   cap_rows(rows);
   return rows;
}

cJSON *server_native_primitive_merge_rows(const cJSON *primary_rows, const cJSON *secondary_rows)
{
   if (!cJSON_IsArray(primary_rows))
      return NULL;
   if (secondary_rows && !cJSON_IsArray(secondary_rows))
      return NULL;
   cJSON *merged = cJSON_CreateArray();
   if (!merged)
      return NULL;
   const cJSON *row = NULL;
   cJSON_ArrayForEach(row, primary_rows)
   {
      if (append_validated_row(merged, row) != 0)
      {
         cJSON_Delete(merged);
         return NULL;
      }
   }
   if (secondary_rows)
   {
      cJSON_ArrayForEach(row, secondary_rows)
      {
         if (append_validated_row(merged, row) != 0)
         {
            cJSON_Delete(merged);
            return NULL;
         }
      }
   }
   cap_rows(merged);
   return merged;
}

static size_t trim_utf8_boundary(const char *s, size_t max_bytes)
{
   size_t end = max_bytes;
   while (end > 0 && ((unsigned char)s[end] & 0xC0u) == 0x80u)
      end--;
   return end;
}

char *server_native_primitive_budget_instructions(const char *persona_text, const char *role_text,
                                                  int limit_tokens, int *tokens_used_out)
{
   if (tokens_used_out)
      *tokens_used_out = 0;
   if (limit_tokens <= 0)
      return NULL;
   int has_persona = persona_text && persona_text[0] != '\0';
   int has_role = role_text && role_text[0] != '\0';
   if (!has_persona && !has_role)
      return NULL;

   int max_tokens = limit_tokens < AIMEE_NATIVE_INSTRUCTIONS_MAX_TOKENS
                        ? limit_tokens
                        : AIMEE_NATIVE_INSTRUCTIONS_MAX_TOKENS;
   size_t max_bytes = (size_t)max_tokens * 4u;

   size_t p_len = has_persona ? strlen(persona_text) : 0;
   size_t r_len = has_role ? strlen(role_text) : 0;
   size_t sep_len = (has_persona && has_role) ? 2u : 0u;
   size_t total_len = p_len + sep_len + r_len;

   char *combined = malloc(total_len + 1u);
   if (!combined)
      return NULL;
   size_t pos = 0;
   if (has_persona)
   {
      memcpy(combined + pos, persona_text, p_len);
      pos += p_len;
   }
   if (sep_len)
   {
      combined[pos++] = '\n';
      combined[pos++] = '\n';
   }
   if (has_role)
   {
      memcpy(combined + pos, role_text, r_len);
      pos += r_len;
   }
   combined[pos] = '\0';

   if (pos > max_bytes)
   {
      pos = trim_utf8_boundary(combined, max_bytes);
      combined[pos] = '\0';
   }
   if (pos == 0)
   {
      free(combined);
      return NULL;
   }
   if (tokens_used_out)
   {
      int used = (int)((pos + 3u) / 4u);
      *tokens_used_out = used > max_tokens ? max_tokens : used;
   }
   return combined;
}
