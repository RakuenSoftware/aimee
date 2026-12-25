/* test_tool_validation.c: unit tests for tool call validation and recovery
 *
 * Covers: tool_suggest (nearest-match), tool_validate_ir (unadvertised tool,
 * disabled tool, missing required field, wrong type, malformed JSON,
 * alias normalization, type coercion, valid call, recovery hint).
 */
#include <assert.h>
#include "modules/tools/tool_catalog_data.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../headers/aimee.h"
#include "../headers/agent_exec.h"
#include "../headers/tool_args_coerce.h"
#include <aimee/tools/agent_tools.h>
#include "db1_client/db1.h"
#include "../modules/kb/c/kb_store.h"
#include "../modules/kb/c/kb_store_test_shim.h"
#include "../modules/kb/c/kb_store_internal.h"
#include "../modules/kb/c/db_postgres.h"

/* --- helpers --- */

static void setup_db(void)
{
   kb_store_test_shim_close();
   kb_store_test_shim_open();
}

static void teardown_db(void)
{
   kb_store_test_shim_close();
}

/* Exact catalog definitions supplied by the same tools owner as production.
 * No fixture may rediscover a schema from a mutable registry/name cache. */
static aimee_request_t catalog;
static const aimee_tool_t *admitted_tool(const char *name)
{
   return aimee_ir_find_function(&catalog, NULL, name);
}
static int validate_admitted(const char *name, const char *args, char *err, size_t size)
{
   return tool_validate_ir(admitted_tool(name), args, err, size);
}

/* --- tool_suggest --- */

static void test_suggest_exact_match(void)
{
   const char *s = tool_suggest("bash");
   assert(s != NULL);
   assert(strcmp(s, "bash") == 0);
   printf("  PASS: tool_suggest exact 'bash'\n");
}

static void test_suggest_one_edit(void)
{
   /* 'red_file' differs from 'read_file' by 1 insertion */
   const char *s = tool_suggest("red_file");
   assert(s != NULL);
   assert(strcmp(s, "read_file") == 0);
   printf("  PASS: tool_suggest 'red_file' -> 'read_file'\n");
}

static void test_suggest_two_edits(void)
{
   /* 'read_flie' differs from 'read_file' by 2 substitutions */
   const char *s = tool_suggest("read_flie");
   assert(s != NULL);
   assert(strcmp(s, "read_file") == 0);
   printf("  PASS: tool_suggest 'read_flie' -> 'read_file'\n");
}

static void test_suggest_no_match(void)
{
   /* Completely different string — no close match within threshold */
   const char *s = tool_suggest("xyzabcdefghijklmn");
   assert(s == NULL);
   printf("  PASS: tool_suggest returns NULL for distant name\n");
}

/* --- Admitted IR validation: error cases --- */

static void test_validate_unadvertised_tool(void)
{
   char err[256] = {0};
   int rc = validate_admitted("read_flie", "{\"path\":\"/tmp/x\"}", err, sizeof err);
   assert(rc == -1 && strstr(err, "unavailable"));
   rc = validate_admitted("unhosted:remote", "{}", err, sizeof err);
   assert(rc == -1 && strstr(err, "unavailable"));
   puts("  PASS: unadvertised local/qualified names have no permissive fallback");
}

static void test_validate_disabled_tool(void)
{
   setup_db();
   (void)aimee_pg_exec(kb_store_conn(), "UPDATE tool_registry SET enabled = 0 WHERE name = 'bash'",
                       NULL, 0);
   char err[256] = {0};
   int rc = validate_admitted("bash", "{\"command\":\"ls\"}", err, sizeof(err));
   assert(rc == -1);
   assert(strstr(err, "disabled") != NULL);
   teardown_db();
   printf("  PASS: disabled tool returns -1\n");
}

static void test_validate_missing_required_field(void)
{
   setup_db();
   char err[256] = {0};
   /* read_file requires 'path' */
   int rc = validate_admitted("read_file", "{}", err, sizeof(err));
   assert(rc == -1);
   assert(strstr(err, "path") != NULL);
   teardown_db();
   printf("  PASS: missing required field returns -1\n");
}

static void test_validate_wrong_type(void)
{
   setup_db();
   char err[256] = {0};
   /* 'path' should be string; passing integer should fail */
   int rc = validate_admitted("read_file", "{\"path\":42}", err, sizeof(err));
   assert(rc == -1);
   teardown_db();
   printf("  PASS: wrong field type returns -1\n");
}

static void test_validate_malformed_json(void)
{
   setup_db();
   char err[256] = {0};
   int rc = validate_admitted("read_file", "{not valid json", err, sizeof(err));
   assert(rc == -1);
   teardown_db();
   printf("  PASS: malformed JSON returns -1\n");
}

static void test_validate_write_file_missing_content(void)
{
   setup_db();
   char err[256] = {0};
   /* write_file requires both path and content */
   int rc = validate_admitted("write_file", "{\"path\":\"/tmp/out.txt\"}", err, sizeof(err));
   assert(rc == -1);
   assert(strstr(err, "content") != NULL);
   teardown_db();
   printf("  PASS: write_file missing 'content' returns -1\n");
}

/* --- tool_validate: success cases --- */

static void test_validate_valid_read_file(void)
{
   setup_db();
   char err[256] = {0};
   int rc = validate_admitted("read_file", "{\"path\":\"/tmp/test.txt\"}", err, sizeof(err));
   assert(rc == 0);
   assert(err[0] == '\0');
   teardown_db();
   printf("  PASS: valid read_file call returns 0\n");
}

static void test_validate_valid_write_file(void)
{
   setup_db();
   char err[256] = {0};
   int rc = validate_admitted("write_file", "{\"path\":\"/tmp/out.txt\",\"content\":\"hello\"}",
                              err, sizeof(err));
   assert(rc == 0);
   teardown_db();
   printf("  PASS: valid write_file call returns 0\n");
}

static void test_validate_valid_bash(void)
{
   setup_db();
   char err[256] = {0};
   int rc = validate_admitted("bash", "{\"command\":\"echo hello\"}", err, sizeof(err));
   assert(rc == 0);
   teardown_db();
   printf("  PASS: valid bash call returns 0\n");
}

/* --- alias resolution across the real pipeline ---------------------------
 *
 * Alias resolution occurs before IR validation. It used to happen on a copy the
 * validator discarded, so validation accepted {"filepath": ...} and the tool
 * then received no `path` at all -- validation was more permissive than
 * execution. It now happens once in the canonicalizer, before any gate, and
 * these tests exercise that order rather than the validator alone. */

/* What src/server/agent/posix_agent_runtime.c does per call: canonicalize once, then let
 * every gate judge the bytes that will actually execute. */
static int canonicalize_then_validate(const char *tool, const char *raw, char *err, size_t err_len)
{
   char *canonical = tool_args_canonicalize_json(admitted_tool(tool)->schema, raw);
   int rc = validate_admitted(tool, canonical ? canonical : raw, err, err_len);
   free(canonical);
   return rc;
}

static void test_validate_alias_filepath_normalized(void)
{
   setup_db();
   char err[256] = {0};
   const char *raw = "{\"filepath\":\"/tmp/x\"}";
   int rc = canonicalize_then_validate("read_file", raw, err, sizeof(err));
   assert(rc == 0);

   /* Load-bearing: the alias is resolved in the bytes that go on to execute,
    * not merely inside the validator. */
   char *canonical = tool_args_canonicalize_json(admitted_tool("read_file")->schema, raw);
   assert(canonical != NULL);
   assert(strstr(canonical, "\"path\"") != NULL);
   assert(strstr(canonical, "filepath") == NULL);
   free(canonical);

   teardown_db();
   printf("  PASS: alias 'filepath' resolves to 'path' before the gates\n");
}

static void test_validate_alias_file_normalized(void)
{
   setup_db();
   char err[256] = {0};
   int rc = canonicalize_then_validate("read_file", "{\"file\":\"/tmp/x\"}", err, sizeof(err));
   assert(rc == 0);
   teardown_db();
   printf("  PASS: alias 'file' resolves to 'path' before the gates\n");
}

static void test_validate_alias_cmd_normalized(void)
{
   setup_db();
   char err[256] = {0};
   int rc = canonicalize_then_validate("bash", "{\"cmd\":\"ls\"}", err, sizeof(err));
   assert(rc == 0);
   teardown_db();
   printf("  PASS: alias 'cmd' resolves to 'command' before the gates\n");
}

/* IR validation is pure: it judges, it does not rewrite. If it still
 * normalized internally we would be back to validating one shape and running
 * another, which is the defect the canonicalizer exists to close. */
static void test_validate_does_not_rewrite_arguments(void)
{
   setup_db();
   char err[256] = {0};
   int rc = validate_admitted("read_file", "{\"filepath\":\"/doc/a.txt\"}", err, sizeof(err));
   assert(rc != 0); /* `path` is required and an un-canonicalized call lacks it */
   teardown_db();
   printf("  PASS: admitted IR validation judges without rewriting\n");
}

static void test_ir_catalog_is_schema_authority(void)
{
   setup_db();
   cJSON *schema = cJSON_Parse("{\"type\":\"object\",\"required\":[\"admitted_path\"],"
                               "\"properties\":{\"admitted_path\":{\"type\":\"string\"}},"
                               "\"additionalProperties\":false}");
   assert(schema);
   aimee_tool_t tool = {.name = "read_file", .kind = AIMEE_TOOL_FUNCTION, .schema = schema};
   char err[256];
   assert(!tool_validate_ir(&tool, "{\"admitted_path\":\"file.c\"}", err, sizeof err));
   assert(tool_validate_ir(&tool, "{\"path\":\"stale-kb-contract\"}", err, sizeof err) == -1);
   assert(strstr(err, "admitted_path"));
   assert(tool_validate_ir(&tool, "{\"admitted_path\":4}", err, sizeof err) == -1);
   assert(strstr(err, "string"));
   assert(tool_validate_ir(&tool, "{broken", err, sizeof err) == -1);
   assert(strstr(err, "invalid JSON"));
   assert(tool_validate_ir(&tool, "{\"admitted_path\":\"file.c\",\"extra\":true}", err,
                           sizeof err) == -1);
   /* A later operator disable still refuses execution without importing the
    * registry's independently mutable schema into canonical execution. */
   assert(!aimee_pg_exec(kb_store_conn(),
                         "UPDATE tool_registry SET enabled=0 WHERE name='read_file'", NULL, 0));
   assert(tool_validate_ir(&tool, "{\"admitted_path\":\"file.c\"}", err, sizeof err) == -1);
   assert(strstr(err, "disabled"));
   tool.name = "new-admitted-host-function";
   assert(!tool_validate_ir(&tool, "{\"admitted_path\":\"file.c\"}", err, sizeof err));
   tool.kind = AIMEE_TOOL_HOSTED;
   assert(tool_validate_ir(&tool, "{}", err, sizeof err) == -1);
   tool.kind = AIMEE_TOOL_FUNCTION;
   tool.schema = NULL;
   assert(tool_validate_ir(&tool, "{}", err, sizeof err) == -1);
   assert(tool_validate_ir(NULL, "{}", err, sizeof err) == -1);
   cJSON_Delete(schema);
   teardown_db();
   puts("  PASS: admitted IR schema governs validation; registry disable remains effective");
}

static int owned_metadata(const char *tool, aimee_tool_metadata_t *out)
{
   *out = aimee_tools_catalog_metadata(tool);
   return 0;
}

static void test_owned_tool_policy_metadata(void)
{
   setup_db();
   aimee_tool_metadata_t metadata = {0};
   char effect[32], reason[256];
   assert(tool_policy_metadata("read_file", &metadata, effect, sizeof effect, reason,
                               sizeof reason) == -1);
   assert(!metadata.categories && !effect[0] && reason[0]);
   agent_tools_register_metadata(owned_metadata);
   assert(tool_policy_metadata("read_file", &metadata, effect, sizeof effect, reason,
                               sizeof reason) == 0);
   assert(!strcmp(effect, "read") && !reason[0]);
   assert(metadata.categories == (AIMEE_TOOL_POLICY_READ | AIMEE_TOOL_POLICY_FILESYSTEM));
   int changed = aimee_pg_exec(
       kb_store_conn(),
       "UPDATE tool_registry SET side_effect = 'custom_operator_label' WHERE name = 'read_file'",
       NULL, 0);
   assert(changed == 0);
   assert(tool_policy_metadata("read_file", &metadata, effect, sizeof effect, reason,
                               sizeof reason) == 0);
   assert(!strcmp(effect, "custom_operator_label"));
   assert(metadata.categories == (AIMEE_TOOL_POLICY_READ | AIMEE_TOOL_POLICY_FILESYSTEM));
   changed = aimee_pg_exec(
       kb_store_conn(), "UPDATE tool_registry SET enabled = 0 WHERE name = 'read_file'", NULL, 0);
   assert(changed == 0);
   assert(tool_policy_metadata("read_file", &metadata, effect, sizeof effect, reason,
                               sizeof reason) == -1);
   assert(!metadata.categories && !effect[0] && strstr(reason, "disabled"));
   assert(tool_policy_metadata("not_in_owned_catalog", &metadata, effect, sizeof effect, reason,
                               sizeof reason) == -1);
   teardown_db();
   /* The server's built-in catalog is usable without a KB tool-registry row. */
   assert(tool_policy_metadata("delegate", &metadata, effect, sizeof effect, reason,
                               sizeof reason) == 0);
   assert(metadata.classification == AIMEE_TOOL_CLASS_EXEC && !strcmp(effect, "write"));
   assert(tool_policy_metadata("delegate", &metadata, effect, 1, reason, sizeof reason) == -1);
   assert(!metadata.categories && !effect[0]);
   agent_tools_register_metadata(NULL);
   puts("  PASS: owned metadata works KB-free; optional disables/custom labels remain "
        "authoritative");
}

int main(void)
{
   int loaded = agent_tools_catalog(AIMEE_WIRE_OPENAI_CHAT, &catalog);
   assert(!loaded && catalog.n_tools > 0);
   test_ir_catalog_is_schema_authority();
   test_owned_tool_policy_metadata();
   printf("test_tool_validation\n");

   test_suggest_exact_match();
   test_suggest_one_edit();
   test_suggest_two_edits();
   test_suggest_no_match();

   test_validate_unadvertised_tool();
   test_validate_disabled_tool();
   test_validate_missing_required_field();
   test_validate_wrong_type();
   test_validate_malformed_json();
   test_validate_write_file_missing_content();

   test_validate_valid_read_file();
   test_validate_valid_write_file();
   test_validate_valid_bash();

   test_validate_alias_filepath_normalized();
   test_validate_alias_file_normalized();
   test_validate_alias_cmd_normalized();
   test_validate_does_not_rewrite_arguments();

   aimee_request_free(&catalog);
   printf("All tool_validation tests passed.\n");
   return 0;
}
