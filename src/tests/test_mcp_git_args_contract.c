/* The advertised `git` tool schema and the arguments the git tools accept are one
 * contract, held in two places: mcp_tools.c publishes the union, mcp_git_args.c
 * enforces each tool's share of it. They must stay equal. A key published but not
 * accepted is refused when a caller follows the schema; a key accepted but not
 * published is one nobody is told about. Either way the schema stops being the
 * truth, which is how `aimee git push --dry-run` went out as a real push.
 *
 * Other tool families drag in most of the server; stub them so this links
 * against the schema alone, following test_mcp_delegate_contract.c. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

#include "aimee/protocols/mcp/mcp_tools.h"
#include "modules/git/mcp_git.h"

void mcp_add_discovery_tools(cJSON *tools)
{
   (void)tools;
}
void mcp_collapse_families(cJSON *tools)
{
   (void)tools;
   assert(!"flat schema must not collapse tool families");
}
void mcp_add_extended_tools(cJSON *tools)
{
   (void)tools;
}
void mcp_add_skill_tools(cJSON *tools)
{
   (void)tools;
}
void mcp_add_gateway_tools(cJSON *tools)
{
   (void)tools;
}
cJSON *session_search_mcp_tool(void)
{
   return NULL;
}
cJSON *mcp_client_registry_build_namespaced_tools(int timeout_ms)
{
   (void)timeout_ms;
   return NULL;
}

/* Accepted by git_verify (its handlers read them) but not in the published
 * union: mcp_tools.c is frozen by the S1 semantic-context release candidate
 * (benchmarks/live-semantic-context/validate_s1_release_candidate.py), so the
 * schema cannot list them until that candidate is re-frozen. Accepting them
 * keeps today's behaviour; the gap predates the refusal of unknown keys. */
static const char *const unpublished[] = {"format", "commit", NULL};

static int listed(const char *const *keys, const char *key)
{
   for (int i = 0; keys && keys[i]; i++)
      if (strcmp(keys[i], key) == 0)
         return 1;
   return 0;
}

static const char *refusal_text(cJSON *content)
{
   const cJSON *item = cJSON_GetArrayItem(content, 0);
   return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "text"));
}

int main(void)
{
   printf("mcp_git_args_contract: ");
   cJSON *tools = mcp_build_tools_list_flat();
   assert(tools);
   const cJSON *schema = NULL, *tool = NULL;
   cJSON_ArrayForEach(tool, tools)
   {
      if (!strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tool, "name")), "git"))
         schema = cJSON_GetObjectItemCaseSensitive(tool, "inputSchema");
   }
   assert(schema);
   const cJSON *props = cJSON_GetObjectItemCaseSensitive(schema, "properties");
   const cJSON *commands =
       cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(props, "command"), "enum");
   assert(cJSON_IsArray(commands) && cJSON_GetArraySize(commands) > 0);
   const char *const *transport = mcp_git_transport_params();

   /* Every advertised command has an enforced contract, and every key it
    * accepts is advertised. */
   const cJSON *command = NULL;
   cJSON_ArrayForEach(command, commands)
   {
      char name[64];
      snprintf(name, sizeof name, "git_%s", command->valuestring);
      const char *const *keys = mcp_git_tool_params(name);
      if (!keys)
         fprintf(stderr, "\nadvertised git command without an argument contract: %s\n", name);
      assert(keys);
      for (int i = 0; keys[i]; i++)
      {
         int advertised = cJSON_GetObjectItemCaseSensitive(props, keys[i]) != NULL;
         if (!advertised && !listed(unpublished, keys[i]))
            fprintf(stderr, "\n%s accepts unadvertised '%s'\n", name, keys[i]);
         assert(advertised || listed(unpublished, keys[i]));
      }
   }

   /* Every advertised key is accepted by some command, or by all of them. */
   const cJSON *prop = NULL;
   cJSON_ArrayForEach(prop, props)
   {
      int accepted = listed(transport, prop->string);
      cJSON_ArrayForEach(command, commands)
      {
         char name[64];
         snprintf(name, sizeof name, "git_%s", command->valuestring);
         accepted |= listed(mcp_git_tool_params(name), prop->string);
      }
      if (!accepted)
         fprintf(stderr, "\nadvertised git key no command accepts: %s\n", prop->string);
      assert(accepted);
   }

   /* The refusal itself: names the unknown key, lists what the tool takes, and
    * does not stop at the first. Known and transport keys pass. */
   cJSON *args = cJSON_Parse("{\"dry-run\":true,\"force\":true,\"path\":\"/r\",\"cwd\":\"/r\","
                             "\"project\":\"p\",\"command\":\"push\",\"rebase\":true}");
   cJSON *refused = mcp_git_refuse_unknown_args("git_push", args);
   assert(refused);
   const char *text = refusal_text(refused);
   const char *expected = "error: git push does not take 'dry-run', 'rebase'; nothing was run.";
   assert(text && !strncmp(text, expected, strlen(expected)));
   assert(strstr(text, "It accepts: force, mirror, path."));
   cJSON_Delete(refused);
   cJSON_DeleteItemFromObjectCaseSensitive(args, "dry-run");
   cJSON_DeleteItemFromObjectCaseSensitive(args, "rebase");
   assert(!mcp_git_refuse_unknown_args("git_push", args));
   cJSON_Delete(args);

   /* A wire caller cannot reach git_verify's in-process scope override. */
   args = cJSON_Parse("{\"action\":\"check\",\"force_in_scope\":true}");
   refused = mcp_git_refuse_unknown_args("git_verify", args);
   assert(refused && strstr(refusal_text(refused), "'force_in_scope'"));
   cJSON_Delete(refused);
   cJSON_Delete(args);

   /* A name with no contract is not this check's to judge. */
   args = cJSON_Parse("{\"anything\":1}");
   assert(!mcp_git_refuse_unknown_args("not_a_git_tool", args));
   cJSON_Delete(args);

   cJSON_Delete(tools);
   printf("ok\n");
   return 0;
}
