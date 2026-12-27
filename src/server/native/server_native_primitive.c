#include "../server_native_primitive.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* Normalize a native typed-fact recall row (`native_source` + `text`) into a
 * compact primitive row (`version` + `content`) using the real native identity
 * (`entity` UUID, `field[:selector]`, `<commit>/<operation>@<belief>`) with no
 * synthetic hashed IDs and no proof-bundle bloat. */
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
   if (!cJSON_IsString(entity) || !is_uuid_string(entity->valuestring) || !cJSON_IsString(field) ||
       !field->valuestring || !field->valuestring[0] || !cJSON_IsObject(ver))
      return NULL;
   const cJSON *commit = cJSON_GetObjectItemCaseSensitive(ver, "commit");
   const cJSON *op = cJSON_GetObjectItemCaseSensitive(ver, "operation");
   const cJSON *belief = cJSON_GetObjectItemCaseSensitive(ver, "belief");
   if (!cJSON_IsString(commit) || !commit->valuestring || !commit->valuestring[0] ||
       !cJSON_IsNumber(op) || !cJSON_IsNumber(belief))
      return NULL;

   char owner_uuid[37];
   for (int i = 0; i < 36; ++i)
      owner_uuid[i] = (char)tolower((unsigned char)entity->valuestring[i]);
   owner_uuid[36] = '\0';

   const char *sel =
       (cJSON_IsString(selector) && selector->valuestring) ? selector->valuestring : "";
   char rec_id[256];
   int rec_n = sel[0] ? snprintf(rec_id, sizeof(rec_id), "%s:%s", field->valuestring, sel)
                      : snprintf(rec_id, sizeof(rec_id), "%s", field->valuestring);
   if (rec_n <= 0 || (size_t)rec_n >= sizeof(rec_id))
      return NULL;

   char rev_id[160];
   int rev_n = snprintf(rev_id, sizeof(rev_id), "%s/%lld@%lld", commit->valuestring,
                        (long long)op->valuedouble, (long long)belief->valuedouble);
   if (rev_n <= 0 || (size_t)rev_n >= sizeof(rev_id))
      return NULL;

   cJSON *copy = cJSON_CreateObject();
   if (!copy)
      return NULL;
   cJSON *version = cJSON_AddObjectToObject(copy, "version");
   if (!version || !cJSON_AddStringToObject(copy, "content", text->valuestring) ||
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

static int ascii_strcasecmp(const char *a, const char *b)
{
   if (!a || !b)
      return a == b ? 0 : (a ? 1 : -1);
   while (*a && *b)
   {
      int ca = tolower((unsigned char)*a++);
      int cb = tolower((unsigned char)*b++);
      if (ca != cb)
         return ca - cb;
   }
   return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static int is_generic_bracket_tag(const char *tag)
{
   static const char *const kGeneric[] = {"note", "rule",    "policy",  "todo",     "info",
                                          "warn", "warning", "error",   "prefetch", "memory",
                                          "user", "global",  "general", "shared",   "all"};
   for (size_t i = 0; i < sizeof(kGeneric) / sizeof(kGeneric[0]); ++i)
      if (ascii_strcasecmp(tag, kGeneric[i]) == 0)
         return 1;
   return 0;
}

/* Extract a leading `[tag]` project marker from `text` into `out` (returns 1
 * when a plausible project tag is found, 0 otherwise). */
static int extract_leading_project_tag(const char *text, char *out, size_t cap)
{
   if (!text || !out || cap < 2u)
      return 0;
   while (*text && isspace((unsigned char)*text))
      ++text;
   if (*text != '[')
      return 0;
   ++text;
   size_t n = 0;
   while (text[n] && text[n] != ']')
   {
      unsigned char ch = (unsigned char)text[n];
      if (!(isalnum(ch) || ch == '-' || ch == '_' || ch == '.'))
         return 0;
      if (n + 1u >= cap || n >= 63u)
         return 0;
      out[n] = (char)ch;
      ++n;
   }
   if (n < 2u || text[n] != ']')
      return 0;
   out[n] = '\0';
   if (is_generic_bracket_tag(out))
      return 0;
   return 1;
}

static const char *row_text_value(const cJSON *row)
{
   const cJSON *content = cJSON_GetObjectItemCaseSensitive(row, "content");
   if (cJSON_IsString(content) && content->valuestring && content->valuestring[0])
      return content->valuestring;
   const cJSON *text = cJSON_GetObjectItemCaseSensitive(row, "text");
   if (cJSON_IsString(text) && text->valuestring && text->valuestring[0])
      return text->valuestring;
   return NULL;
}

static int is_turn_episode_id(const char *id)
{
   if (!id || !id[0])
      return 0;
   return strncmp(id, "turn:", 5) == 0 || strstr(id, ":turn:") != NULL;
}

static int row_is_turn_episode(const cJSON *row, const char *text)
{
   const cJSON *kind = cJSON_GetObjectItemCaseSensitive(row, "kind");
   if (cJSON_IsString(kind) && kind->valuestring && strcmp(kind->valuestring, "episode") == 0)
      return 1;
   const cJSON *key = cJSON_GetObjectItemCaseSensitive(row, "key");
   if (cJSON_IsString(key) && is_turn_episode_id(key->valuestring))
      return 1;
   const cJSON *ver = cJSON_GetObjectItemCaseSensitive(row, "version");
   if (cJSON_IsObject(ver))
   {
      const cJSON *rid = cJSON_GetObjectItemCaseSensitive(ver, "record_id");
      if (cJSON_IsString(rid) && is_turn_episode_id(rid->valuestring))
         return 1;
   }
   const cJSON *ns = cJSON_GetObjectItemCaseSensitive(row, "native_source");
   if (cJSON_IsObject(ns))
   {
      const cJSON *sel = cJSON_GetObjectItemCaseSensitive(ns, "selector");
      if (cJSON_IsString(sel) && is_turn_episode_id(sel->valuestring))
         return 1;
   }
   if (text && strncmp(text, "User: ", 6) == 0 && strstr(text, "\nAssistant: ") != NULL)
      return 1;
   return 0;
}

static int row_belongs_to_other_project(const cJSON *row, const char *project)
{
   if (!cJSON_IsObject(row))
      return 0;
   const char *text = row_text_value(row);
   if (server_memory_text_is_ephemeral(text))
      return 1;
   if (!project || !project[0])
      return 0;
   const cJSON *scope = cJSON_GetObjectItemCaseSensitive(row, "scope");
   if (cJSON_IsObject(scope))
   {
      const cJSON *sp = cJSON_GetObjectItemCaseSensitive(scope, "project");
      if (cJSON_IsString(sp) && sp->valuestring && sp->valuestring[0])
         return ascii_strcasecmp(sp->valuestring, project) != 0;
   }
   const cJSON *attrs = cJSON_GetObjectItemCaseSensitive(row, "attributes");
   if (cJSON_IsObject(attrs))
   {
      const cJSON *ap = cJSON_GetObjectItemCaseSensitive(attrs, "project");
      if (cJSON_IsString(ap) && ap->valuestring && ap->valuestring[0])
         return ascii_strcasecmp(ap->valuestring, project) != 0;
   }
   char tag[64];
   const cJSON *key = cJSON_GetObjectItemCaseSensitive(row, "key");
   if (cJSON_IsString(key) && key->valuestring &&
       extract_leading_project_tag(key->valuestring, tag, sizeof(tag)))
      return ascii_strcasecmp(tag, project) != 0;
   if (text && extract_leading_project_tag(text, tag, sizeof(tag)))
      return ascii_strcasecmp(tag, project) != 0;
   if (row_is_turn_episode(row, text))
      return 1;
   return 0;
}

void server_native_primitive_filter_project(cJSON *rows, const char *project)
{
   if (!cJSON_IsArray(rows))
      return;
   for (int i = cJSON_GetArraySize(rows) - 1; i >= 0; --i)
   {
      const cJSON *row = cJSON_GetArrayItem(rows, i);
      if (row_belongs_to_other_project(row, project))
         cJSON_DeleteItemFromArray(rows, i);
   }
}

void server_native_primitive_filter_recall_envelope(cJSON *envelope, const char *project)
{
   if (!cJSON_IsObject(envelope))
      return;
   cJSON *recall = cJSON_GetObjectItemCaseSensitive(envelope, "recall");
   if (cJSON_IsObject(recall))
   {
      static const char *const kGroups[] = {"always_on_rules", "identity",         "preferences",
                                            "active_context",  "open_commitments", "reminders",
                                            "directives"};
      for (size_t i = 0; i < sizeof(kGroups) / sizeof(kGroups[0]); ++i)
      {
         cJSON *group = cJSON_GetObjectItemCaseSensitive(recall, kGroups[i]);
         if (cJSON_IsArray(group))
            server_native_primitive_filter_project(group, project);
      }
   }
   cJSON *records = cJSON_GetObjectItemCaseSensitive(envelope, "records");
   if (cJSON_IsArray(records))
      server_native_primitive_filter_project(records, project);
   cJSON *facts = cJSON_GetObjectItemCaseSensitive(envelope, "facts");
   if (cJSON_IsArray(facts))
      server_native_primitive_filter_project(facts, project);
}
