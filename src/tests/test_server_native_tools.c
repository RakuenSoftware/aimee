#include "server/server_native_tools.h"
#include "server/server_native_runtime_helpers.h"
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

   /* Grammar EBNF, exemplars, and configurable loop_policy are emitted by default. */
   const cJSON *gram = cJSON_GetObjectItemCaseSensitive(out, "grammar_ebnf");
   assert(cJSON_IsString(gram) && strstr(gram->valuestring, "\"index span\"") != NULL &&
          strstr(gram->valuestring, "\"git\"") != NULL &&
          strstr(gram->valuestring, "\"wm set\"") == NULL);
   const cJSON *ex = cJSON_GetObjectItemCaseSensitive(out, "exemplars");
   assert(cJSON_IsArray(ex) && cJSON_GetArraySize(ex) == 4);
   int found_mem_store_ex = 0;
   const cJSON *ex_item = NULL;
   cJSON_ArrayForEach(ex_item, ex)
   {
      const cJSON *ecmd = cJSON_GetObjectItemCaseSensitive(ex_item, "cmd");
      if (cJSON_IsString(ecmd) && strcmp(ecmd->valuestring, "aimee memory store") == 0)
         found_mem_store_ex = 1;
   }
   assert(found_mem_store_ex);
   const cJSON *lp = cJSON_GetObjectItemCaseSensitive(out, "loop_policy");
   assert(cJSON_IsObject(lp) &&
          cJSON_GetObjectItemCaseSensitive(lp, "native_bank_budget_tokens")->valueint == 16384 &&
          cJSON_GetObjectItemCaseSensitive(lp, "max_hops")->valueint == 3);
   const cJSON *stops = cJSON_GetObjectItemCaseSensitive(lp, "stop_tokens");
   assert(
       cJSON_IsObject(stops) &&
       strcmp(cJSON_GetObjectItemCaseSensitive(stops, "inkling2_mini")->valuestring,
              "<|end_message|>") == 0 &&
       strcmp(cJSON_GetObjectItemCaseSensitive(stops, "deepseek")->valuestring,
              "</｜DSML｜function_calls>") == 0 &&
       strcmp(cJSON_GetObjectItemCaseSensitive(stops, "deepseek_v4")->valuestring,
              "</｜DSML｜function_calls>") == 0 &&
       strcmp(cJSON_GetObjectItemCaseSensitive(stops, "minimax")->valuestring,
              "]<]minimax[>[</tool_call>") == 0 &&
       strcmp(cJSON_GetObjectItemCaseSensitive(stops, "minimax_m4")->valuestring,
              "]<]minimax[>[</tool_call>") == 0 &&
       strcmp(cJSON_GetObjectItemCaseSensitive(stops, "glm5")->valuestring, "</tool_call>") == 0 &&
       strcmp(cJSON_GetObjectItemCaseSensitive(stops, "glm5_4")->valuestring, "</tool_call>") == 0);

   /* Self-correcting CLI error receipt: exact usage + typo suggestion. */
   cJSON *err_exact = server_native_format_cli_error("index", "span", "missing file", cmds);
   assert(err_exact && strstr(cJSON_GetObjectItemCaseSensitive(err_exact, "usage")->valuestring,
                              "aimee index span <file>") != NULL);
   cJSON_Delete(err_exact);

   cJSON *err_typo = server_native_format_cli_error("index", "spna", "unknown verb", cmds);
   assert(err_typo &&
          strcmp(cJSON_GetObjectItemCaseSensitive(err_typo, "did_you_mean")->valuestring,
                 "aimee index span") == 0);
   cJSON_Delete(err_typo);
   cJSON_Delete(out);

   /* Custom native_budget_tokens propagates cleanly into loop_policy. */
   {
      cJSON *breq = cJSON_Parse("{\"native_budget_tokens\":32768}");
      cJSON *bout =
          server_native_tools_project(cli_cmds, cli_disp, NULL, breq, 7, test_cap_lookup, &status);
      assert(bout && status == 200);
      assert(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(bout, "loop_policy"),
                                              "native_bank_budget_tokens")
                 ->valueint == 32768);
      cJSON_Delete(bout);
      cJSON_Delete(breq);
   }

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
   assert(full_span && strcmp(cJSON_GetObjectItemCaseSensitive(full_span, "usage")->valuestring,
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
   cJSON *reg =
       cJSON_Parse("[{\"group\":\"custom\",\"verb\":\"read\",\"summary\":\"Read custom\"}]");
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

   /* 8. Configurable combined aimee-native budget check (default 16k). */
   {
      int rem = -1;
      assert(server_native_budget_check(0, 4096, 653, 11635, 0, &rem) == 1 && rem == 0);
      assert(server_native_budget_check(0, 4096, 653, 11636, 0, &rem) == 0);
      assert(server_native_budget_check(8192, 2000, 500, 5000, 0, &rem) == 1 && rem == 692);
      assert(server_native_budget_check(8192, 4000, 500, 4000, 0, &rem) == 0);
      assert(server_native_budget_check(32768, 4096, 1024, 20000, 0, &rem) == 1 && rem == 7648);
      assert(server_native_budget_check(0, -1, 0, 0, 0, &rem) == 0);
   }

   /* 9. Model-native output shaping strips noise & caps tokens. */
   {
      cJSON *raw = cJSON_Parse(
          "{\"request_id\":\"abc\",\"provenance\":{\"x\":1},\"empty\":\"\",\"null_v\":null,"
          "\"path\":\"src/server/server_native_tools.c\",\"anchor\":\"a1b2\",\"text\":\"ok\"}");
      int trunc = 0;
      cJSON *shaped = server_native_shape_tool_output(raw, 256, &trunc);
      assert(shaped && !trunc);
      assert(cJSON_GetObjectItemCaseSensitive(shaped, "request_id") == NULL);
      assert(cJSON_GetObjectItemCaseSensitive(shaped, "provenance") == NULL);
      assert(cJSON_GetObjectItemCaseSensitive(shaped, "empty") == NULL);
      assert(cJSON_GetObjectItemCaseSensitive(shaped, "null_v") == NULL);
      assert(strcmp(cJSON_GetObjectItemCaseSensitive(shaped, "anchor")->valuestring, "a1b2") == 0);
      cJSON_Delete(shaped);

      /* Tight cap truncates cleanly. */
      shaped = server_native_shape_tool_output(raw, 8, &trunc);
      assert(shaped && trunc == 1);
      cJSON_Delete(shaped);
      cJSON_Delete(raw);
   }

   /* 10. Zero-cost speculative prefetch hint extractor. */
   {
      cJSON *hints = server_native_extract_prefetch_hints(
          "Check `server_native_tools_project` in src/server/server_native_tools.c and "
          "ignore https://example.com/foo.c plus MyHandlerClass",
          4);
      assert(hints && cJSON_GetArraySize(hints) == 3);
      assert(
          strcmp(
              cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(hints, 0), "value")->valuestring,
              "server_native_tools_project") == 0);
      assert(
          strcmp(
              cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(hints, 1), "kind")->valuestring,
              "path") == 0);
      assert(
          strcmp(
              cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(hints, 2), "value")->valuestring,
              "MyHandlerClass") == 0);
      cJSON_Delete(hints);
   }

   /* 11. Hybrid runtime_read loop dedup + max_hops guardrail. */
   {
      cJSON *prior = cJSON_Parse("[{\"cmd\":\"aimee index find\",\"args\":\"[\\\"foo\\\"]\"}]");
      cJSON *dup = server_native_loop_check(prior, "aimee index find", "[\"foo\"]", 3);
      assert(dup && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(dup, "allow")) &&
             strcmp(cJSON_GetObjectItemCaseSensitive(dup, "reason")->valuestring,
                    "duplicate_call") == 0);
      cJSON_Delete(dup);

      cJSON *ok = server_native_loop_check(prior, "aimee index span", "[\"a.c\"]", 3);
      assert(ok && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(ok, "allow")));
      cJSON_Delete(ok);

      cJSON *capped = server_native_loop_check(prior, "aimee index span", "[\"a.c\"]", 1);
      assert(capped && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(capped, "allow")) &&
             strcmp(cJSON_GetObjectItemCaseSensitive(capped, "reason")->valuestring,
                    "max_hops_reached") == 0);
      cJSON_Delete(capped);
      cJSON_Delete(prior);
   }

   cJSON_Delete(cli_cmds);
   cJSON_Delete(cli_disp);
   printf("native CLI tools + runtime helpers (5-family floor, %d tokens): all checks pass\n",
          agent_tokens);
   return 0;
}
