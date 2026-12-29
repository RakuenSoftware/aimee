/* mcp_tools.c: shared MCP tool definitions */
#include "cJSON.h"
#include <aimee/protocols/mcp/mcp_client_registry.h>
#include "mcp_skill_tools.h"
#include <aimee/protocols/mcp/mcp_tools.h>
#include "mcp_tools_gateway.h"
#include "session_search_tool.h"
#include "log.h"
#include "agent_code_capabilities.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Optional host deployment capability filter; arguments/_meta cannot select it. */
extern int aimee_module_tool_source_mode(const char *) __attribute__((weak));
/* Optional host-owned presentation override: 0 unchanged, 1 owned replacement,
 * -1 unavailable. The original schema is borrowed and must not be mutated. */
extern int aimee_module_tool_input_schema(const char *, const cJSON *, cJSON **)
    __attribute__((weak));
static int tools_array_has_name(cJSON *tools, const char *name)
{
   cJSON *tool = NULL;
   cJSON_ArrayForEach(tool, tools)
   {
      cJSON *tool_name = cJSON_GetObjectItemCaseSensitive(tool, "name");
      if (cJSON_IsString(tool_name) && strcmp(tool_name->valuestring, name) == 0)
         return 1;
   }
   return 0;
}

cJSON *mcp_tool_advert_from_list(const cJSON *list, const char *tool)
{
   if (!cJSON_IsArray(list) || !tool || !tool[0])
      return NULL;
   const cJSON *item, *git = NULL;
   cJSON_ArrayForEach(item, list)
   {
      const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "name"));
      if (name && !strcmp(name, tool))
         return cJSON_Duplicate(item, 1);
      if (name && !strcmp(name, "git"))
         git = item;
   }
   if (strncmp(tool, "git_", 4) || !tool[4] || !git)
      return NULL;
   const cJSON *schema = cJSON_GetObjectItemCaseSensitive(git, "inputSchema");
   const cJSON *properties = cJSON_GetObjectItemCaseSensitive(schema, "properties");
   const cJSON *command = cJSON_GetObjectItemCaseSensitive(properties, "command");
   const cJSON *values = cJSON_GetObjectItemCaseSensitive(command, "enum");
   const cJSON *required = cJSON_GetObjectItemCaseSensitive(schema, "required");
   const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(schema, "type"));
   const char *command_type =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(command, "type"));
   if (!cJSON_IsString(cJSON_GetObjectItemCaseSensitive(git, "description")) ||
       !cJSON_IsObject(schema) || !cJSON_IsObject(properties) || !type || strcmp(type, "object") ||
       !command_type || strcmp(command_type, "string") || !cJSON_IsArray(values) ||
       (required && !cJSON_IsArray(required)))
      return NULL;
   int declared = 0;
   const cJSON *value;
   cJSON_ArrayForEach(value, values) if (cJSON_IsString(value) &&
                                         !strcmp(value->valuestring, tool + 4)) declared = 1;
   if (!declared)
      return NULL;
   cJSON_ArrayForEach(value, required) if (!cJSON_IsString(value)) return NULL;
   cJSON *advert = cJSON_Duplicate(git, 1);
   if (!advert)
      return NULL;
   cJSON *projected_schema = cJSON_GetObjectItemCaseSensitive(advert, "inputSchema");
   cJSON *projected_properties = cJSON_GetObjectItemCaseSensitive(projected_schema, "properties");
   cJSON_DeleteItemFromObjectCaseSensitive(projected_properties, "command");
   cJSON *projected_required = cJSON_GetObjectItemCaseSensitive(projected_schema, "required");
   for (int i = cJSON_GetArraySize(projected_required) - 1; i >= 0; --i)
   {
      const cJSON *entry = cJSON_GetArrayItem(projected_required, i);
      if (!strcmp(entry->valuestring, "command"))
         cJSON_DeleteItemFromArray(projected_required, i);
   }
   char description[256];
   int length = snprintf(description, sizeof description,
                         "Run Git command '%s'. The command is fixed by this tool name.", tool + 4);
   if (length < 0 || (size_t)length >= sizeof description ||
       !cJSON_ReplaceItemInObjectCaseSensitive(advert, "name", cJSON_CreateString(tool)) ||
       !cJSON_ReplaceItemInObjectCaseSensitive(advert, "description",
                                               cJSON_CreateString(description)))
   {
      cJSON_Delete(advert);
      return NULL;
   }
   return advert;
}

static void mcp_add_memory_store_property(cJSON *properties)
{
   cJSON *store = cJSON_AddObjectToObject(properties, "store");
   cJSON_AddStringToObject(store, "type", "string");
   cJSON_AddStringToObject(store, "description",
                           "user (default): personal memory on the local appliance; kb: shared "
                           "knowledge. Never inferred from a numeric ID.");
   cJSON *values = cJSON_AddArrayToObject(store, "enum");
   cJSON_AddItemToArray(values, cJSON_CreateString("user"));
   cJSON_AddItemToArray(values, cJSON_CreateString("kb"));
}

static void mcp_add_memory_scope_properties(cJSON *properties)
{
   cJSON *scope = cJSON_AddObjectToObject(properties, "scope");
   cJSON_AddStringToObject(scope, "type", "string");
   cJSON_AddStringToObject(
       scope, "description",
       "current (default) returns active project, workspace, then shared/global memory; all "
       "explicitly appends other projects at the tail");
   cJSON *scope_values = cJSON_AddArrayToObject(scope, "enum");
   cJSON_AddItemToArray(scope_values, cJSON_CreateString("current"));
   cJSON_AddItemToArray(scope_values, cJSON_CreateString("all"));
   cJSON *project = cJSON_AddObjectToObject(properties, "project");
   cJSON_AddStringToObject(project, "type", "string");
   cJSON_AddStringToObject(project, "description", "Explicit active project identity override");
   cJSON *workspace = cJSON_AddObjectToObject(properties, "workspace");
   cJSON_AddStringToObject(workspace, "type", "string");
   cJSON_AddStringToObject(workspace, "description", "Explicit active workspace identity override");
   cJSON *cwd = cJSON_AddObjectToObject(properties, "cwd");
   cJSON_AddStringToObject(cwd, "type", "string");
   cJSON_AddStringToObject(
       cwd, "description",
       "Active checkout path. The MCP stdio proxy injects this automatically; direct clients may "
       "supply it when project/workspace overrides are unavailable.");
}
static void add_session_context_tools(cJSON *tools)
{
   cJSON_AddItemToArray(tools, session_search_mcp_tool());
   cJSON_AddItemToArray(
       tools, mcp_tool_new("session_context_search",
                           "Search tool-chain stubs from the current session. Returns compacted "
                           "summaries matching the query. Requires virtual_context.enabled=true.",
                           cJSON_Parse("{\"type\":\"object\",\"properties\":{"
                                       "\"query\":{\"type\":\"string\","
                                       "\"description\":\"Substring to search over stubs\"},"
                                       "\"limit\":{\"type\":\"integer\","
                                       "\"description\":\"Maximum results (default 10)\"}},"
                                       "\"required\":[\"query\"]}")));
   cJSON_AddItemToArray(
       tools, mcp_tool_new("session_context_expand",
                           "Expand a tool-chain stub to full raw tool events. Use after "
                           "session_context_search. Requires virtual_context.enabled=true.",
                           cJSON_Parse("{\"type\":\"object\",\"properties\":{"
                                       "\"chain_id\":{\"type\":\"integer\","
                                       "\"description\":\"Chain id from session_context_search\"}},"
                                       "\"required\":[\"chain_id\"]}")));
   cJSON_AddItemToArray(
       tools, mcp_tool_new("session_context_status",
                           "Virtual context assembly status: enabled flag, event/chain counts.",
                           cJSON_Parse("{\"type\":\"object\",\"properties\":{}}")));
   cJSON_AddItemToArray(
       tools, mcp_tool_new("payload_rewrite_status",
                           "Prompt-cache-aware rewrite status: enabled flag, payload epoch, "
                           "deferred/forced counts, bytes saved pending forced rewrite.",
                           cJSON_Parse("{\"type\":\"object\",\"properties\":{}}")));
   mcp_add_gateway_tools(tools);
}
/* `collapse` folds coherent families (index, memory, lsp, ...) into one multiplexed
 * tool with a discriminator — a PRESENTATION choice that keeps an external client's
 * tool count down. aimee's own agents want the flat names: their toolsets name tools
 * individually (review_indexed gets index_find_callers but not index_hybrid), which a
 * single collapsed `index` tool cannot express. The legacy flat names stay directly
 * callable either way (see mcp_family_demux), so only the advert differs. */
static cJSON *mcp_build_tools_list_ex(int collapse)
{
   cJSON *tools = cJSON_CreateArray();
   mcp_add_discovery_tools(tools); /* find_tools / describe_tool (P2) */
   mcp_add_extended_tools(tools);  /* roadmap/task/index/memory-explain (P3) */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *t = cJSON_AddObjectToObject(p, "topic");
      cJSON_AddStringToObject(t, "type", "string");
      cJSON_AddStringToObject(t, "description",
                              "Topic to look up (e.g. 'work queue', 'delegate', 'git'). "
                              "Omit to get the topic index.");
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("get_help",
                       /* Naming the topics here costs nothing: tools/list is already in
                        * the model's context at startup. Telling it to "call this first"
                        * for an index it could have read spends a round trip to learn a
                        * list of nine words. Measured on a real cell, the bare index call
                        * was one of seven discovery calls out of fourteen total.
                        * test_get_help_topics_exist asserts every topic named below is a
                        * real section, so this cannot drift from the document. */
                       "Aimee reference. Topics: MCP Tools, Delegate, Memory CLI, Code Index, "
                       "Verification, Build & Test, PR Workflow, Conventions, Diagnostics. "
                       "Pass one of those names for that section. Omit the topic only if you "
                       "want the index itself.",
                       s));
   }
   mcp_add_skill_tools(tools);
   /* search_memory */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      mcp_add_memory_store_property(p);
      cJSON *q = cJSON_AddObjectToObject(p, "query");
      cJSON_AddStringToObject(q, "type", "string");
      cJSON_AddStringToObject(q, "description", "Search terms to find matching facts and memories");
      cJSON *f = cJSON_AddObjectToObject(p, "filter");
      cJSON_AddStringToObject(f, "type", "object");
      cJSON_AddStringToObject(f, "description",
                              "Canonical scope/filter: {scope:{workspace,project,session},"
                              "filters:{tier[],kind[],entity[]}}. Explicit values retain exact "
                              "scope semantics; otherwise active-project local-first applies.");
      mcp_add_memory_scope_properties(p);
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("query"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("search_memory",
                       "Search personal local memories by default. Select store=kb to search "
                       "shared KB facts by keyword.",
                       s));
   }

   /* search_graph */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *q = cJSON_AddObjectToObject(p, "query");
      cJSON_AddStringToObject(q, "type", "string");
      cJSON_AddStringToObject(q, "description",
                              "Search terms to find matching graph relations and episodes");
      cJSON *l = cJSON_AddObjectToObject(p, "limit");
      cJSON_AddStringToObject(l, "type", "integer");
      cJSON_AddStringToObject(l, "description", "Maximum number of graph relations to return");
      mcp_add_memory_scope_properties(p);
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("query"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("search_graph",
                       "Search aimee's episode and relationship graph for matching evidence.", s));
   }

   /* get_episode */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *q = cJSON_AddObjectToObject(p, "episode_key");
      cJSON_AddStringToObject(q, "type", "string");
      cJSON_AddStringToObject(q, "description", "Episode key or session identifier to fetch");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("episode_key"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("get_episode", "Fetch a memory episode by key or source session.", s));
   }

   /* get_entity */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *q = cJSON_AddObjectToObject(p, "entity");
      cJSON_AddStringToObject(q, "type", "string");
      cJSON_AddStringToObject(q, "description", "Entity name to inspect in aimee memory");
      mcp_add_memory_scope_properties(p);
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("entity"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new(
                     "get_entity",
                     "Fetch a memory-backed entity profile with counts and summary evidence.", s));
   }

   /* get_entity_edges */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *q = cJSON_AddObjectToObject(p, "entity");
      cJSON_AddStringToObject(q, "type", "string");
      cJSON_AddStringToObject(q, "description", "Entity name whose graph edges should be listed");
      cJSON *l = cJSON_AddObjectToObject(p, "limit");
      cJSON_AddStringToObject(l, "type", "integer");
      cJSON_AddStringToObject(l, "description", "Maximum number of edges to return");
      mcp_add_memory_scope_properties(p);
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("entity"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(tools, mcp_tool_new("get_entity_edges",
                                               "Fetch graph relations connected to an entity.", s));
   }

   /* get_context_block */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *q = cJSON_AddObjectToObject(p, "query");
      cJSON_AddStringToObject(q, "type", "string");
      cJSON_AddStringToObject(q, "description", "Query to assemble context for");
      cJSON *b = cJSON_AddObjectToObject(p, "block_type");
      cJSON_AddStringToObject(b, "type", "string");
      cJSON_AddStringToObject(
          b, "description", "Context block type: general, timeline, episode, entity, relationship");
      cJSON *l = cJSON_AddObjectToObject(p, "limit");
      cJSON_AddStringToObject(l, "type", "integer");
      cJSON_AddStringToObject(l, "description", "Maximum items to include in the block");
      mcp_add_memory_scope_properties(p);
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("query"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("get_context_block",
                              "Assemble a deterministic memory context block for a query.", s));
   }

   /* memory_get */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      mcp_add_memory_store_property(p);
      cJSON *id = cJSON_AddObjectToObject(p, "id");
      cJSON_AddItemToObject(id, "oneOf",
                            cJSON_Parse("[{\"type\":\"integer\",\"minimum\":1},{\"type\":"
                                        "\"string\",\"pattern\":\"^[1-9][0-9]*$\"}]"));
      cJSON_AddStringToObject(id, "description",
                              "Memory row id; use a decimal string to preserve large IDs exactly");
      cJSON *version = cJSON_AddObjectToObject(p, "include_version");
      cJSON_AddStringToObject(version, "type", "boolean");
      cJSON_AddStringToObject(
          version, "description",
          "Include the owner/record/revision precondition for corrections in the selected store.");
      cJSON_AddItemToObject(
          p, "at_version",
          cJSON_Parse(
              "{\"type\":\"object\",\"additionalProperties\":false,"
              "\"description\":\"For store=user, inspect an exact retained revision. "
              "Historical content is labelled and still requires a permitted parent.\","
              "\"properties\":{\"schema_version\":{\"type\":\"integer\",\"const\":1},"
              "\"owner_id\":{\"type\":\"string\",\"format\":\"uuid\"},"
              "\"record_id\":{\"type\":\"string\",\"pattern\":\"^[1-9][0-9]*$\"},"
              "\"record_revision\":{\"type\":\"string\",\"pattern\":\"^[1-9][0-9]*$\"}},"
              "\"required\":[\"schema_version\",\"owner_id\",\"record_id\",\"record_revision\"]}"));
      cJSON *h = cJSON_AddObjectToObject(p, "handle");
      cJSON_AddStringToObject(h, "type", "string");
      cJSON_AddStringToObject(h, "description", "Handle emitted in previews, e.g. memory:123");
      /* The EVENT-time question, which the CLI has had and agents did not.
       * `aimee memory get --as-of <ts>` answers "was this in force then"; the tool
       * form did not accept as_of and called the plain kb_client_memory_get, so an
       * agent could only ever be told what a memory says NOW. A memory that was
       * superseded last week read exactly like a current one -- the most confident
       * possible wrong answer, and invisible because nothing errored. */
      cJSON *ao = cJSON_AddObjectToObject(p, "as_of");
      cJSON_AddStringToObject(ao, "type", "string");
      cJSON_AddStringToObject(ao, "description",
                              "Timestamp (ISO-8601) to evaluate validity at. Answers whether the "
                              "memory was in force then, not just what it says now.");
      cJSON_AddItemToArray(
          tools, mcp_tool_new("memory_get",
                              "Fetch local user memory by id, or select store=kb for shared "
                              "memory. KB memory:<id> preview handles retain their scope. Pass "
                              "as_of to ask whether it was in force at a past time.",
                              s));
   }

   /* list_facts */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      mcp_add_memory_store_property(p);
      mcp_add_memory_scope_properties(p);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("list_facts",
                              "List personal local memories by default. Select store=kb for "
                              "active-project, workspace, and shared/global L2 facts.",
                              s));
   }

   {
      cJSON *schema = cJSON_CreateObject();
      cJSON_AddStringToObject(schema, "type", "object");
      cJSON *props = cJSON_AddObjectToObject(schema, "properties");
      const char *strings[] = {"operation", "session_id",     "task_id", "expected_revision",
                               "target_id", "preview_digest", NULL};
      for (int i = 0; strings[i]; i++)
         cJSON_AddStringToObject(cJSON_AddObjectToObject(props, strings[i]), "type", "string");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "binding"), "type", "object");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "items"), "type", "array");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "events"), "type", "array");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "claim_index"), "type", "integer");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "ttl_seconds"), "type", "integer");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "max_context_bytes"), "type",
                              "integer");
      cJSON *required = cJSON_AddArrayToObject(schema, "required");
      for (int i = 0; i < 3; i++)
         cJSON_AddItemToArray(required, cJSON_CreateString(strings[i]));
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(
              "task_projection",
              "Rebuild, get, describe, discard, cleanup_expired, promotion_preview or promote "
              "disposable state for the active task and owned session. "
              "Requires expected_revision for changes; hypotheses and plans remain "
              "non-authoritative.",
              schema));
   }

   {
      cJSON *schema = cJSON_CreateObject();
      cJSON_AddStringToObject(schema, "type", "object");
      cJSON *props = cJSON_AddObjectToObject(schema, "properties");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "scope"), "type", "object");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "dry_run"), "type", "boolean");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "cursor"), "type", "string");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "max_rows"), "type", "integer");
      cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "max_content_bytes"), "type",
                              "integer");
      cJSON_AddItemToArray(cJSON_AddArrayToObject(schema, "required"), cJSON_CreateString("scope"));
      cJSON_AddItemToArray(tools,
                           mcp_tool_new("memory_hygiene",
                                        "Inspect bounded findings in one explicit shared scope. "
                                        "Dry runs are read-only; normal runs queue version-bound "
                                        "review proposals and never auto-apply canonical changes.",
                                        schema));
   }

   /* Explicit served views and canonical claim cards share the HTTP/CLI owner. */
   for (int card = 0; card < 2; card++)
   {
      cJSON *schema = cJSON_CreateObject();
      cJSON_AddStringToObject(schema, "type", "object");
      cJSON *props = cJSON_AddObjectToObject(schema, "properties");
      cJSON *required = cJSON_AddArrayToObject(schema, "required");
      if (card)
      {
         cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "id"), "type", "string");
         cJSON_AddItemToArray(required, cJSON_CreateString("id"));
         cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "expand_evidence"), "type",
                                 "boolean");
      }
      else
      {
         const char *strings[] = {"view", "task", "valid_at", "believed_at", NULL};
         for (int i = 0; strings[i]; i++)
            cJSON_AddStringToObject(cJSON_AddObjectToObject(props, strings[i]), "type", "string");
         cJSON_AddItemToArray(required, cJSON_CreateString("view"));
         cJSON_AddItemToArray(required, cJSON_CreateString("task"));
         cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "limit"), "type", "integer");
         cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "context_limits"), "type",
                                 "object");
         cJSON_AddStringToObject(cJSON_AddObjectToObject(props, "evidence_requirements"), "type",
                                 "object");
      }
      mcp_add_memory_scope_properties(props);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(card ? "memory_claim_card" : "memory_serve",
                       card ? "Inspect a versioned canonical claim, authorized evidence and "
                              "governed correction."
                            : "Serve briefing, active_constraints, current_state, "
                              "recent_decisions, relevant_context, known_failures, "
                              "reviewed_procedures, open_contradictions or historical_context for "
                              "a task. Returns exact projection accounting and explicit gaps.",
                       schema));
   }

   /* memory_briefing */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *l = cJSON_AddObjectToObject(p, "limit_tokens");
      cJSON_AddStringToObject(l, "type", "integer");
      cJSON_AddStringToObject(l, "description",
                              "Approximate character/token budget for the returned bundle "
                              "(default 1500). Lower sections are truncated first.");
      mcp_add_memory_scope_properties(p);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("memory_briefing",
                              "Return a deterministic start-of-session context bundle: "
                              "top key facts, recent session activity, and active entities. "
                              "Pure DB queries, no LLM calls.",
                              s));
   }

   /* get_identity */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON_AddObjectToObject(s, "properties");
      cJSON_AddItemToArray(
          tools, mcp_tool_new("get_identity",
                              "Return the operator-authored charter (immutable) and the learned "
                              "working-profile state (committed-only) as structured JSON. Useful "
                              "when the agent is asked to explain its own constraints or "
                              "preferences.",
                              s));
   }

   /* list_curiosity_items */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *st = cJSON_AddObjectToObject(p, "state");
      cJSON_AddStringToObject(st, "type", "string");
      cJSON_AddStringToObject(
          st, "description",
          "Filter by state: open (default), in_progress, resolved, suppressed, or empty for all.");
      cJSON *lim = cJSON_AddObjectToObject(p, "limit");
      cJSON_AddStringToObject(lim, "type", "integer");
      cJSON_AddStringToObject(lim, "description", "Maximum rows to return (default 20).");
      cJSON_AddItemToArray(
          tools, mcp_tool_new("list_curiosity_items",
                              "Return the durable curiosity backlog — knowledge gaps, "
                              "contradictions, stale facts, weak-coverage entities, and unverified "
                              "assumptions. Inspection-only; no scoring or action routing yet.",
                              s));
   }

   /* create_prospective_memory */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *tr = cJSON_AddObjectToObject(p, "trigger_text");
      cJSON_AddStringToObject(tr, "type", "string");
      cJSON_AddStringToObject(tr, "description",
                              "Free-text description of when this reminder should fire "
                              "(e.g. \"when CI comes up\").");
      cJSON *ac = cJSON_AddObjectToObject(p, "action_text");
      cJSON_AddStringToObject(ac, "type", "string");
      cJSON_AddStringToObject(ac, "description",
                              "The reminder itself — what to surface when the trigger fires.");
      cJSON *ae = cJSON_AddObjectToObject(p, "anchor_entity");
      cJSON_AddStringToObject(ae, "type", "string");
      cJSON_AddStringToObject(ae, "description",
                              "Optional exact-match entity anchor (e.g. a proper noun).");
      cJSON *af = cJSON_AddObjectToObject(p, "anchor_file");
      cJSON_AddStringToObject(af, "type", "string");
      cJSON_AddStringToObject(af, "description", "Optional exact-match file path anchor.");
      cJSON *re = cJSON_AddObjectToObject(p, "recurrence");
      cJSON_AddStringToObject(re, "type", "string");
      cJSON_AddStringToObject(re, "description", "\"once\" (default) or \"repeat\".");
      cJSON *vu = cJSON_AddObjectToObject(p, "valid_until");
      cJSON_AddStringToObject(vu, "type", "string");
      cJSON_AddStringToObject(vu, "description",
                              "Optional ISO-8601 timestamp; empty means never expires.");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("trigger_text"));
      cJSON_AddItemToArray(req, cJSON_CreateString("action_text"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("create_prospective_memory",
                              "Arm a prospective memory (\"when X, surface Y\") that the pre-turn "
                              "matcher will fire on future sessions until completed or expired.",
                              s));
   }

   /* list_prospective_memories */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *st = cJSON_AddObjectToObject(p, "state");
      cJSON_AddStringToObject(st, "type", "string");
      cJSON_AddStringToObject(st, "description",
                              "Filter by state: armed, triggered, completed, expired. "
                              "Empty = all.");
      cJSON *l = cJSON_AddObjectToObject(p, "limit");
      cJSON_AddStringToObject(l, "type", "integer");
      cJSON_AddStringToObject(l, "description", "Max rows to return (default 50, cap 256).");
      cJSON_AddItemToArray(
          tools, mcp_tool_new("list_prospective_memories",
                              "List prospective memories (reminders) ordered newest-first. "
                              "Optionally filter by state.",
                              s));
   }

   /* complete_prospective_memory */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *i = cJSON_AddObjectToObject(p, "id");
      cJSON_AddStringToObject(i, "type", "integer");
      cJSON_AddStringToObject(i, "description", "The reminder id to complete.");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("id"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("complete_prospective_memory",
                       "Mark a prospective memory as completed so it no longer surfaces.", s));
   }

   /* memory_alerts */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *since = cJSON_AddObjectToObject(p, "since");
      cJSON_AddStringToObject(since, "type", "string");
      cJSON_AddStringToObject(since, "description",
                              "Optional ISO-8601 timestamp — bound the newly-superseded "
                              "section. Empty means \"last 7 days\".");
      cJSON_AddItemToArray(
          tools, mcp_tool_new("memory_alerts",
                              "Surface stale pending commitments, unresolved contradictions, "
                              "and newly superseded memories as a single bundle so the agent "
                              "can act on issues without having to think to ask.",
                              s));
   }

   /* memory_recall */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      mcp_add_memory_store_property(p);
      cJSON *task = cJSON_AddObjectToObject(p, "task_hint");
      cJSON_AddStringToObject(task, "type", "string");
      cJSON_AddStringToObject(task, "description",
                              "Optional current-turn user text. Empty for session-start recall.");
      cJSON *ss = cJSON_AddObjectToObject(p, "session_start");
      cJSON_AddStringToObject(ss, "type", "boolean");
      cJSON_AddStringToObject(ss, "description",
                              "If true, assemble a larger session-start bundle (higher per-"
                              "section caps).");
      cJSON *lt = cJSON_AddObjectToObject(p, "limit_tokens");
      cJSON_AddStringToObject(lt, "type", "integer");
      cJSON_AddStringToObject(lt, "description",
                              "Character/token budget for the rendered bundle. 0 = default "
                              "(1800 session, 600 per-turn).");
      mcp_add_memory_scope_properties(p);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("memory_recall",
                              "Return a six-section proactive-recall bundle (identity, "
                              "preferences, active_context, open_commitments, reminders, "
                              "directives) suitable for prompt injection. Pure DB queries.",
                              s));
   }

   /* list_epistemic_directives */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *state = cJSON_AddObjectToObject(p, "state");
      cJSON_AddStringToObject(state, "type", "string");
      cJSON_AddStringToObject(state, "description",
                              "Filter by state: open|suppressed|resolved|expired. "
                              "Omit for all states.");
      cJSON *cause = cJSON_AddObjectToObject(p, "cause");
      cJSON_AddStringToObject(cause, "type", "string");
      cJSON_AddStringToObject(cause, "description",
                              "Filter by cause: contradiction|retrieval_failure|"
                              "missing_config|user_follow_up.");
      cJSON *limit = cJSON_AddObjectToObject(p, "limit");
      cJSON_AddStringToObject(limit, "type", "integer");
      cJSON_AddStringToObject(limit, "description", "Max rows to return (default 50, max 256).");
      cJSON_AddItemToArray(
          tools, mcp_tool_new("list_epistemic_directives",
                              "List epistemic directives ordered by priority DESC.  Durable "
                              "\"ask the user when relevant\" records auto-created from "
                              "contradictions and retrieval failures.",
                              s));
   }

   /* create_epistemic_directive */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *q = cJSON_AddObjectToObject(p, "question");
      cJSON_AddStringToObject(q, "type", "string");
      cJSON_AddStringToObject(q, "description", "The question to ask the user when relevant.");
      cJSON *tp = cJSON_AddObjectToObject(p, "topic");
      cJSON_AddStringToObject(tp, "type", "string");
      cJSON *en = cJSON_AddObjectToObject(p, "anchor_entity");
      cJSON_AddStringToObject(en, "type", "string");
      cJSON *fi = cJSON_AddObjectToObject(p, "anchor_file");
      cJSON_AddStringToObject(fi, "type", "string");
      cJSON *cs = cJSON_AddObjectToObject(p, "cause");
      cJSON_AddStringToObject(cs, "type", "string");
      cJSON_AddStringToObject(cs, "description",
                              "contradiction|retrieval_failure|missing_config|user_follow_up "
                              "(defaults to user_follow_up).");
      cJSON *pr = cJSON_AddObjectToObject(p, "priority");
      cJSON_AddStringToObject(pr, "type", "integer");
      cJSON_AddStringToObject(pr, "description", "0-100, higher wins. Default 50.");
      cJSON *vu = cJSON_AddObjectToObject(p, "valid_until");
      cJSON_AddStringToObject(vu, "type", "string");
      cJSON_AddStringToObject(vu, "description", "ISO-8601 expiry. Empty = never expires.");
      cJSON *req = cJSON_AddArrayToObject(s, "required");
      cJSON_AddItemToArray(req, cJSON_CreateString("question"));
      cJSON_AddItemToArray(tools,
                           mcp_tool_new("create_epistemic_directive",
                                        "Create a new open directive. Dedup-safe via unique "
                                        "indexes on (cause, topic) and (cause, memory pair).",
                                        s));
   }

   /* resolve_epistemic_directive */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *id = cJSON_AddObjectToObject(p, "id");
      cJSON_AddStringToObject(id, "type", "integer");
      cJSON *rm = cJSON_AddObjectToObject(p, "resolution_memory_id");
      cJSON_AddStringToObject(rm, "type", "integer");
      cJSON_AddStringToObject(rm, "description",
                              "Optional memory id whose content answers "
                              "the question.");
      cJSON *note = cJSON_AddObjectToObject(p, "note");
      cJSON_AddStringToObject(note, "type", "string");
      cJSON *suppress = cJSON_AddObjectToObject(p, "suppress");
      cJSON_AddStringToObject(suppress, "type", "boolean");
      cJSON_AddStringToObject(suppress, "description", "If true, suppress instead of resolve.");
      cJSON *req = cJSON_AddArrayToObject(s, "required");
      cJSON_AddItemToArray(req, cJSON_CreateString("id"));
      cJSON_AddItemToArray(tools, mcp_tool_new("resolve_epistemic_directive",
                                               "Transition an open directive to resolved (with "
                                               "optional linking memory) or suppressed.",
                                               s));
   }

   /* memory_maintain */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *m = cJSON_AddObjectToObject(p, "modes");
      cJSON_AddStringToObject(m, "type", "string");
      cJSON_AddStringToObject(m, "description",
                              "Comma-separated subset of replay|compact|summarize. Empty = "
                              "replay,compact. `prune` is NOT available here: it permanently "
                              "deletes memories, so it is an operator action "
                              "(`aimee memory maintain`); asking for it is declined, and an "
                              "empty request omits it rather than running it.");
      cJSON *dr = cJSON_AddObjectToObject(p, "dry_run");
      cJSON_AddStringToObject(dr, "type", "boolean");
      cJSON_AddStringToObject(dr, "description",
                              "If true, surface what would change without mutating.");
      cJSON *fc = cJSON_AddObjectToObject(p, "force");
      cJSON_AddStringToObject(fc, "type", "boolean");
      cJSON_AddStringToObject(fc, "description", "Bypass the idle-guard so the cycle always runs.");
      cJSON_AddItemToArray(
          tools, mcp_tool_new("memory_maintain",
                              "Run a memory maintenance cycle (replay/compact/summarize) and "
                              "return the summary. Idempotent; idle cycles short-circuit. This "
                              "tool never deletes: the destructive `prune` mode is an operator "
                              "action and is excluded here.",
                              s));
   }

   /* get_host */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *n = cJSON_AddObjectToObject(p, "name");
      cJSON_AddStringToObject(n, "type", "string");
      cJSON_AddStringToObject(n, "description", "Hostname to look up (e.g. 'proxmox', 'wol-web')");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("name"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("get_host",
                              "Look up a specific host by name from the network inventory. "
                              "Returns IP, port, user, and description.",
                              s));
   }

   /* list_hosts */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON_AddObjectToObject(s, "properties");
      cJSON_AddItemToArray(
          tools, mcp_tool_new("list_hosts",
                              "List all hosts and networks in the infrastructure inventory.", s));
   }

   /* find_symbol */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *id = cJSON_AddObjectToObject(p, "identifier");
      cJSON_AddStringToObject(id, "type", "string");
      cJSON_AddStringToObject(id, "description",
                              "Symbol name to find (function, class, variable, etc.)");
      cJSON *project = cJSON_AddObjectToObject(p, "project");
      cJSON_AddStringToObject(project, "type", "string");
      cJSON_AddStringToObject(project, "description",
                              "Indexed project id. Optional; defaults from the MCP request cwd.");
      cJSON *scope = cJSON_AddObjectToObject(p, "scope");
      cJSON_AddStringToObject(scope, "type", "string");
      cJSON *scope_values = cJSON_AddArrayToObject(scope, "enum");
      cJSON_AddItemToArray(scope_values, cJSON_CreateString(AIMEE_CODE_SCOPE_CURRENT));
      cJSON_AddItemToArray(scope_values, cJSON_CreateString(AIMEE_CODE_SCOPE_ALL));
      cJSON_AddStringToObject(scope, "description",
                              "Search the current project (default) or explicitly all projects.");
      cJSON *ids = cJSON_AddObjectToObject(p, "identifiers");
      cJSON_AddStringToObject(ids, "type", "array");
      cJSON_AddStringToObject(ids, "description",
                              "Look several symbols up in ONE call: [\"name_a\", \"name_b\", ...]. "
                              "Prefer this whenever you want more than one symbol -- a round trip "
                              "costs far more than an extra name. Replaces 'identifier' when "
                              "present; returns one section per name, in order.");
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(AIMEE_CODE_TOOL_FIND_SYMBOL,
                       "Find a code symbol (function, class, variable) in the active indexed "
                       "project by default. Set scope=all for labeled cross-project results. "
                       "Returns file path, line number, and kind. Pass 'identifiers' to resolve "
                       "several symbols in one call.",
                       s));
   }

   /* ast_grep_search */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *pat = cJSON_AddObjectToObject(p, "pattern");
      cJSON_AddStringToObject(pat, "type", "string");
      cJSON_AddStringToObject(pat, "description",
                              "AST pattern to match. Use $VAR for a single node, "
                              "$$$ for multiple nodes. Examples: "
                              "'if ($COND) { return NULL; }' or 'def $FUNC($$$):'");
      cJSON *lng = cJSON_AddObjectToObject(p, "lang");
      cJSON_AddStringToObject(lng, "type", "string");
      cJSON_AddStringToObject(lng, "description",
                              "Language to search. Supported: c, cpp, python, javascript, "
                              "typescript, go, rust, java, and others supported by ast-grep.");
      cJSON *ph = cJSON_AddObjectToObject(p, "path");
      cJSON_AddStringToObject(ph, "type", "string");
      cJSON_AddStringToObject(ph, "description",
                              "File or directory to search (default: current directory).");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("pattern"));
      cJSON_AddItemToArray(req, cJSON_CreateString("lang"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(AIMEE_CODE_TOOL_AST_GREP_SEARCH,
                       "AST-aware structural code search using ast-grep. Finds code patterns "
                       "by structure rather than text, using meta-variables ($VAR, $$$). "
                       "More precise than regex for language-aware queries. "
                       "Falls back to a clear error if the ast-grep binary is unavailable.",
                       s));
   }
   /* delegate */
   {
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(
              "delegate",
              "Delegate a task to an aimee delegate agent instead of provider-native "
              "sub-agent tools (spawn_agent/Agent). Always async: returns a job_id; "
              "poll delegate_status for the result. Write and inspection roles run with full "
              "tool execution, including SSH to homelab hosts; see `tools`. If already a "
              "sub-agent, return findings.",
              cJSON_Parse(
                  "{\"type\":\"object\",\"properties\":{"
                  "\"role\":{\"type\":\"string\",\"description\":\"Delegation role (e.g. code, "
                  "review, refactor, validate, test, diagnose, execute, draft, summarize)\"},"
                  "\"prompt\":{\"type\":\"string\",\"description\":\"Task for the sub-agent\"},"
                  "\"branch\":{\"type\":\"string\",\"description\":\"Optional git branch for an "
                  "isolated delegate worktree\"},"
                  "\"persona\":{\"type\":\"string\",\"description\":\"REQUIRED persona (engineer, "
                  "qa, security, reviewer, architect, or custom); sets the delegate's identity "
                  "and principles.\"},"
                  "\"cwd\":{\"type\":\"string\",\"description\":\"Optional cwd to anchor delegate "
                  "worktree isolation; defaults to the active MCP session worktree.\"},"
                  "\"via\":{\"type\":\"string\",\"description\":\"Optional hard route to a "
                  "configured agent. Omit this to use the preferred delegate with automatic "
                  "fallback.\"},"
                  "\"scope\":{\"type\":\"string\",\"enum\":[\"bounded\",\"whole_task\"],"
                  "\"description\":\"Delegate packet size. Defaults to bounded; request "
                  "whole_task only when the delegate owns the entire task.\"},"
                  "\"handoff_json\":{\"type\":\"boolean\",\"description\":\"Require a "
                  "validated delegate_result_v1 handoff. Automatic for write roles; false "
                  "explicitly disables it.\"},"
                  "\"max_turns\":{\"type\":\"integer\",\"description\":\"Optional max turns bound "
                  "for the delegate.\"},"
                  "\"wait\":{\"type\":\"boolean\",\"description\":\"When true, wait synchronously "
                  "until the delegate finishes (or wait_timeout_ms) and return its result directly "
                  "without polling.\"},"
                  "\"wait_timeout_ms\":{\"type\":\"integer\",\"description\":\"Optional timeout in "
                  "ms when wait=true (default 300000, max 1800000).\"},"
                  "\"tools\":{\"type\":\"boolean\",\"description\":\"Give the delegate file and "
                  "shell tools. Write and inspection roles enable these on their own; pass true "
                  "to add them to a role that would otherwise run text-only, or false to force a "
                  "text-only run.\"}},"
                  "\"required\":[\"role\",\"prompt\",\"persona\"]}")));
   }
   /* delegate_status */
   {
      cJSON_AddItemToArray(
          tools, mcp_tool_new("delegate_status",
                              "Check a background delegate job launched by the delegate tool.",
                              cJSON_Parse("{\"type\":\"object\",\"properties\":{\"job_id\":{"
                                          "\"type\":\"integer\",\"description\":\"Background "
                                          "delegate job_id returned by delegate with "
                                          "background=true.\"}},\"required\":[\"job_id\"]}")));
   }

   /* roundtable_review */
   {
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(
              "roundtable_review",
              "Review a supplied artifact with the configured roundtable. Every seat is an "
              "ordinary delegate request. Returns the synthesized verdict. This call blocks "
              "until the review is finished -- a full panel and chair can take many minutes, "
              "and that is expected. There is nothing to poll and no run id to follow up on.",
              cJSON_Parse(
                  "{\"type\":\"object\",\"properties\":{"
                  "\"diff\":{\"type\":\"string\",\"description\":\"Unified diff or code "
                  "under review.\",\"minLength\":20},"
                  "\"original_request\":{\"type\":\"string\",\"description\":\"REQUIRED. The "
                  "complete original ticket or task, verbatim. Every scope "
                  "rule the panel applies is relative to this, so omitting it "
                  "turns drift detection off and the review degrades to "
                  "generic code review, which approves unrequested work. Do "
                  "not paraphrase it into your own plan.\",\"minLength\":1},"
                  "\"artifact_stage\":{\"type\":\"string\",\"enum\":[\"intent\",\"plan\","
                  "\"frozen_diff\"],\"description\":\"Lifecycle stage of the supplied "
                  "artifact; defaults to frozen_diff.\"},"
                  "\"workdir\":{\"type\":\"string\",\"description\":\"Optional checkout "
                  "available to delegate tools.\"},"
                  "\"brief\":{\"description\":\"Optional directed review brief as a string "
                  "or object with focus/fixes/invariants/questions string arrays.\","
                  "\"anyOf\":[{\"type\":\"string\"},{\"type\":\"object\","
                  "\"properties\":{\"focus\":{\"type\":\"array\",\"items\":{\"type\":"
                  "\"string\"}},\"fixes\":{\"type\":\"array\",\"items\":{\"type\":"
                  "\"string\"}},\"invariants\":{\"type\":\"array\",\"items\":{\"type\":"
                  "\"string\"}},\"questions\":{\"type\":\"array\",\"items\":{\"type\":"
                  "\"string\"}}}}]},"
                  "\"roundtable\":{\"type\":\"string\",\"description\":\"Saved "
                  "roundtable preset to use. Omit to use the configured default.\"}},"
                  "\"required\":[\"diff\",\"original_request\"]}")));
   }

   /* No roundtable_status: roundtable_review blocks and returns the verdict. */

   /* mcp_tools_pipeline.inc: roundtable authoring pipeline (pipeline_*) MCP tool
    * definitions, #included by mcp_build_tools_list() in mcp_tools.c (kept as an
    * .inc to stay under the per-file line cap). */

   /* Roundtable authoring pipeline (pipeline_* tools): idea -> reviewed proposal
    * -> implementation -> reviewed PR, with two human gates and two roundtable
    * quality gates. The driving agent may run the loop but CANNOT resolve a gate
    * (that needs an operator principal). */
   {
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(
              "pipeline_start",
              "Start a roundtable authoring pipeline from a one-line idea. Creates a dedicated "
              "proposal branch/worktree in repo_root and enters drafting. Returns the pipeline_id.",
              cJSON_Parse(
                  "{\"type\":\"object\",\"properties\":{"
                  "\"idea\":{\"type\":\"string\",\"description\":\"One-line idea/goal for the "
                  "proposal.\"},"
                  "\"repo_root\":{\"type\":\"string\",\"description\":\"Repository root for the "
                  "dedicated proposal/impl branch+worktree (required).\"},"
                  "\"base_branch\":{\"type\":\"string\",\"description\":\"PR base branch (default "
                  "testing).\"},"
                  "\"head_branch\":{\"type\":\"string\",\"description\":\"Optional dedicated head "
                  "branch; defaults to roundtable/proposal-<id>.\"},"
                  "\"remote\":{\"type\":\"string\",\"description\":\"Git remote (default "
                  "origin).\"},"
                  "\"done_bar\":{\"type\":\"string\",\"enum\":[\"zero_blocking\",\"zero_blocking_"
                  "suggestions\",\"zero_blocking_questions_answered\"],\"description\":\"Review "
                  "done-bar (default from config).\"},"
                  "\"brief\":{\"type\":\"string\",\"description\":\"Optional seed brief/focus.\"},"
                  "\"questions\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},"
                  "\"description\":\"Optional accepted questions (max 16) for the "
                  "questions-answered bar.\"}},"
                  "\"required\":[\"idea\",\"repo_root\"]}")));

      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(
              "pipeline_advance",
              "Drive one tick of the pipeline loop: submit a DRAFT/REVIEW roundtable pass, decide "
              "the captured pass (pass/revise/retry/escalate), open a PR + surface a gate when the "
              "done-bar is met, or reconcile a pending merge. Returns the next action.",
              cJSON_Parse(
                  "{\"type\":\"object\",\"properties\":{"
                  "\"pipeline_id\":{\"type\":\"integer\",\"description\":\"Pipeline id.\"},"
                  "\"artifact\":{\"type\":\"string\",\"description\":\"Optional revised proposal "
                  "text / diff to review; if omitted the controller reads the working proposal or "
                  "captures the diff itself.\"}},"
                  "\"required\":[\"pipeline_id\"]}")));

      cJSON_AddItemToArray(
          tools, mcp_tool_new(
                     "pipeline_status",
                     "Show a pipeline's state, phase, latest review digest, gate, panel diversity, "
                     "and economics.",
                     cJSON_Parse("{\"type\":\"object\",\"properties\":{"
                                 "\"pipeline_id\":{\"type\":\"integer\",\"description\":\"Pipeline "
                                 "id.\"}},\"required\":[\"pipeline_id\"]}")));

      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("pipeline_list", "List roundtable authoring pipelines.",
                       cJSON_Parse("{\"type\":\"object\",\"properties\":{"
                                   "\"state\":{\"type\":\"string\",\"description\":\"Optional "
                                   "state filter; omit for all non-terminal.\"}}}")));

      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(
              "pipeline_gate",
              "Resolve a human gate (pass|fail). REQUIRES an enrolled local operator principal — a "
              "delegate-driving session cannot pass its own gate. pass merges the PR (drift-safe) "
              "and advances; fail returns the reason to the brief and re-enters review.",
              cJSON_Parse(
                  "{\"type\":\"object\",\"properties\":{"
                  "\"pipeline_id\":{\"type\":\"integer\",\"description\":\"Pipeline id.\"},"
                  "\"verdict\":{\"type\":\"string\",\"enum\":[\"pass\",\"fail\"],\"description\":"
                  "\"Gate verdict.\"},"
                  "\"reason\":{\"type\":\"string\",\"description\":\"Fail reason (folded into the "
                  "next review brief).\"},"
                  "\"operator_principal\":{\"type\":\"string\",\"description\":\"Enrolled local "
                  "operator principal authorizing the gate.\"}},"
                  "\"required\":[\"pipeline_id\",\"verdict\",\"operator_principal\"]}")));

      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(
              "pipeline_resume",
              "Resume a pipeline from the durable ledger across sessions/restarts; optionally "
              "repair repo/workspace metadata (repo_root/remote/head_branch/worktree_path) after "
              "an implementation-workspace failure.",
              cJSON_Parse(
                  "{\"type\":\"object\",\"properties\":{"
                  "\"pipeline_id\":{\"type\":\"integer\",\"description\":\"Pipeline id.\"},"
                  "\"repo_root\":{\"type\":\"string\"},\"remote\":{\"type\":\"string\"},"
                  "\"head_branch\":{\"type\":\"string\"},\"worktree_path\":{\"type\":\"string\"}},"
                  "\"required\":[\"pipeline_id\"]}")));

      cJSON_AddItemToArray(
          tools, mcp_tool_new(
                     "pipeline_cancel",
                     "Cancel/abandon a pipeline; requests cancellation of any in-flight roundtable "
                     "child run.",
                     cJSON_Parse("{\"type\":\"object\",\"properties\":{"
                                 "\"pipeline_id\":{\"type\":\"integer\",\"description\":\"Pipeline "
                                 "id.\"}},\"required\":[\"pipeline_id\"]}")));
   }

   /* preview_blast_radius */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *pj = cJSON_AddObjectToObject(p, "project");
      cJSON_AddStringToObject(pj, "type", "string");
      cJSON_AddStringToObject(pj, "description", "Project name from aimee index");
      cJSON *pp = cJSON_AddObjectToObject(p, "paths");
      cJSON_AddStringToObject(pp, "type", "array");
      cJSON *pi = cJSON_CreateObject();
      cJSON_AddStringToObject(pi, "type", "string");
      cJSON_AddItemToObject(pp, "items", pi);
      cJSON_AddStringToObject(pp, "description", "File paths to preview blast radius for");
      cJSON *scope = cJSON_AddObjectToObject(p, "scope");
      cJSON_AddStringToObject(scope, "type", "string");
      cJSON *scope_values = cJSON_AddArrayToObject(scope, "enum");
      cJSON_AddItemToArray(scope_values, cJSON_CreateString(AIMEE_CODE_SCOPE_CURRENT));
      cJSON_AddStringToObject(scope, "description",
                              "Single-project preview scope; defaults to current. Cross-project "
                              "scope=all is intentionally unsupported.");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("paths"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(AIMEE_CODE_TOOL_PREVIEW_BLAST_RADIUS,
                       "Preview the blast radius of proposed file changes before starting work. "
                       "The project defaults from the MCP request cwd. Returns affected files, "
                       "severity, and warnings.",
                       s));
   }

   /* record_attempt */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *tc = cJSON_AddObjectToObject(p, "task_context");
      cJSON_AddStringToObject(tc, "type", "string");
      cJSON_AddStringToObject(tc, "description", "Brief description of what was being attempted");
      cJSON *ap = cJSON_AddObjectToObject(p, "approach");
      cJSON_AddStringToObject(ap, "type", "string");
      cJSON_AddStringToObject(ap, "description", "What was tried");
      cJSON *oc = cJSON_AddObjectToObject(p, "outcome");
      cJSON_AddStringToObject(oc, "type", "string");
      cJSON_AddStringToObject(oc, "description",
                              "What happened (error message, test failure, etc.)");
      cJSON *ls = cJSON_AddObjectToObject(p, "lesson");
      cJSON_AddStringToObject(ls, "type", "string");
      cJSON_AddStringToObject(ls, "description", "What to avoid or do differently");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("approach"));
      cJSON_AddItemToArray(req, cJSON_CreateString("outcome"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(tools,
                           mcp_tool_new("record_attempt",
                                        "Record a failed approach so that delegates can avoid "
                                        "repeating the same mistake. Stored per-session.",
                                        s));
   }

   /* list_attempts */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *f = cJSON_AddObjectToObject(p, "filter");
      cJSON_AddStringToObject(f, "type", "string");
      cJSON_AddStringToObject(f, "description",
                              "Optional keyword to filter attempts by task_context or approach");
      cJSON_AddItemToArray(tools, mcp_tool_new("list_attempts",
                                               "List previously recorded failed approaches for the "
                                               "current session. Helps avoid repeating mistakes.",
                                               s));
   }

   /* store_workflow */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *proj = cJSON_AddObjectToObject(p, "project");
      cJSON_AddStringToObject(proj, "type", "string");
      cJSON_AddStringToObject(
          proj, "description",
          "Workspace/project name. Optional — defaults to the cwd-matched workspace.");
      cJSON *sig = cJSON_AddObjectToObject(p, "signal_type");
      cJSON_AddStringToObject(sig, "type", "string");
      cJSON_AddStringToObject(sig, "description",
                              "Short slug identifying the rule (e.g. 'pr-target', 'deploy', "
                              "'test-command', 'merge-flow', 'convention').");
      cJSON *rule = cJSON_AddObjectToObject(p, "rule");
      cJSON_AddStringToObject(rule, "type", "string");
      cJSON_AddStringToObject(rule, "description",
                              "The workflow rule sentence (e.g. 'PRs target testing branch').");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("signal_type"));
      cJSON_AddItemToArray(req, cJSON_CreateString("rule"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("store_workflow",
                              "Store a project workflow rule learned from the current interaction. "
                              "Deduplicated per (project, signal_type). Use for branch strategy, "
                              "test commands, deploy procedures, or merge conventions.",
                              s));
   }

   /* learning_propose */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *sig = cJSON_AddObjectToObject(p, "signal_type");
      cJSON_AddStringToObject(sig, "type", "string");
      cJSON_AddStringToObject(sig, "description",
                              "Explicit signal type: thumb_up, thumb_down, correction, "
                              "preference_statement, mark_rule, or workflow_repetition.");
      cJSON *pol = cJSON_AddObjectToObject(p, "polarity");
      cJSON_AddStringToObject(pol, "type", "string");
      cJSON *title = cJSON_AddObjectToObject(p, "title");
      cJSON_AddStringToObject(title, "type", "string");
      cJSON *desc = cJSON_AddObjectToObject(p, "description");
      cJSON_AddStringToObject(desc, "type", "string");
      cJSON *target_key = cJSON_AddObjectToObject(p, "target_key");
      cJSON_AddStringToObject(target_key, "type", "string");
      cJSON *target_mem = cJSON_AddObjectToObject(p, "target_memory_id");
      cJSON_AddStringToObject(target_mem, "type", "integer");
      cJSON *corr = cJSON_AddObjectToObject(p, "correction_text");
      cJSON_AddStringToObject(corr, "type", "string");
      cJSON *proj = cJSON_AddObjectToObject(p, "workflow_project");
      cJSON_AddStringToObject(proj, "type", "string");
      cJSON *wsig = cJSON_AddObjectToObject(p, "workflow_signal_type");
      cJSON_AddStringToObject(wsig, "type", "string");
      cJSON *ev = cJSON_AddObjectToObject(p, "evidence_refs");
      cJSON_AddStringToObject(ev, "type", "array");
      cJSON *ev_item = cJSON_CreateObject();
      cJSON_AddStringToObject(ev_item, "type", "integer");
      cJSON_AddItemToObject(ev, "items", ev_item);
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("signal_type"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("learning_propose",
                              "Inject an explicit learning signal into the router. The router "
                              "writes append-only signals, opens gated proposals, and only commits "
                              "durable sinks after corroboration or explicit accept.",
                              s));
   }

   /* learning_review */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *state = cJSON_AddObjectToObject(p, "state");
      cJSON_AddStringToObject(state, "type", "string");
      cJSON_AddStringToObject(state, "description",
                              "Proposal state filter: pending (default), committed, archived.");
      cJSON *sink = cJSON_AddObjectToObject(p, "sink");
      cJSON_AddStringToObject(sink, "type", "string");
      cJSON_AddStringToObject(sink, "description", "Optional sink filter.");
      cJSON *limit = cJSON_AddObjectToObject(p, "limit");
      cJSON_AddStringToObject(limit, "type", "integer");
      cJSON_AddStringToObject(limit, "description", "Maximum proposals to return (default 20).");
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("learning_review",
                       "List learning proposals with evidence refs and current gate state.", s));
   }

   /* --- Note tools --- */

   /* create_note */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *t = cJSON_AddObjectToObject(p, "title");
      cJSON_AddStringToObject(t, "type", "string");
      cJSON_AddStringToObject(t, "description",
                              "Note title. If a note with this title exists, content is appended.");
      cJSON *c = cJSON_AddObjectToObject(p, "content");
      cJSON_AddStringToObject(c, "type", "string");
      cJSON_AddStringToObject(c, "description", "Markdown content for the note");
      cJSON *tg = cJSON_AddObjectToObject(p, "tags");
      cJSON_AddStringToObject(tg, "type", "string");
      cJSON_AddStringToObject(tg, "description", "Comma-separated tags (e.g. 'debugging,auth')");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("title"));
      cJSON_AddItemToArray(req, cJSON_CreateString("content"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("create_note",
                              "Create or append to an investigation note. Notes capture findings, "
                              "hypotheses, and reasoning during debugging. If a note with the same "
                              "title already exists, the new content is appended.",
                              s));
   }

   /* list_notes */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *tg = cJSON_AddObjectToObject(p, "tag");
      cJSON_AddStringToObject(tg, "type", "string");
      cJSON_AddStringToObject(tg, "description", "Filter notes by tag");
      cJSON *lm = cJSON_AddObjectToObject(p, "limit");
      cJSON_AddStringToObject(lm, "type", "integer");
      cJSON_AddStringToObject(lm, "description", "Maximum notes to return (default 20)");
      cJSON_AddItemToArray(tools,
                           mcp_tool_new("list_notes",
                                        "List investigation notes, optionally filtered by tag. "
                                        "Returns titles, tags, and creation dates.",
                                        s));
   }

   /* search_notes */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *q = cJSON_AddObjectToObject(p, "query");
      cJSON_AddStringToObject(q, "type", "string");
      cJSON_AddStringToObject(q, "description", "Search term to find in note titles and content");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("query"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(tools, mcp_tool_new("search_notes",
                                               "Search investigation notes by content or title. "
                                               "Returns matching notes with their content.",
                                               s));
   }

   /* --- Git (single multiplexed tool; replaces the former git_* family). The
    * git_* handlers remain callable by name via dispatch_git_tool, but only this
    * one tool is presented; `command` selects the subcommand. --- */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");

      cJSON *cmd = cJSON_AddObjectToObject(p, "command");
      cJSON_AddStringToObject(cmd, "type", "string");
      cJSON_AddStringToObject(cmd, "description", "Git subcommand to run (required).");
      cJSON *en = cJSON_AddArrayToObject(cmd, "enum");
      static const char *const git_cmds[] = {
          "status",       "commit",  "push",    "pull",     "fetch",  "branch", "log",
          "diff_summary", "pr",      "actions", "issue",    "clone",  "stash",  "tag",
          "reset",        "restore", "verify",  "merge",    "rebase", "sync",   "cherry_pick",
          "revert",       "add",     "switch",  "checkout", NULL};
      for (int i = 0; git_cmds[i]; i++)
         cJSON_AddItemToArray(en, cJSON_CreateString(git_cmds[i]));

      /* Parameter union across subcommands; each description says which commands
       * consume it. dispatch_git_tool reads only the params its command needs. */
      static const struct
      {
         const char *key;
         const char *type;
         const char *desc;
      } git_params[] = {
          {"action", "string",
           "Sub-action for: branch (create/switch/list/delete/claim/release/orphan; claim "
           "force=true transfers stale ownership, release drops it; switch creates a "
           "local tracking branch from origin/<name> when needed), pr "
           "(create/view/list/edit/checks/merge_status/update_branch/merge/ready), stash "
           "(push/pop/apply/list/drop), tag (create/list/delete), issue (list), verify "
           "(run/check/conflicts/env/prepare-pr/status), merge / rebase / sync / cherry_pick / "
           "revert (omit to start one; continue/abort/skip to drive one that stopped on a "
           "conflict)."},
          {"message", "string",
           "commit: commit message; stash: message; tag: annotated-tag message."},
          {"files", "array", "commit / diff_summary / restore / add / checkout: file paths."},
          {"name", "string", "branch / tag: name."},
          {"base", "string",
           "branch: base ref; pr / verify: base branch (default main); rebase: the branch to "
           "rebase onto; sync: the branch to become current with (default: origin's default "
           "branch)."},
          {"ref", "string",
           "log / diff_summary: ref or range; tag: ref to tag; reset: target ref (default "
           "HEAD~1); merge: branch or commit to merge in; cherry_pick / revert: the commit; "
           "switch / checkout: the branch or ref to move to."},
          {"force", "boolean",
           "push: --force-with-lease; branch delete: -D; branch claim/release: transfer or remove "
           "another session's stale ownership record."},
          {"mirror", "boolean", "push: --mirror (DESTRUCTIVE — replaces all remote refs)."},
          {"rebase", "boolean", "pull: use --rebase."},
          {"prune", "boolean",
           "fetch: prune stale refs only under refs/remotes/<remote>/*; local branches are never "
           "fetch/prune destinations."},
          {"count", "integer", "log: number of commits (default 10, max 50)."},
          {"diff_stat", "boolean", "log: include per-commit diffstat."},
          {"stat_only", "boolean", "diff_summary: file-level stats only (default true)."},
          {"title", "string", "pr: title (create/edit)."},
          {"body", "string", "pr: body (create/edit)."},
          {"number", "integer",
           "pr: PR number (view/edit/checks/watch/merge_status/update_branch/wait)."},
          {"wait", "boolean",
           "Deprecated for pr checks: blocking waits are rejected; poll snapshots instead."},
          {"auto", "boolean",
           "pr merge: enable GitHub auto-merge so protected moving branches merge when ready."},
          {"merge_method", "string", "pr merge: merge / squash / rebase (default merge)."},
          {"expected_head_sha", "string", "pr merge: refuse if the head SHA has moved."},
          {"state", "string", "issue: filter open/closed/all (default open)."},
          {"url", "string", "clone: repository URL; actions: GitHub Actions run/job URL."},
          {"repo", "string",
           "actions: target GitHub repository slug (owner/repo) for cross-repo queries."},
          {"run_id", "integer", "actions: GitHub Actions workflow run ID (jobs/rerun)."},
          {"workflow", "string", "actions: workflow filename or ID (runs filter / dispatch)."},
          {"event", "string",
           "actions runs: filter by trigger event (e.g. workflow_dispatch, push)."},
          {"status", "string",
           "actions runs: filter by status/conclusion (e.g. completed, failure)."},
          {"tail", "integer",
           "actions logs: maximum trailing bytes to fetch (default 16000, max 262144)."},
          {"inputs", "string", "actions dispatch: JSON object of workflow_dispatch inputs."},
          {"failed_only", "boolean", "actions rerun: true to rerun only failed jobs."},
          {"path", "string",
           "WHICH REPOSITORY every command acts on — pass it whenever you mean a specific "
           "checkout, not just for clone/verify. mcp_chdir_git_root takes it as the "
           "priority-1 candidate; omit it and the repo is inferred from session state, "
           "which in a worktree-isolated session can resolve to the SHARED checkout on "
           "another branch. A commit or push there stages work that is not yours. "
           "(clone: destination path; verify: repo path.)"},
          {"branch", "string", "clone: branch to checkout."},
          {"depth", "integer", "clone: shallow depth."},
          {"mode", "string",
           "reset: soft / mixed (default) / hard; sync: rebase (default) / merge."},
          {"staged", "boolean", "restore: unstage (restore --staged)."},
          {"source", "string", "restore: restore from this ref."},
          {"async", "boolean", "verify run: run in background (default true)."},
          {"job_id", "integer", "verify: job id for action=status."},
          {"index", "integer", "stash: stash index for apply/drop."},
          {"abort_on_conflict", "boolean",
           "merge / rebase / sync / cherry_pick / revert: on a conflict, undo the operation and "
           "report the conflicted files (default true — the tree is left untouched). Set false to "
           "stop in the conflicted state and resolve in place, then action=continue."},
          {"all", "boolean",
           "add: stage every change including new files (sensitive files are unstaged again)."},
          {NULL, NULL, NULL},
      };
      for (int i = 0; git_params[i].key; i++)
      {
         cJSON *pp = cJSON_AddObjectToObject(p, git_params[i].key);
         cJSON_AddStringToObject(pp, "type", git_params[i].type);
         cJSON_AddStringToObject(pp, "description", git_params[i].desc);
         if (strcmp(git_params[i].type, "array") == 0)
         {
            cJSON *it = cJSON_AddObjectToObject(pp, "items");
            cJSON_AddStringToObject(it, "type", "string");
         }
      }
      /* remote: type varies (fetch = string remote name; branch delete = boolean),
       * so leave it untyped to accept either. */
      cJSON *rem = cJSON_AddObjectToObject(p, "remote");
      cJSON_AddStringToObject(rem, "description",
                              "fetch: remote name (default origin), mapped explicitly to "
                              "refs/remotes/<remote>/* regardless of remote.*.fetch config; "
                              "branch delete: true to also delete the remote branch.");

      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("command"));
      cJSON_AddItemToObject(s, "required", req);

      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(
              "git",
              "Git + GitHub operations (use instead of the 'git'/'gh' CLIs via Bash). Set "
              "'command' to one of: status, commit, push, pull, fetch, branch, log, "
              "diff_summary, pr, issue, clone, stash, tag, reset, restore, verify, merge, rebase, "
              "sync, cherry_pick, revert, add, switch, checkout. State the INTENT and aimee does "
              "the mechanics: command=sync brings this branch current with its base (resolves the "
              "base, fetches, rebases, reports the gap it closed) in one call; merge/rebase/"
              "cherry_pick/revert fetch a remote ref first, never open an editor, and on a "
              "conflict "
              "report the conflicted files and undo the operation, so you are never handed a "
              "half-applied tree (abort_on_conflict=false to resolve in place, then "
              "action=continue). command=fetch ignores unsafe configured fetch destinations, "
              "writes/prunes only refs/remotes/<remote>/*, and verifies that HEAD, all local "
              "branches, the index, and worktree are unchanged. command=switch creates a local "
              "tracking branch from origin/<branch> when it does not already exist. "
              "command=pr action=create writes its own title and body from the "
              "branch's commits when you omit them. Remaining "
              "params apply per command (see each description); branch/pr/stash/tag/issue/"
              "verify also take an 'action' sub-selector. Use command=pr action=view to "
              "check a PR's merge state before pushing. command=pr action=ready is the whole \"put "
              "this up for review\" errand: sync, lease-protected push, and open the PR (deriving "
              "title and body), stopping at the first real failure with that step's own "
              "explanation. PASS 'path' WHENEVER YOU MEAN A "
              "SPECIFIC CHECKOUT: without it the repository is inferred from session state, "
              "and a worktree-isolated session can silently act on the shared checkout — "
              "committing or pushing another branch's work.",
              s));
   }

   /* job_start */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *pi = cJSON_AddObjectToObject(p, "plan_id");
      cJSON_AddStringToObject(pi, "type", "integer");
      cJSON_AddStringToObject(pi, "description", "Plan ID to create a coordinated job from");
      cJSON *mc = cJSON_AddObjectToObject(p, "max_concurrent");
      cJSON_AddStringToObject(mc, "type", "integer");
      cJSON_AddStringToObject(mc, "description", "Maximum concurrent delegates (default 3)");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("plan_id"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("job_start",
                              "Queue a coordinated job from an execution plan. The queue records "
                              "per-task file ownership and conflict prevention; use job_status to "
                              "inspect claims and progress.",
                              s));
   }

   /* job_status */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *ji = cJSON_AddObjectToObject(p, "job_id");
      cJSON_AddStringToObject(ji, "type", "integer");
      cJSON_AddStringToObject(ji, "description", "Coordinated job ID to check status of");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("job_id"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("job_status",
                       "Get status of a coordinated parallel job, including per-task progress "
                       "and file conflict information.",
                       s));
   }

   /* autopilot */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *act = cJSON_AddObjectToObject(p, "action");
      cJSON_AddStringToObject(act, "type", "string");
      cJSON_AddStringToObject(
          act, "description",
          "Action: start, advance, status, list, cancel, resume, link-plan, link-job");
      cJSON *tsk = cJSON_AddObjectToObject(p, "task");
      cJSON_AddStringToObject(tsk, "type", "string");
      cJSON_AddStringToObject(tsk, "description", "Task description (required for start)");
      cJSON *pd = cJSON_AddObjectToObject(p, "plan_depth");
      cJSON_AddStringToObject(pd, "type", "string");
      cJSON_AddStringToObject(
          pd, "description",
          "Optional planning depth override for start: trivial, simple, or complex");
      cJSON *pid = cJSON_AddObjectToObject(p, "pipeline_id");
      cJSON_AddStringToObject(pid, "type", "integer");
      cJSON_AddStringToObject(pid, "description", "Pipeline ID (required for most actions)");
      cJSON *plid = cJSON_AddObjectToObject(p, "plan_id");
      cJSON_AddStringToObject(plid, "type", "integer");
      cJSON_AddStringToObject(plid, "description", "Execution plan ID (for link-plan)");
      cJSON *jid = cJSON_AddObjectToObject(p, "job_id");
      cJSON_AddStringToObject(jid, "type", "integer");
      cJSON_AddStringToObject(jid, "description", "Coord job ID (for link-job)");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("action"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("autopilot",
                       "Autonomous end-to-end pipeline. Manages classify→clarify→plan→execute→qa→"
                       "validate phases with circuit breakers. Use 'start' to create a pipeline, "
                       "'advance' to move it forward, 'status' to check progress.",
                       s));
   }

   /* run_background_process */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *pcmd = cJSON_AddObjectToObject(p, "command");
      cJSON_AddStringToObject(pcmd, "type", "string");
      cJSON_AddStringToObject(pcmd, "description", "Shell command to run in the background");
      cJSON *pcwd = cJSON_AddObjectToObject(p, "cwd");
      cJSON_AddStringToObject(pcwd, "type", "string");
      cJSON_AddStringToObject(pcwd, "description",
                              "Working directory (optional, defaults to current)");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("command"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("run_background_process",
                              "Start a shell command in the background. Returns a process "
                              "ID. Use get_background_output to read output.",
                              s));
   }

   /* get_background_output */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *pid = cJSON_AddObjectToObject(p, "id");
      cJSON_AddStringToObject(pid, "type", "integer");
      cJSON_AddStringToObject(pid, "description", "Process ID from run_background_process");
      cJSON *ptail = cJSON_AddObjectToObject(p, "tail_lines");
      cJSON_AddStringToObject(ptail, "type", "integer");
      cJSON_AddStringToObject(ptail, "description", "Lines to return (default 50, max 500)");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("id"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("get_background_output",
                              "Get recent stdout/stderr output from a background process.", s));
   }

   /* kill_background_process */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *pid = cJSON_AddObjectToObject(p, "id");
      cJSON_AddStringToObject(pid, "type", "integer");
      cJSON_AddStringToObject(pid, "description", "Process ID to kill");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("id"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(tools, mcp_tool_new("kill_background_process",
                                               "Send SIGTERM to a running background process.", s));
   }

   /* list_background_processes */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON_AddObjectToObject(s, "properties");
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("list_background_processes",
                       "List all background processes with their status, PID, and exit code.", s));
   }

   /* rules_propose */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *pt = cJSON_AddObjectToObject(p, "text");
      cJSON_AddStringToObject(pt, "type", "string");
      cJSON_AddStringToObject(pt, "description",
                              "Rule text (max 160 chars). A clear, actionable directive.");
      cJSON *pr = cJSON_AddObjectToObject(p, "reason");
      cJSON_AddStringToObject(pr, "type", "string");
      cJSON_AddStringToObject(pr, "description", "Why this rule is needed (max 240 chars).");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("text"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("rules_propose",
                       "Propose a new collaborative rule for human approval. Rules coordinate "
                       "behavior across all agents in this workspace. Max 10 active rules.",
                       s));
   }

   /* rules_list */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON_AddObjectToObject(s, "properties");
      cJSON_AddItemToArray(
          tools, mcp_tool_new("rules_list",
                              "List all collaborative rules (proposed, active, rejected, retired) "
                              "with their current epoch number.",
                              s));
   }

   /* clarify_start */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *pd = cJSON_AddObjectToObject(p, "description");
      cJSON_AddStringToObject(pd, "type", "string");
      cJSON_AddStringToObject(pd, "description",
                              "Vague or ambiguous task description to clarify (max 512 chars).");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("description"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("clarify_start",
                              "Start a structured clarification session for a vague task. Returns "
                              "a session id and the first targeted question for the weakest "
                              "ambiguity dimension.",
                              s));
   }

   /* clarify_answer */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *pid = cJSON_AddObjectToObject(p, "session_id");
      cJSON_AddStringToObject(pid, "type", "integer");
      cJSON_AddStringToObject(pid, "description", "Clarification session id.");
      cJSON *pa = cJSON_AddObjectToObject(p, "answer");
      cJSON_AddStringToObject(pa, "type", "string");
      cJSON_AddStringToObject(pa, "description", "Answer to the current open question.");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("session_id"));
      cJSON_AddItemToArray(req, cJSON_CreateString("answer"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("clarify_answer",
                              "Record an answer for the current open question in a clarification "
                              "session. If the clarity score reaches the threshold, returns the "
                              "crystallized task spec. Otherwise returns the next question.",
                              s));
   }

   /* diagnose_start */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *sy = cJSON_AddObjectToObject(p, "symptom");
      cJSON_AddStringToObject(sy, "type", "string");
      cJSON_AddStringToObject(sy, "description", "Symptom being investigated.");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("symptom"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("diagnose_start",
                              "Start a structured evidence-driven diagnosis session. Returns a "
                              "diagnosis_id used to record observations, hypotheses, and evidence.",
                              s));
   }

   /* diagnose_observe */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *did = cJSON_AddObjectToObject(p, "diagnosis_id");
      cJSON_AddStringToObject(did, "type", "integer");
      cJSON *ct = cJSON_AddObjectToObject(p, "content");
      cJSON_AddStringToObject(ct, "type", "string");
      cJSON *src = cJSON_AddObjectToObject(p, "source");
      cJSON_AddStringToObject(src, "type", "string");
      cJSON_AddStringToObject(src, "description", "Optional origin (file:line, log path, etc).");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("diagnosis_id"));
      cJSON_AddItemToArray(req, cJSON_CreateString("content"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("diagnose_observe",
                              "Record an observation (symptom fact) against a diagnosis.", s));
   }

   /* diagnose_hypothesize */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *did = cJSON_AddObjectToObject(p, "diagnosis_id");
      cJSON_AddStringToObject(did, "type", "integer");
      cJSON *ct = cJSON_AddObjectToObject(p, "content");
      cJSON_AddStringToObject(ct, "type", "string");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("diagnosis_id"));
      cJSON_AddItemToArray(req, cJSON_CreateString("content"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(tools, mcp_tool_new("diagnose_hypothesize",
                                               "Add a candidate hypothesis to a diagnosis.", s));
   }

   /* diagnose_evidence */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *did = cJSON_AddObjectToObject(p, "diagnosis_id");
      cJSON_AddStringToObject(did, "type", "integer");
      cJSON *hid = cJSON_AddObjectToObject(p, "hypothesis_id");
      cJSON_AddStringToObject(hid, "type", "integer");
      cJSON *kn = cJSON_AddObjectToObject(p, "stance");
      cJSON_AddStringToObject(kn, "type", "string");
      cJSON_AddStringToObject(kn, "description", "'for' or 'against'.");
      cJSON *ct = cJSON_AddObjectToObject(p, "content");
      cJSON_AddStringToObject(ct, "type", "string");
      cJSON *rk = cJSON_AddObjectToObject(p, "rank");
      cJSON_AddStringToObject(rk, "type", "string");
      cJSON_AddStringToObject(rk, "description",
                              "Evidence rank: direct, log, code, or speculation (default code).");
      cJSON *src = cJSON_AddObjectToObject(p, "source");
      cJSON_AddStringToObject(src, "type", "string");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("diagnosis_id"));
      cJSON_AddItemToArray(req, cJSON_CreateString("hypothesis_id"));
      cJSON_AddItemToArray(req, cJSON_CreateString("stance"));
      cJSON_AddItemToArray(req, cJSON_CreateString("content"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(
              "diagnose_evidence",
              "Attach evidence for or against a hypothesis, with an evidence-strength rank.", s));
   }

   /* diagnose_status */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *did = cJSON_AddObjectToObject(p, "diagnosis_id");
      cJSON_AddStringToObject(did, "type", "integer");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("diagnosis_id"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("diagnose_status",
                       "Return full state of a diagnosis with ranked hypotheses (JSON).", s));
   }

   /* search_docs */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *q = cJSON_AddObjectToObject(p, "query");
      cJSON_AddStringToObject(q, "type", "string");
      cJSON_AddStringToObject(q, "description",
                              "What you want to know about the project — a question or topic");
      cJSON *proj = cJSON_AddObjectToObject(p, "project");
      cJSON_AddStringToObject(proj, "type", "string");
      cJSON_AddStringToObject(
          proj, "description",
          "Stable indexed project ID. Defaults to the active project resolved from cwd.");
      cJSON *scope = cJSON_AddObjectToObject(p, "scope");
      cJSON_AddStringToObject(scope, "type", "string");
      cJSON_AddStringToObject(scope, "description",
                              "current (default) or all for explicit cross-project search");
      cJSON *cwd = cJSON_AddObjectToObject(p, "cwd");
      cJSON_AddStringToObject(cwd, "type", "string");
      cJSON_AddStringToObject(cwd, "description",
                              "Workspace path used to resolve the active project");
      cJSON *mx = cJSON_AddObjectToObject(p, "max_results");
      cJSON_AddStringToObject(mx, "type", "integer");
      cJSON_AddStringToObject(mx, "description", "Maximum passages to return (default 3, max 8)");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("query"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new(
              "search_docs",
              "Search project documentation for relevant context. Use when you need to "
              "understand project architecture, APIs, design decisions, or domain concepts. "
              "Returns matching passages with source attribution. Requires the documentation "
              "index to be available; if it is unavailable, server-side maintenance is "
              "required.",
              s));
   }

   /* lsp_diagnostics */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *ws = cJSON_AddObjectToObject(p, "workspace");
      cJSON_AddStringToObject(ws, "type", "string");
      cJSON_AddStringToObject(ws, "description",
                              "Absolute path to the workspace root (defaults to the current "
                              "aimee workspace)");
      cJSON *f = cJSON_AddObjectToObject(p, "file");
      cJSON_AddStringToObject(f, "type", "string");
      cJSON_AddStringToObject(f, "description",
                              "Absolute path to a specific file to filter diagnostics for "
                              "(omit to get all workspace diagnostics)");
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("lsp_diagnostics",
                       "Return current LSP diagnostics (errors and warnings) for a file or the "
                       "entire workspace. Requires an LSP server to be configured in aimee.yaml "
                       "lsp_servers. Returns structured diagnostics with file, line, column, "
                       "severity, and message.",
                       s));
   }

   /* lsp_definition */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *ws = cJSON_AddObjectToObject(p, "workspace");
      cJSON_AddStringToObject(ws, "type", "string");
      cJSON_AddStringToObject(ws, "description", "Absolute path to the workspace root");
      cJSON *f = cJSON_AddObjectToObject(p, "file");
      cJSON_AddStringToObject(f, "type", "string");
      cJSON_AddStringToObject(f, "description", "Absolute path to the file containing the symbol");
      cJSON *ln = cJSON_AddObjectToObject(p, "line");
      cJSON_AddStringToObject(ln, "type", "integer");
      cJSON_AddStringToObject(ln, "description", "Line number (0-based) of the symbol");
      cJSON *col = cJSON_AddObjectToObject(p, "col");
      cJSON_AddStringToObject(col, "type", "integer");
      cJSON_AddStringToObject(col, "description", "Column number (0-based) of the symbol");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("file"));
      cJSON_AddItemToArray(req, cJSON_CreateString("line"));
      cJSON_AddItemToArray(req, cJSON_CreateString("col"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("lsp_definition",
                       "Go to the definition of a symbol at a given file position. Returns the "
                       "target file and line number. Faster and more precise than grep heuristics.",
                       s));
   }

   /* lsp_references */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *ws = cJSON_AddObjectToObject(p, "workspace");
      cJSON_AddStringToObject(ws, "type", "string");
      cJSON_AddStringToObject(ws, "description", "Absolute path to the workspace root");
      cJSON *f = cJSON_AddObjectToObject(p, "file");
      cJSON_AddStringToObject(f, "type", "string");
      cJSON_AddStringToObject(f, "description", "Absolute path to the file containing the symbol");
      cJSON *ln = cJSON_AddObjectToObject(p, "line");
      cJSON_AddStringToObject(ln, "type", "integer");
      cJSON_AddStringToObject(ln, "description", "Line number (0-based) of the symbol");
      cJSON *col = cJSON_AddObjectToObject(p, "col");
      cJSON_AddStringToObject(col, "type", "integer");
      cJSON_AddStringToObject(col, "description", "Column number (0-based) of the symbol");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("file"));
      cJSON_AddItemToArray(req, cJSON_CreateString("line"));
      cJSON_AddItemToArray(req, cJSON_CreateString("col"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("lsp_references",
                       "Find all references to the symbol at a given file position across the "
                       "workspace. Returns a list of file:line locations. Useful before renaming "
                       "or removing a symbol.",
                       s));
   }

   /* lsp_context */
#ifndef AIMEE_WINDOWS
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON_AddBoolToObject(s, "additionalProperties", 0);
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *op = cJSON_AddObjectToObject(p, "operation");
      cJSON_AddStringToObject(op, "type", "string");
      cJSON *op_enum = cJSON_AddArrayToObject(op, "enum");
      cJSON_AddItemToArray(op_enum, cJSON_CreateString("definition"));
      cJSON_AddItemToArray(op_enum, cJSON_CreateString("references"));
      cJSON *anchors = cJSON_AddObjectToObject(p, "anchors");
      cJSON_AddStringToObject(anchors, "type", "array");
      cJSON_AddNumberToObject(anchors, "minItems", 1);
      cJSON_AddNumberToObject(anchors, "maxItems", 16);
      cJSON *item = cJSON_AddObjectToObject(anchors, "items");
      cJSON_AddStringToObject(item, "type", "object");
      cJSON_AddBoolToObject(item, "additionalProperties", 0);
      cJSON *ip = cJSON_AddObjectToObject(item, "properties");
      cJSON *file = cJSON_AddObjectToObject(ip, "file");
      cJSON_AddStringToObject(file, "type", "string");
      cJSON *line = cJSON_AddObjectToObject(ip, "line");
      cJSON_AddStringToObject(line, "type", "integer");
      cJSON_AddNumberToObject(line, "minimum", 1);
      cJSON *column = cJSON_AddObjectToObject(ip, "column");
      cJSON_AddStringToObject(column, "type", "integer");
      cJSON_AddNumberToObject(column, "minimum", 1);
      cJSON *ireq = cJSON_AddArrayToObject(item, "required");
      cJSON_AddItemToArray(ireq, cJSON_CreateString("file"));
      cJSON_AddItemToArray(ireq, cJSON_CreateString("line"));
      cJSON_AddItemToArray(ireq, cJSON_CreateString("column"));
      cJSON *budget = cJSON_AddObjectToObject(p, "max_source_bytes");
      cJSON_AddStringToObject(budget, "type", "integer");
      cJSON_AddNumberToObject(budget, "minimum", 256);
      cJSON_AddNumberToObject(budget, "maximum", 32768);
      cJSON *req = cJSON_AddArrayToObject(s, "required");
      cJSON_AddItemToArray(req, cJSON_CreateString("operation"));
      cJSON_AddItemToArray(req, cJSON_CreateString("anchors"));
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("lsp_context",
                       "Resolve up to 16 saved-file anchors through the active local worktree's "
                       "language server and return typed freshness plus bounded source.",
                       s));
   }
#endif

   /* ensemble_start */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *t = cJSON_AddObjectToObject(p, "template");
      cJSON_AddStringToObject(t, "type", "string");
      cJSON_AddStringToObject(
          t, "description",
          "Ensemble template name (e.g. code-review, debate, planning, "
          "design-critique) or a project-local template in ensemble_templates/.");
      cJSON *c = cJSON_AddObjectToObject(p, "channel");
      cJSON_AddStringToObject(c, "type", "string");
      cJSON_AddStringToObject(c, "description",
                              "Channel name for this ensemble (default: 'general').");
      cJSON *a = cJSON_AddObjectToObject(p, "assignments");
      cJSON_AddStringToObject(a, "type", "object");
      cJSON_AddStringToObject(a, "description",
                              "Map of role name to array of agent names (e.g. "
                              "{\"reviewer\": [\"claude-1\", \"gemini\"]}). Every role "
                              "appearing in the template must have at least one agent.");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("template"));
      cJSON_AddItemToArray(req, cJSON_CreateString("assignments"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("ensemble_start",
                       "Start a templated multi-agent ensemble (code-review, debate, "
                       "planning, ...). Returns the structured session state including the first "
                       "expected agent and prompt.",
                       s));
   }

   /* ensemble_status */
   cJSON_AddItemToArray(
       tools, mcp_tool_new("ensemble_status",
                           "Fetch the current state of an ensemble: phase, turn, "
                           "expected participant, pause reason, and recent context excerpt.",
                           cJSON_Parse("{\"type\":\"object\","
                                       "\"properties\":{\"id\":{\"type\":\"integer\","
                                       "\"description\":\"Ensemble id\"}},"
                                       "\"required\":[\"id\"]}")));

   /* ensemble_pause */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *i = cJSON_AddObjectToObject(p, "id");
      cJSON_AddStringToObject(i, "type", "integer");
      cJSON_AddStringToObject(i, "description", "Ensemble id");
      cJSON *r = cJSON_AddObjectToObject(p, "reason");
      cJSON_AddStringToObject(r, "type", "string");
      cJSON_AddStringToObject(r, "description", "Reason for pausing (default: 'manual').");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("id"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools, mcp_tool_new("ensemble_pause", "Pause an ensemble with an optional reason.", s));
   }

   /* ensemble_advance */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *i = cJSON_AddObjectToObject(p, "id");
      cJSON_AddStringToObject(i, "type", "integer");
      cJSON_AddStringToObject(i, "description", "Ensemble id");
      cJSON *sp = cJSON_AddObjectToObject(p, "speaker");
      cJSON_AddStringToObject(sp, "type", "string");
      cJSON_AddStringToObject(sp, "description",
                              "Name of the agent or human speaking this turn. An assigned agent "
                              "that does not match the expected agent is rejected; any other "
                              "speaker is treated as a human interruption and pauses the session.");
      cJSON *m = cJSON_AddObjectToObject(p, "message");
      cJSON_AddStringToObject(m, "type", "string");
      cJSON_AddStringToObject(m, "description", "The message text to record for this turn.");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("id"));
      cJSON_AddItemToArray(req, cJSON_CreateString("speaker"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(tools,
                           mcp_tool_new("ensemble_advance",
                                        "Record a turn in an ensemble and advance to the next "
                                        "expected participant. Returns the updated session state.",
                                        s));
   }

   /* ensemble_list */
   cJSON_AddItemToArray(
       tools, mcp_tool_new("ensemble_list",
                           "List every stored ensemble with its template, channel, status, "
                           "phase, and expected participant.",
                           cJSON_Parse("{\"type\":\"object\",\"properties\":{\"limit\":{\"type\":"
                                       "\"integer\",\"description\":\"Maximum sessions to return "
                                       "(default 20, max 100).\"}}}")));

   /* workflow_run */
   {
      cJSON *s = cJSON_CreateObject();
      cJSON_AddStringToObject(s, "type", "object");
      cJSON *p = cJSON_AddObjectToObject(s, "properties");
      cJSON *w = cJSON_AddObjectToObject(p, "workflow");
      cJSON_AddStringToObject(w, "type", "string");
      cJSON_AddStringToObject(w, "description",
                              "Saved workflow name to run (e.g. 'build'; see `aimee workflow "
                              "list`). Omit to let the server route the proposal (or fall back "
                              "to the default workflow).");
      cJSON *pm = cJSON_AddObjectToObject(p, "proposal_md");
      cJSON_AddStringToObject(pm, "type", "string");
      cJSON_AddStringToObject(pm, "description",
                              "The proposal markdown that seeds the run (what to build/change). "
                              "Required.");
      cJSON *r = cJSON_AddObjectToObject(p, "repo");
      cJSON_AddStringToObject(r, "type", "string");
      cJSON_AddStringToObject(r, "description",
                              "Optional repository path/name to bind the run to.");
      cJSON *req = cJSON_CreateArray();
      cJSON_AddItemToArray(req, cJSON_CreateString("proposal_md"));
      cJSON_AddItemToObject(s, "required", req);
      cJSON_AddItemToArray(
          tools,
          mcp_tool_new("workflow_run",
                       "Start a saved workflow-engine run from a written proposal (async): "
                       "the run advances server-side through its review/gate/approval steps. "
                       "Returns the work_item_id to watch. This is the workflow ENGINE, not a "
                       "multi-agent ensemble (see ensemble_start for that).",
                       s));
   }

   /* mutate */
   cJSON_AddItemToArray(
       tools,
       mcp_tool_new(
           "mutate",
           "Mutate personal local memory by default: store creates a record, update or "
           "supersede replaces its content, and forget retires it. Select store=kb "
           "for shared knowledge; KB replacement preserves version history and also "
           "supports affirm and reject. Permanent erasure is an operator action.",
           cJSON_Parse(
               "{\"type\":\"object\",\"properties\":{"
               "\"store\":{\"type\":\"string\",\"enum\":[\"user\",\"kb\"],\"description\":"
               "\"Personal local memory by default; explicitly select kb for shared knowledge.\"},"
               "\"verb\":{\"type\":\"string\","
               "\"description\":\"Mutation verb: store|update|supersede|forget|affirm|reject\"},"
               "\"id\":{\"oneOf\":[{\"type\":\"integer\",\"minimum\":1},"
               "{\"type\":\"string\",\"pattern\":\"^[1-9][0-9]*$\"}],"
               "\"description\":\"Memory id (required for "
               "update/supersede/forget/affirm/reject)\"},"
               "\"key\":{\"type\":\"string\","
               "\"description\":\"Memory key (required for store)\"},"
               "\"content\":{\"type\":\"string\","
               "\"description\":\"Memory content (required for store/update/supersede)\"},"
               "\"tier\":{\"type\":\"string\","
               "\"description\":\"Tier: L1|L2|L3 (store, default L2)\"},"
               "\"kind\":{\"type\":\"string\","
               "\"description\":\"Kind: fact|rule|decision|preference|... (store, default fact)\"},"
               "\"confidence\":{\"type\":\"number\","
               "\"description\":\"Confidence 0.0-1.0 (store/supersede, default 1.0)\"},"
               "\"expected_version\":{\"type\":\"object\","
               "\"description\":\"Exact version from memory_get for update/supersede or "
               "forget.\","
               "\"additionalProperties\":false,\"properties\":{"
               "\"schema_version\":{\"type\":\"integer\",\"const\":1},"
               "\"owner_id\":{\"type\":\"string\",\"format\":\"uuid\"},"
               "\"record_id\":{\"type\":\"string\",\"pattern\":\"^[1-9][0-9]*$\"},"
               "\"record_revision\":{\"type\":\"string\",\"pattern\":\"^[1-9][0-9]*$\"}},"
               "\"required\":[\"schema_version\",\"owner_id\",\"record_id\",\"record_revision\"]},"
               "\"idempotency_key\":{\"type\":\"string\",\"minLength\":16,\"maxLength\":128,"
               "\"pattern\":\"^[!-~]+$\",\"description\":\"For user or KB store (without "
               "expected_version), or update/supersede/forget with expected_version, "
               "reuse the key for the same admitted request. Returns a durable "
               "commit receipt without repeating the mutation.\"},"
               "\"reason\":{\"type\":\"string\","
               "\"description\":\"Reason string (reject)\"}},"
               "\"required\":[\"verb\"]}")));

   add_session_context_tools(tools);

   /* Filter before family collapse so unsupported operations cannot survive in
    * a multiplexed enum or remain advertised by flat native discovery. */
   for (int i = cJSON_GetArraySize(tools) - 1; i >= 0; i--)
   {
      cJSON *tool = cJSON_GetArrayItem(tools, i);
      const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tool, "name"));
      if (name && aimee_module_tool_source_mode && aimee_module_tool_source_mode(name) < 0)
      {
         cJSON_DeleteItemFromArray(tools, i);
         continue;
      }
   }

   /* Collapse coherent families into single multiplexed tools (P4). Runs after
    * every builtin member exists, before plugin/remote tools (which are left as
    * separate, namespaced entries). */
   if (collapse)
      mcp_collapse_families(tools);

   /* Apply to the final public representation, including collapsed families.
    * The same flat schema feeds native execution/provider advertisements. */
   if (aimee_module_tool_input_schema)
      for (int i = cJSON_GetArraySize(tools) - 1; i >= 0; i--)
      {
         cJSON *tool = cJSON_GetArrayItem(tools, i);
         const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tool, "name"));
         if (!name)
            continue;
         cJSON *replacement = NULL;
         int changed = aimee_module_tool_input_schema(
             name, cJSON_GetObjectItemCaseSensitive(tool, "inputSchema"), &replacement);
         char *bytes = changed == 1 && cJSON_IsObject(replacement)
                           ? cJSON_PrintUnformatted(replacement)
                           : NULL;
         int valid =
             changed == 0 ? replacement == NULL : changed == 1 && bytes && strlen(bytes) <= 262144;
         free(bytes);
         if (!valid)
         {
            cJSON_Delete(replacement);
            cJSON_DeleteItemFromArray(tools, i);
            continue;
         }
         if (changed == 1)
            cJSON_ReplaceItemInObjectCaseSensitive(tool, "inputSchema", replacement);
      }

   cJSON *remote_tools = mcp_client_registry_build_namespaced_tools(1000);
   if (cJSON_IsArray(remote_tools))
   {
      cJSON *tool = NULL;
      cJSON_ArrayForEach(tool, remote_tools)
      {
         cJSON *name = cJSON_GetObjectItemCaseSensitive(tool, "name");
         if (!cJSON_IsString(name) || !name->valuestring[0])
            continue;

         const char *raw_name = strchr(name->valuestring, ':');
         if (raw_name && raw_name[1] && tools_array_has_name(tools, raw_name + 1))
            LOG_WARN("mcp-tools", "remote tool name collides with builtin, namespaced as %s",
                     name->valuestring);

         cJSON_AddItemToArray(tools, cJSON_Duplicate(tool, 1));
      }
   }
   cJSON_Delete(remote_tools);

   return tools;
}

cJSON *mcp_build_tools_list(void)
{
   return mcp_build_tools_list_ex(1);
}

/* The same tools, families NOT collapsed — flat, individually-named entries.
 * aimee's own agents are offered tools one at a time (a toolset names
 * index_find_callers without naming index_hybrid), which the collapsed `index`
 * multiplexer cannot express. Same handlers, same schemas, different presentation. */
cJSON *mcp_build_tools_list_flat(void)
{
   return mcp_build_tools_list_ex(0);
}
