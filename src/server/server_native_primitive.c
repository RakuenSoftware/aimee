#include "server_native_primitive.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t fnv1a64_update(uint64_t h, const char *s)
{
   for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
   {
      h ^= (uint64_t)*p;
      h *= 1099511628211ULL;
   }
   h ^= 0xffULL;
   h *= 1099511628211ULL;
   return h;
}

static int is_uuid_string(const char *s)
{
   if (!s || strlen(s) != 36)
      return 0;
   for (int i = 0; i < 36; ++i)
   {
      if (i == 8 || i == 13 || i == 18 || i == 23)
      {
         if (s[i] != '-')
            return 0;
      }
      else if (!isxdigit((unsigned char)s[i]))
      {
         return 0;
      }
   }
   return 1;
}

static void derive_uuid(const char *a, const char *b, char out[37])
{
   uint64_t hi = fnv1a64_update(fnv1a64_update(14695981039346656037ULL, a), b);
   uint64_t lo = fnv1a64_update(fnv1a64_update(14695981039346656037ULL, b), a);
   hi = (hi & 0xffffffffffff0fffULL) | 0x0000000000004000ULL;
   lo = (lo & 0x3fffffffffffffffULL) | 0x8000000000000000ULL;
   snprintf(out, 37, "%08x-%04x-%04x-%04x-%04x%08x", (unsigned)(hi >> 32),
            (unsigned)((hi >> 16) & 0xffffU), (unsigned)(hi & 0xffffU),
            (unsigned)((lo >> 48) & 0xffffU), (unsigned)((lo >> 32) & 0xffffU),
            (unsigned)(lo & 0xffffffffU));
}

/* Normalize a native typed-fact recall row (`native_source` + `text`) into the
 * standard primitive row shape (`version` + `content`) matching the strict
 * Radiance / native-memory contract:
 *   version.schema_version = 1
 *   version.owner_id       = UUID string
 *   version.record_id      = ^[1-9][0-9]*$
 *   version.record_revision= ^[1-9][0-9]*$ */
static cJSON *normalize_native_typed_row(const cJSON *row)
{
   const cJSON *ns = cJSON_GetObjectItemCaseSensitive(row, "native_source");
   const cJSON *text = cJSON_GetObjectItemCaseSensitive(row, "text");
   if (!cJSON_IsObject(ns) || !cJSON_IsString(text) || !text->valuestring || !text->valuestring[0])
      return NULL;
   const cJSON *entity = cJSON_GetObjectItemCaseSensitive(ns, "entity");
   const cJSON *field = cJSON_GetObjectItemCaseSensitive(ns, "field");
   const cJSON *selector = cJSON_GetObjectItemCaseSensitive(ns, "selector");
   const cJSON *ver = cJSON_GetObjectItemCaseSensitive(ns, "version");
   if (!cJSON_IsString(entity) || !entity->valuestring || !entity->valuestring[0] ||
       !cJSON_IsString(field) || !field->valuestring || !field->valuestring[0] ||
       !cJSON_IsObject(ver))
      return NULL;
   const cJSON *commit = cJSON_GetObjectItemCaseSensitive(ver, "commit");
   const cJSON *op = cJSON_GetObjectItemCaseSensitive(ver, "operation");
   const cJSON *belief = cJSON_GetObjectItemCaseSensitive(ver, "belief");
   if (!cJSON_IsString(commit) || !commit->valuestring || !commit->valuestring[0] ||
       !cJSON_IsNumber(op) || !cJSON_IsNumber(belief))
      return NULL;

   char owner_uuid[37];
   if (is_uuid_string(entity->valuestring))
      snprintf(owner_uuid, sizeof(owner_uuid), "%s", entity->valuestring);
   else
      derive_uuid(entity->valuestring, field->valuestring, owner_uuid);

   const char *sel =
       (cJSON_IsString(selector) && selector->valuestring) ? selector->valuestring : "";
   /* Mask to 53-bit positive integers so record_id/record_revision fit cleanly in
    * signed i64, unsigned u64, and IEEE-754 double (JSON id) without overflow. */
   uint64_t rid =
       fnv1a64_update(fnv1a64_update(fnv1a64_update(14695981039346656037ULL, field->valuestring),
                                     entity->valuestring),
                      sel);
   rid = (rid & 0x1fffffffffffffULL) | 1ULL;
   char rec_id[32];
   snprintf(rec_id, sizeof(rec_id), "%llu", (unsigned long long)rid);

   char rev_src[160];
   snprintf(rev_src, sizeof(rev_src), "%s/%lld@%lld", commit->valuestring,
            (long long)op->valuedouble, (long long)belief->valuedouble);
   uint64_t rev_num =
       (fnv1a64_update(14695981039346656037ULL, rev_src) & 0x1fffffffffffffULL) | 1ULL;
   char rev_id[32];
   snprintf(rev_id, sizeof(rev_id), "%llu", (unsigned long long)rev_num);

   const cJSON *jkind = cJSON_GetObjectItemCaseSensitive(row, "kind");
   const char *kind = (cJSON_IsString(jkind) && jkind->valuestring && jkind->valuestring[0])
                          ? jkind->valuestring
                          : "fact";
   char key_buf[64];
   snprintf(key_buf, sizeof(key_buf), "typed_fact:%s", rec_id);

   /* Emit a compact, schema-identical L3 record object (no source_bundle / native_source
    * proof bloat) so Radiance validates and caches typed facts identically to L3 rows. */
   cJSON *copy = cJSON_CreateObject();
   if (!copy)
      return NULL;
   cJSON *version = cJSON_AddObjectToObject(copy, "version");
   if (!version || !cJSON_AddNumberToObject(copy, "id", (double)rid) ||
       !cJSON_AddStringToObject(copy, "tier", "L3") ||
       !cJSON_AddStringToObject(copy, "kind", kind) ||
       !cJSON_AddStringToObject(copy, "key", key_buf) ||
       !cJSON_AddStringToObject(copy, "content", text->valuestring) ||
       !cJSON_AddNumberToObject(version, "schema_version", 1) ||
       !cJSON_AddStringToObject(version, "owner_id", owner_uuid) ||
       !cJSON_AddStringToObject(version, "record_id", rec_id) ||
       !cJSON_AddStringToObject(version, "record_revision", rev_id))
   {
      cJSON_Delete(copy);
      return NULL;
   }
   return copy;
}

static int append_validated_row(cJSON *rows, const cJSON *row)
{
   if (!cJSON_IsObject(row))
      return -1;
   cJSON *normalized = NULL;
   const cJSON *src = row;
   const cJSON *version = cJSON_GetObjectItemCaseSensitive(row, "version");
   const cJSON *content = cJSON_GetObjectItemCaseSensitive(row, "content");
   if (!cJSON_IsObject(version) || !cJSON_IsString(content))
   {
      normalized = normalize_native_typed_row(row);
      if (!normalized)
         return -1;
      src = normalized;
      version = cJSON_GetObjectItemCaseSensitive(src, "version");
      content = cJSON_GetObjectItemCaseSensitive(src, "content");
   }
   const cJSON *owner = cJSON_GetObjectItemCaseSensitive(version, "owner_id");
   const cJSON *record = cJSON_GetObjectItemCaseSensitive(version, "record_id");
   const cJSON *existing = NULL;
   cJSON_ArrayForEach(existing, rows)
   {
      const cJSON *prior = cJSON_GetObjectItemCaseSensitive(existing, "version");
      if (cJSON_Compare(owner, cJSON_GetObjectItemCaseSensitive(prior, "owner_id"), 1) &&
          cJSON_Compare(record, cJSON_GetObjectItemCaseSensitive(prior, "record_id"), 1))
      {
         int conflict =
             !cJSON_Compare(version, prior, 1) ||
             !cJSON_Compare(content, cJSON_GetObjectItemCaseSensitive(existing, "content"), 1);
         cJSON_Delete(normalized);
         return conflict ? -1 : 0; /* exact duplicate or conflict */
      }
   }
   cJSON *copy = normalized ? normalized : cJSON_Duplicate(row, 1);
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
