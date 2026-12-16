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
   if (strcmp(method, "delegate.status") == 0)
      return CAP_SESSION_READ;
   if (strcmp(method, "delegate.run") == 0)
      return CAP_DELEGATE;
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

   /* 1. Default "{}" request returns the condensed 5-family / 14-verb "agent"
    * profile, strictly inside 512 tokens with usage hints and git as passthrough. */
   int status = 0;
   cJSON *req = cJSON_Parse("{}");
   cJSON *out =
       server_native_tools_project(cli_cmds, cli_disp, NULL, req, 7, test_cap_lookup, &status);
   assert(out && status == 200);
   assert(cJSON_GetObjectItemCaseSensitive(out, "schema")->valueint == 1);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(out, "surface")->valuestring, "cli") == 0);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(out, "profile")->valuestring, "agent") == 0);
   assert(cJSON_GetObjectItemCaseSensitive(out, "generation")->valueint == 7);
   assert(cJSON_GetObjectItemCaseSensitive(out, "budget_tokens")->valueint ==
          AIMEE_NATIVE_TOOLS_AGENT_DEFAULT_TOKENS);
   int agent_tokens = cJSON_GetObjectItemCaseSensitive(out, "token_estimate")->valueint;
   assert(agent_tokens > 0 && agent_tokens <= AIMEE_NATIVE_TOOLS_AGENT_DEFAULT_TOKENS);
   assert(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(out, "truncated")));

   const char *digest_g7 = cJSON_GetObjectItemCaseSensitive(out, "digest")->valuestring;
   assert(digest_g7 && strncmp(digest_g7, "sha256:", 7) == 0 && strlen(digest_g7) == 71);
   char saved_digest[80];
   snprintf(saved_digest, sizeof(saved_digest), "%s", digest_g7);

   const cJSON *cmds = cJSON_GetObjectItemCaseSensitive(out, "commands");
   assert(cJSON_IsArray(cmds) && cJSON_GetArraySize(cmds) == 14);

   const cJSON *idx_span = find_cmd(cmds, "index", "span");
   assert(idx_span);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(idx_span, "cmd")->valuestring,
                 "aimee index span") == 0);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(idx_span, "usage")->valuestring,
                 "<file> [start] [end]") == 0);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(idx_span, "execution")->valuestring,
                 "runtime_read") == 0);
   assert(cJSON_GetObjectItemCaseSensitive(idx_span, "inputSchema") == NULL);

   const cJSON *git_entry = find_cmd(cmds, "git", "");
   assert(git_entry);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(git_entry, "cmd")->valuestring, "aimee git") ==
          0);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(git_entry, "execution")->valuestring,
                 "passthrough") == 0);
   assert(strstr(cJSON_GetObjectItemCaseSensitive(git_entry, "usage")->valuestring, "verify") !=
          NULL);

   const cJSON *del_run = find_cmd(cmds, "delegate", "");
   const cJSON *del_st = find_cmd(cmds, "delegate", "status");
   const cJSON *help_cmd = find_cmd(cmds, "help", "");
   assert(del_run && strcmp(cJSON_GetObjectItemCaseSensitive(del_run, "execution")->valuestring,
                            "passthrough") == 0);
   assert(del_st && strcmp(cJSON_GetObjectItemCaseSensitive(del_st, "execution")->valuestring,
                           "runtime_read") == 0);
   assert(help_cmd && strcmp(cJSON_GetObjectItemCaseSensitive(help_cmd, "execution")->valuestring,
                             "runtime_read") == 0);

   /* Dropped groups must not appear in default agent floor. */
   assert(find_cmd(cmds, "wm", "set") == NULL);
   assert(find_cmd(cmds, "rules", "list") == NULL);
   assert(find_cmd(cmds, "skill", "list") == NULL);
   assert(find_cmd(cmds, "memory", "benchmark") == NULL);
   cJSON_Delete(out);

   /* 2. Bumping generation changes the SHA-256 digest deterministically. */
   out = server_native_tools_project(cli_cmds, cli_disp, NULL, req, 8, test_cap_lookup, &status);
   assert(out && status == 200);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(out, "digest")->valuestring, saved_digest) != 0);
   cJSON_Delete(out);
   cJSON_Delete(req);

   /* 3. Default agent profile with include_passthrough=false keeps only the 10
    * runtime_read verbs (6 index + 2 memory + delegate status + help). */
   req = cJSON_Parse("{\"include_passthrough\":false}");
   out = server_native_tools_project(cli_cmds, cli_disp, NULL, req, 7, test_cap_lookup, &status);
   assert(out && status == 200);
   cmds = cJSON_GetObjectItemCaseSensitive(out, "commands");
   assert(cJSON_GetArraySize(cmds) == 10);
   const cJSON *it = NULL;
   cJSON_ArrayForEach(it, cmds)
   {
      assert(strcmp(cJSON_GetObjectItemCaseSensitive(it, "execution")->valuestring,
                    "runtime_read") == 0);
   }
   assert(find_cmd(cmds, "git", "") == NULL);
   assert(find_cmd(cmds, "memory", "store") == NULL);
   assert(find_cmd(cmds, "memory", "search") != NULL);
   cJSON_Delete(out);
   cJSON_Delete(req);

   /* 4. Explicit groups[] scans the full CLI dispatch table and extracts usage. */
   req = cJSON_Parse("{\"groups\":[\"memory\",\"index\"]}");
   out = server_native_tools_project(cli_cmds, cli_disp, NULL, req, 7, test_cap_lookup, &status);
   assert(out && status == 200);
   assert(strcmp(cJSON_GetObjectItemCaseSensitive(out, "profile")->valuestring, "core") == 0);
   cmds = cJSON_GetObjectItemCaseSensitive(out, "commands");
   assert(find_cmd(cmds, "memory", "store") != NULL);
   const cJSON *full_span = find_cmd(cmds, "index", "span");
   assert(full_span &&
          strcmp(cJSON_GetObjectItemCaseSensitive(full_span, "usage")->valuestring,
                 "<file> [start] [end]") == 0);
   cJSON_Delete(out);
   cJSON_Delete(req);

   /* 5. Tight limit_tokens truncates cleanly within budget. */
   req = cJSON_Parse("{\"limit_tokens\":128}");
   out = server_native_tools_project(cli_cmds, cli_disp, NULL, req, 7, test_cap_lookup, &status);
   assert(out && status == 200);
   assert(cJSON_GetObjectItemCaseSensitive(out, "token_estimate")->valueint <= 128);
   assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(out, "truncated")));
   cJSON_Delete(out);
   cJSON_Delete(req);

   /* 6. Invalid requests fail closed with 400. */
   assert(server_native_tools_project(cli_cmds, cli_disp, NULL, NULL, 1, test_cap_lookup,
                                      &status) == NULL &&
          status == 400);
   req = cJSON_Parse("{\"limit_tokens\":2049}");
   assert(server_native_tools_project(cli_cmds, cli_disp, NULL, req, 1, test_cap_lookup, &status) ==
              NULL &&
          status == 400);
   cJSON_Delete(req);
   req = cJSON_Parse("{\"profile\":\"admin\"}");
   assert(server_native_tools_project(cli_cmds, cli_disp, NULL, req, 1, test_cap_lookup, &status) ==
              NULL &&
          status == 400);
   cJSON_Delete(req);

   /* 7. Dynamic registry commands merge cleanly; conflicts fail closed with 502. */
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

   /* Conflicting duplicate (group, verb) in dispatch must fail closed even for "agent" profile. */
   cJSON *bad_disp =
       cJSON_Parse("[{\"cmd\":\"memory\",\"sub\":\"search\",\"method\":\"memory.search\"},"
                   "{\"cmd\":\"memory\",\"sub\":\"search\",\"method\":\"memory.store\"}]");
   req = cJSON_Parse("{}");
   assert(server_native_tools_project(cli_cmds, bad_disp, NULL, req, 1, test_cap_lookup, &status) ==
              NULL &&
          status == 502);
   cJSON_Delete(bad_disp);
   cJSON_Delete(req);

   cJSON_Delete(cli_cmds);
   cJSON_Delete(cli_disp);
   printf("native CLI tools projection (5-family agent floor, %d tokens): all checks pass\n",
          agent_tokens);
   return 0;
}
