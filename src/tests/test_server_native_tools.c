#include "server/server_native_tools.h"
#include "cli_command_defs.h"
#include "cli_dispatch_defs.h"
#include "server.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t test_cap_lookup(const char *method)
{
   if (!method)
      return CAP_TOOL_EXECUTE;
   if (strcmp(method, "memory.store") == 0 || strcmp(method, "memory.supersede") == 0 ||
       strcmp(method, "memory.hygiene") == 0 || strcmp(method, "memory.user_capture") == 0)
      return CAP_MEMORY_WRITE;
   if (strcmp(method, "memory.delete") == 0)
      return CAP_MEMORY_ADMIN;
   if (strncmp(method, "memory.", 7) == 0)
      return CAP_MEMORY_READ;
   if (strcmp(method, "index.scan") == 0 || strcmp(method, "index.verify") == 0)
      return CAP_INDEX_ADMIN;
   if (strncmp(method, "index.", 6) == 0)
      return CAP_INDEX_READ;
   if (strcmp(method, "rules.delete") == 0)
      return CAP_RULES_ADMIN;
   if (strncmp(method, "rules.", 6) == 0)
      return CAP_RULES_READ;
   if (strncmp(method, "notes.", 6) == 0)
      return CAP_SESSION_READ;
   if (strcmp(method, "custom.read") == 0)
      return CAP_SESSION_READ;
   return CAP_TOOL_EXECUTE;
}

static const cJSON *find_cmd(const cJSON *commands, const char *group, const char *verb)
{
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, commands)
   {
      const cJSON *g = cJSON_GetObjectItemCaseSensitive(item, "group");
      const cJSON *v = cJSON_GetObjectItemCaseSensitive(item, "verb");
      if (cJSON_IsString(g) && cJSON_IsString(v) && strcmp(g->valuestring, group) == 0 &&
          strcmp(v->valuestring, verb) == 0)
         return item;
   }
   return NULL;
}

int main(void)
{
   cJSON *cli_cmds = cli_command_defs_to_json();
   cJSON *cli_disp = cli_dispatch_defs_to_json();
   assert(cli_cmds && cli_disp);

   /* 1. Default projection against the real compiled CLI tables. */
   int status = 0;
   cJSON *req = cJSON_Parse("{\"groups\":[\"memory\",\"index\"]}");
   cJSON *out = server_native_tools_project(cli_cmds, cli_disp, NULL, req, 7, test_cap_lookup,
                                            &status);
   assert(out && status == 200);
   assert(cJSON_GetObjectItemCaseSensitive(out, "schema")->valueint == 1);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(out, "surface")->valuestring, "cli") == 0);
   assert(cJSON_GetObjectItemCaseSensitive(out, "generation")->valueint == 7);
   assert(cJSON_GetObjectItemCaseSensitive(out, "budget_tokens")->valueint ==
          AIMEE_NATIVE_TOOLS_DEFAULT_TOKENS);
   assert(cJSON_GetObjectItemCaseSensitive(out, "token_estimate")->valueint <=
          AIMEE_NATIVE_TOOLS_DEFAULT_TOKENS);

   const char *digest_g7 = cJSON_GetObjectItemCaseSensitive(out, "digest")->valuestring;
   assert(digest_g7 && strncmp(digest_g7, "sha256:", 7) == 0 && strlen(digest_g7) == 71);
   char saved_digest[80];
   snprintf(saved_digest, sizeof(saved_digest), "%s", digest_g7);

   const cJSON *cmds = cJSON_GetObjectItemCaseSensitive(out, "commands");
   assert(cJSON_IsArray(cmds) && cJSON_GetArraySize(cmds) > 0);

   const cJSON *mem_search = find_cmd(cmds, "memory", "search");
   assert(mem_search);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(mem_search, "cmd")->valuestring,
                 "aimee memory search") == 0);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(mem_search, "execution")->valuestring,
                 "runtime_read") == 0);
   assert(cJSON_GetObjectItemCaseSensitive(mem_search, "inputSchema") == NULL);

   const cJSON *mem_store = find_cmd(cmds, "memory", "store");
   assert(mem_store);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(mem_store, "execution")->valuestring,
                 "passthrough") == 0);

   const cJSON *idx_ast = find_cmd(cmds, "index", "ast-grep");
   if (idx_ast)
      assert(strcmp(cJSON_GetObjectItemCaseSensitive(idx_ast, "execution")->valuestring,
                    "passthrough") == 0);
   cJSON_Delete(out);

   /* 2. Bumping generation changes the SHA-256 digest deterministically. */
   out = server_native_tools_project(cli_cmds, cli_disp, NULL, req, 8, test_cap_lookup, &status);
   assert(out && status == 200);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(out, "digest")->valuestring, saved_digest) != 0);
   cJSON_Delete(out);
   cJSON_Delete(req);

   /* 3. include_passthrough=false exports only runtime_read CLI commands. */
   req = cJSON_Parse("{\"groups\":[\"memory\",\"index\"],\"include_passthrough\":false}");
   out = server_native_tools_project(cli_cmds, cli_disp, NULL, req, 7, test_cap_lookup, &status);
   assert(out && status == 200);
   cmds = cJSON_GetObjectItemCaseSensitive(out, "commands");
   assert(cJSON_GetArraySize(cmds) > 0);
   const cJSON *it = NULL;
   cJSON_ArrayForEach(it, cmds)
   {
      assert(strcmp(cJSON_GetObjectItemCaseSensitive(it, "execution")->valuestring,
                    "runtime_read") == 0);
   }
   assert(find_cmd(cmds, "memory", "store") == NULL);
   assert(find_cmd(cmds, "memory", "search") != NULL);
   cJSON_Delete(out);
   cJSON_Delete(req);

   /* 4. Tight limit_tokens truncates cleanly within budget. */
   req = cJSON_Parse("{\"groups\":[\"memory\",\"index\"],\"limit_tokens\":128}");
   out = server_native_tools_project(cli_cmds, cli_disp, NULL, req, 7, test_cap_lookup, &status);
   assert(out && status == 200);
   assert(cJSON_GetObjectItemCaseSensitive(out, "token_estimate")->valueint <= 128);
   assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(out, "truncated")));
   cJSON_Delete(out);
   cJSON_Delete(req);

   /* 5. Invalid requests fail closed with 400. */
   assert(server_native_tools_project(cli_cmds, cli_disp, NULL, NULL, 1, test_cap_lookup,
                                      &status) == NULL &&
          status == 400);
   req = cJSON_Parse("{\"limit_tokens\":2049}");
   assert(server_native_tools_project(cli_cmds, cli_disp, NULL, req, 1, test_cap_lookup, &status) ==
              NULL &&
          status == 400);
   cJSON_Delete(req);
   req = cJSON_Parse("{\"tier\":\"admin\"}");
   assert(server_native_tools_project(cli_cmds, cli_disp, NULL, req, 1, test_cap_lookup, &status) ==
              NULL &&
          status == 400);
   cJSON_Delete(req);

   /* 6. Dynamic registry commands merge cleanly; conflicts fail closed with 502. */
   cJSON *reg = cJSON_Parse("[{\"group\":\"custom\",\"verb\":\"read\",\"summary\":\"Read custom\"}]");
   req = cJSON_Parse("{\"groups\":[\"custom\"]}");
   out = server_native_tools_project(cli_cmds, cli_disp, reg, req, 9, test_cap_lookup, &status);
   assert(out && status == 200);
   cmds = cJSON_GetObjectItemCaseSensitive(out, "commands");
   assert(cJSON_GetArraySize(cmds) == 1);
   const cJSON *c0 = find_cmd(cmds, "custom", "read");
   assert(c0 && strcmp(cJSON_GetObjectItemCaseSensitive(c0, "execution")->valuestring,
                       "runtime_read") == 0);
   cJSON_Delete(out);
   cJSON_Delete(reg);
   cJSON_Delete(req);

   /* Conflicting duplicate (group, verb) with different method must fail closed. */
   cJSON *bad_disp =
       cJSON_Parse("[{\"cmd\":\"memory\",\"sub\":\"search\",\"method\":\"memory.search\"},"
                   "{\"cmd\":\"memory\",\"sub\":\"search\",\"method\":\"memory.store\"}]");
   req = cJSON_Parse("{\"limit_tokens\":16}");
   assert(server_native_tools_project(cli_cmds, bad_disp, NULL, req, 1, test_cap_lookup, &status) ==
              NULL &&
          status == 502);
   cJSON_Delete(bad_disp);
   cJSON_Delete(req);

   cJSON_Delete(cli_cmds);
   cJSON_Delete(cli_disp);
   printf("native CLI tools projection: hybrid split, 16k budget, digest, and fail-closed checks pass\n");
   return 0;
}
