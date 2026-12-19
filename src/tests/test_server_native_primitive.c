#include "server/server_native_primitive.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static cJSON *view(void)
{
   return cJSON_Parse("{\"identity\":[],\"preferences\":[],\"active_context\":[],"
                      "\"open_commitments\":[]}");
}

static void add(cJSON *recall, const char *group, const char *owner, const char *id,
                const char *revision, const char *text)
{
   cJSON *row = cJSON_CreateObject();
   cJSON *version = cJSON_AddObjectToObject(row, "version");
   cJSON_AddNumberToObject(version, "schema_version", 1);
   cJSON_AddStringToObject(version, "owner_id", owner);
   cJSON_AddStringToObject(version, "record_id", id);
   cJSON_AddStringToObject(version, "record_revision", revision);
   cJSON_AddStringToObject(row, "content", text);
   assert(cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(recall, group), row));
}

int main(void)
{
   cJSON *recall = view();
   cJSON *rows = server_native_primitive_rows(recall);
   assert(rows && cJSON_GetArraySize(rows) == 0);
   cJSON_Delete(rows);
   add(recall, "identity", "owner", "9007199254740993", "1", "first");
   add(recall, "active_context", "owner", "9007199254740993", "1", "first");
   add(recall, "preferences", "other-owner", "9007199254740993", "1", "second");
   cJSON *unchanged = cJSON_Duplicate(recall, 1);
   rows = server_native_primitive_rows(recall);
   assert(rows && cJSON_GetArraySize(rows) == 2);
   assert(cJSON_Compare(recall, unchanged, 1));
   assert(
       strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(rows, 0), "content")->valuestring,
              "first") == 0);
   cJSON_Delete(unchanged);
   cJSON_Delete(rows);
   add(recall, "open_commitments", "owner", "9007199254740993", "2", "first");
   assert(server_native_primitive_rows(recall) == NULL);
   cJSON_DeleteItemFromArray(cJSON_GetObjectItemCaseSensitive(recall, "open_commitments"), 0);
   add(recall, "open_commitments", "owner", "9007199254740993", "1", "changed");
   assert(server_native_primitive_rows(recall) == NULL);
   cJSON_Delete(recall);

   recall = view();
   for (int i = 0; i < 40; ++i)
   {
      char id[16];
      snprintf(id, sizeof(id), "%d", i);
      add(recall, "identity", "owner", id, "1", "source");
   }
   rows = server_native_primitive_rows(recall);
   assert(rows && cJSON_GetArraySize(rows) == 32);
   const cJSON *version = cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(rows, 31), "version");
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(version, "record_id")->valuestring, "31") == 0);
   cJSON_Delete(rows);
   /* The omitted tail still participates in conflict validation. */
   add(recall, "active_context", "owner", "39", "2", "source");
   assert(server_native_primitive_rows(recall) == NULL);
   cJSON_Delete(recall);

   recall = view();
   cJSON_DeleteItemFromObjectCaseSensitive(recall, "preferences");
   assert(server_native_primitive_rows(recall) == NULL);
   cJSON_Delete(recall);
   recall = view();
   cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(recall, "identity"), cJSON_CreateObject());
   assert(server_native_primitive_rows(recall) == NULL);
   cJSON_Delete(recall);
   assert(server_native_primitive_rows(NULL) == NULL);

   /* Envelope extraction: recall, flat records, flat facts, and merge. */
   cJSON *env_recall = cJSON_CreateObject();
   cJSON *r1 = view();
   add(r1, "identity", "owner-a", "1", "1", "user fact");
   cJSON_AddItemToObject(env_recall, "recall", r1);
   cJSON *p_rows = server_native_primitive_rows_from_envelope(env_recall);
   assert(p_rows && cJSON_GetArraySize(p_rows) == 1);
   cJSON_Delete(env_recall);

   cJSON *env_kb = cJSON_Parse("{\"facts\":["
                               "{\"id\":1,\"content\":\"user "
                               "fact\",\"version\":{\"schema_version\":1,\"owner_id\":\"owner-a\","
                               "\"record_id\":\"1\",\"record_revision\":\"1\"}},"
                               "{\"id\":2,\"content\":\"kb "
                               "fact\",\"version\":{\"schema_version\":1,\"owner_id\":\"owner-b\","
                               "\"record_id\":\"2\",\"record_revision\":\"4\"}}"
                               "]}");
   cJSON *k_rows = server_native_primitive_rows_from_envelope(env_kb);
   assert(k_rows && cJSON_GetArraySize(k_rows) == 2);
   cJSON_Delete(env_kb);

   cJSON *merged = server_native_primitive_merge_rows(p_rows, k_rows);
   assert(merged && cJSON_GetArraySize(merged) == 2);
   cJSON_Delete(merged);

   /* Graceful degrade when secondary (peer/KB) is NULL. */
   merged = server_native_primitive_merge_rows(p_rows, NULL);
   assert(merged && cJSON_GetArraySize(merged) == 1);
   cJSON_Delete(merged);

   /* Conflict between primary and secondary must fail closed. */
   cJSON *conflict =
       cJSON_Parse("[{\"id\":1,\"content\":\"tampered\",\"version\":{\"schema_version\":1,\"owner_"
                   "id\":\"owner-a\",\"record_id\":\"1\",\"record_revision\":\"1\"}}]");
   assert(server_native_primitive_merge_rows(p_rows, conflict) == NULL);
   cJSON_Delete(conflict);
   cJSON_Delete(p_rows);
   cJSON_Delete(k_rows);

   /* Native typed-fact rows (`native_source` + `text`) normalize with version pinning,
    * deduplicate exact repeats, and fail closed on conflicting revisions/content. */
   {
      cJSON *tr = view();
      add(tr, "preferences", "owner", "1", "1", "ordinary L3 memory");
      cJSON *tf =
          cJSON_Parse("{\"native_source\":{\"entity\":\"00000000-0000-0000-0000-000000000001\","
                      "\"field\":\"memory/fact\",\"selector\":\"\","
                      "\"version\":{\"commit\":\"00000000-0000-0000-0000-0000000000aa\","
                      "\"operation\":1,\"belief\":42}},"
                      "\"kind\":\"fact\",\"text\":\"Source-bound Model interpretation: Virant "
                      "works_for RakuenSoftware.\"}");
      assert(tf);
      cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(tr, "active_context"), tf);
      /* Exact duplicate in another section deduplicates cleanly. */
      cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(tr, "identity"),
                           cJSON_Duplicate(tf, 1));
      cJSON *out = server_native_primitive_rows(tr);
      assert(out && cJSON_GetArraySize(out) == 2);
      const cJSON *r0 = cJSON_GetArrayItem(out, 0);
      const cJSON *v0 = cJSON_GetObjectItemCaseSensitive(r0, "version");
      const char *oid = cJSON_GetObjectItemCaseSensitive(v0, "owner_id")->valuestring;
      const char *rid = cJSON_GetObjectItemCaseSensitive(v0, "record_id")->valuestring;
      const char *rev = cJSON_GetObjectItemCaseSensitive(v0, "record_revision")->valuestring;
      assert(strcmp(oid, "00000000-0000-0000-0000-000000000001") == 0);
      assert(strcmp(rid, "memory/fact") == 0);
      assert(strcmp(rev, "00000000-0000-0000-0000-0000000000aa/1@42") == 0);
      assert(cJSON_GetObjectItemCaseSensitive(r0, "native_source") == NULL);
      assert(strstr(cJSON_GetObjectItemCaseSensitive(r0, "content")->valuestring,
                    "Virant works_for RakuenSoftware") != NULL);
      cJSON_Delete(out);

      /* Distinct selector on the same entity/field produces a distinct record_id. */
      cJSON *tf_sel =
          cJSON_Parse("{\"native_source\":{\"entity\":\"00000000-0000-0000-0000-000000000001\","
                      "\"field\":\"memory/fact\",\"selector\":\"fact-2\","
                      "\"version\":{\"commit\":\"00000000-0000-0000-0000-0000000000aa\","
                      "\"operation\":1,\"belief\":42}},"
                      "\"kind\":\"fact\",\"text\":\"Second fact on same entity.\"}");
      cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(tr, "active_context"), tf_sel);
      cJSON *out_sel = server_native_primitive_rows(tr);
      assert(out_sel && cJSON_GetArraySize(out_sel) == 3);
      const cJSON *v2 = cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(out_sel, 2), "version");
      assert(strcmp(cJSON_GetObjectItemCaseSensitive(v2, "record_id")->valuestring,
                    "memory/fact:fact-2") == 0);
      cJSON_Delete(out_sel);

      /* Conflicting revision for the same entity must fail closed. */
      cJSON *tf_conflict =
          cJSON_Parse("{\"native_source\":{\"entity\":\"00000000-0000-0000-0000-000000000001\","
                      "\"field\":\"memory/fact\",\"selector\":\"\","
                      "\"version\":{\"commit\":\"00000000-0000-0000-0000-0000000000bb\","
                      "\"operation\":2,\"belief\":43}},"
                      "\"kind\":\"fact\",\"text\":\"Changed\"}");
      cJSON_AddItemToArray(cJSON_GetObjectItemCaseSensitive(tr, "open_commitments"), tf_conflict);
      assert(server_native_primitive_rows(tr) == NULL);
      cJSON_Delete(tr);
   }

   /* Prioritized persona + role instruction budgeting (first up to 4k tokens). */
   {
      int used = -1;
      assert(server_native_primitive_budget_instructions(NULL, NULL, 1024, &used) == NULL);
      assert(used == 0);

      char *combined =
          server_native_primitive_budget_instructions("PERSONA-ENG", "ROLE-CODE", 8192, &used);
      assert(combined && strcmp(combined, "PERSONA-ENG\n\nROLE-CODE") == 0);
      assert(used > 0 && used <= 8);
      free(combined);

      /* Cap at min(limit_tokens, 4096) tokens (4 bytes/tok). */
      size_t huge_len = 24000;
      char *huge = malloc(huge_len + 1);
      assert(huge);
      memset(huge, 'A', huge_len);
      huge[huge_len] = '\0';
      char *capped = server_native_primitive_budget_instructions(huge, "ROLE-TAIL", 8192, &used);
      assert(capped);
      assert(strlen(capped) == AIMEE_NATIVE_INSTRUCTIONS_MAX_TOKENS * 4u);
      assert(used == AIMEE_NATIVE_INSTRUCTIONS_MAX_TOKENS);
      free(capped);

      /* Smaller limit_tokens caps instructions to limit_tokens. */
      char *small = server_native_primitive_budget_instructions(huge, NULL, 256, &used);
      assert(small);
      assert(strlen(small) == 256u * 4u);
      assert(used == 256);
      free(small);
      free(huge);
   }

   /* Project-scoped filtering excludes cross-project records while keeping
    * matching project records and untagged general user memories. */
   {
      cJSON *rows =
          cJSON_Parse("["
                      "{\"content\":\"[wol] Wolf takes priority over ComfyUI on "
                      "5080\",\"version\":{\"schema_version\":1,\"owner_id\":\"00000000-0000-0000-"
                      "0000-000000000001\",\"record_id\":\"1\",\"record_revision\":\"1\"}},"
                      "{\"content\":\"[earthbound] Equip table at "
                      "$D5:7B68\",\"version\":{\"schema_version\":1,\"owner_id\":\"00000000-0000-"
                      "0000-0000-000000000001\",\"record_id\":\"2\",\"record_revision\":\"1\"}},"
                      "{\"content\":\"Prefer concise "
                      "answers\",\"version\":{\"schema_version\":1,\"owner_id\":\"00000000-0000-"
                      "0000-0000-000000000001\",\"record_id\":\"3\",\"record_revision\":\"1\"}},"
                      "{\"content\":\"Scoped to "
                      "aimee\",\"scope\":{\"project\":\"aimee\"},\"version\":{\"schema_version\":1,"
                      "\"owner_id\":\"00000000-0000-0000-0000-000000000001\",\"record_id\":\"4\","
                      "\"record_revision\":\"1\"}}"
                      "]");
      assert(rows);
      server_native_primitive_filter_project(rows, NULL);
      assert(cJSON_GetArraySize(rows) == 4);
      server_native_primitive_filter_project(rows, "earthbound");
      assert(cJSON_GetArraySize(rows) == 2);
      assert(strstr(cJSON_GetStringValue(
                        cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(rows, 0), "content")),
                    "earthbound") != NULL);
      assert(strstr(cJSON_GetStringValue(
                        cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(rows, 1), "content")),
                    "Prefer concise") != NULL);
      cJSON_Delete(rows);
   }

   /* Ephemeral harness/verdict payloads are stripped even when project is NULL,
    * and untagged `turn:*` episodes are isolated when project is set. */
   {
      cJSON *env = cJSON_Parse(
          "{\"recall\":{"
          "\"identity\":[{\"content\":\"Prefer concise answers\",\"key\":\"pref:style\"}],"
          "\"active_context\":["
          "{\"content\":\"<task-notification><task-id>abc</task-id></task-notification>\","
          "\"key\":\"turn:session:111\"},"
          "{\"content\":\"{\\\"verdict\\\":\\\"continue\\\",\\\"reason\\\":\\\"PR #56 open\\\","
          "\\\"next_step\\\":\\\"Fix routes\\\"}\",\"key\":\"turn:chat:222\"},"
          "{\"content\":\"Untagged smoothllm PR #56 turn\",\"key\":\"turn:session:333\"},"
          "{\"content\":\"User: Inspect PR #56\\nAssistant: Checking smoothllm\","
          "\"version\":{\"record_id\":\"1025406\"}},"
          "{\"content\":\"Untagged episode with numeric id\",\"kind\":\"episode\","
          "\"version\":{\"record_id\":\"1025407\"}},"
          "{\"content\":\"Continue\\n<untrusted_objective>Clone Xenosaga</untrusted_objective>\","
          "\"version\":{\"record_id\":\"1025408\"}},"
          "{\"content\":\"<background-result kind=\\\"subagent\\\">PR #56</background-result>\","
          "\"version\":{\"record_id\":\"1025409\"}},"
          "{\"content\":\"[wol-wildside] Field 13 band tile\",\"key\":\"turn:session:444\"},"
          "{\"content\":\"[wol-saga] Xenosaga ep1 note\",\"key\":\"turn:session:555\"}"
          "]}}");
      assert(env);
      server_native_primitive_filter_recall_envelope(env, "wol-wildside");
      const cJSON *recall = cJSON_GetObjectItemCaseSensitive(env, "recall");
      const cJSON *id = cJSON_GetObjectItemCaseSensitive(recall, "identity");
      const cJSON *ac = cJSON_GetObjectItemCaseSensitive(recall, "active_context");
      assert(cJSON_GetArraySize(id) == 1);
      assert(cJSON_GetArraySize(ac) == 1);
      assert(strstr(cJSON_GetStringValue(
                        cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ac, 0), "content")),
                    "[wol-wildside]") != NULL);
      cJSON_Delete(env);

      /* Even without a project, ephemeral harness/verdict rows are dropped. */
      cJSON *unscoped = cJSON_Parse(
          "[{\"content\":\"<task-notification>x</task-notification>\",\"key\":\"turn:session:1\"},"
          "{\"content\":\"{\\\"verdict\\\":\\\"continue\\\",\\\"reason\\\":\\\"x\\\"}\","
          "\"key\":\"turn:chat:2\"},"
          "{\"content\":\"Prefer concise answers\",\"key\":\"pref:style\"}]");
      assert(unscoped);
      server_native_primitive_filter_project(unscoped, NULL);
      assert(cJSON_GetArraySize(unscoped) == 1);
      cJSON_Delete(unscoped);
   }

   puts("native primitive projection: overlap, exact IDs, conflicts, cap, envelope, merge, "
        "instructions budget, project filtering and malformed views pass");
   return 0;
}
