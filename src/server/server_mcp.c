#include "modules/kb_client/kb_client_pii.h"
#include "server_coord_owner.h"
/* server_mcp.c: handle mcp.call -- dispatches MCP tool calls within the server */
#include "server_mcp_internal.h"
#include "server_native_tool_admission.h"
#include "server.h"
#include "server_state_internal.h"
#include "module_stage_adapters.h"
#include "aimee.h"
#include "json_fluent.h" /* jo_ok */
#include "dstr.h"
#include "commands.h"
#include "modules/kb/c/curiosity.h"
#include "memory.h"
#include "index.h"
#include "code_span.h"
#include "db1_client/db1.h"
#include "util.h" /* is_safe_id */
#include "kb_client.h"
#include "log.h" /* aimee_log — name the real KB failure in the server log */
#include "config.h"
#include "dashboard.h"
#include <aimee/protocols/mcp/mcp_tools.h>
#include <aimee/tools/agent_tools.h> /* agent_tools_emit_tool_completion — served tool-call outcome audit */
#include "modules/git/mcp_git.h"
#include "modules/git/git_verify.h"
#include "modules/workspace/workspace_turn.h"
#include <aimee/workspace/workspace.h>
#include "notes.h"
#include "agent_coord.h"
#include "agent_tasks.h"
#include "agent_pipeline.h"
#include <aimee/delegates/delegate_economics.h>
#include <aimee/delegates/delegate_patch_coordinator.h>
#include "platform_path.h"
#include "lsp.h"
#include "server_mcp_learning.h"
#include "server_mcp_process.h"
#include "server_mcp_skill.h"
#include "server_mcp_delegate.h"
#include "server_mcp_ensemble.h"
#include "wfe_advance_exec.h"  /* advance_request interactive-driver executor (S2) */
#include "wfe_block_resolve.h" /* per-block externalization guard (S2 sub-slice 4) */
#include "server_mcp_gateway.h"
#include "server_http.h"
#include "server_pipeline.h" /* handle_pipeline_* for the pipeline.* MCP tools */
#include "server_mcp_roundtable.h"
#include "headers/conversation_context.h"
#include "headers/payload_rewrite.h"
#include "headers/session_search_tool.h"
#include "td_search_render.h"
#include "agent_code_capabilities.h"
#include "cJSON.h"
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>
#include <unistd.h>
#include <stdarg.h>
#include <errno.h>
#include "agent_help_data.h"
int agent_load_config(agent_config_t *cfg);
int handle_delegate(server_ctx_t *ctx, server_conn_t *conn, cJSON *req);

/* printf-append into buf at pos, returning the new pos clamped to [0, cap].
 * snprintf returns the would-be length, so the raw `pos += snprintf(...)` idiom
 * lets pos run past cap; a later `sizeof(buf) - pos` then wraps to a huge size_t
 * and the next write lands out of bounds. These MCP response builders loop over
 * query results (e.g. up to 20 memory_t each with content[2048]) into an
 * 8 KiB buf, so a result set with long content overflows it — clamp instead. */
static int mcp_appendf(char *buf, int pos, int cap, const char *fmt, ...)
{
   if (pos < 0)
      return 0;
   if (pos >= cap)
      return cap;
   va_list ap;
   va_start(ap, fmt);
   int n = vsnprintf(buf + pos, (size_t)(cap - pos), fmt, ap);
   va_end(ap);
   if (n < 0)
      return pos;
   pos += n;
   return pos > cap ? cap : pos;
}
cJSON *text_content(const char *text)
{
   cJSON *arr = cJSON_CreateArray();
   cJSON *item = cJSON_CreateObject();
   cJSON_AddStringToObject(item, "type", "text");
   cJSON_AddStringToObject(item, "text", text);
   cJSON_AddItemToArray(arr, item);
   return arr;
}

cJSON *json_result_content(cJSON *result)
{
   char *rendered = cJSON_PrintUnformatted(result);
   cJSON_Delete(result);
   cJSON *content = rendered ? text_content(rendered) : text_content("{}");
   free(rendered);
   return content;
}

static cJSON *kb_last_result_content(const char *message)
{
   char *json = kb_client_last_result_json(message);
   cJSON *content = text_content(json ? json : "{\"status\":\"unavailable\"}");
   free(json);
   return content;
}

static cJSON *kb_empty_result_content(const char *message)
{
   cJSON *obj = cJSON_CreateObject();
   if (!obj)
      return text_content("{\"status\":\"empty\",\"retryable\":false}");
   cJSON_AddStringToObject(obj, "status", "empty");
   cJSON_AddBoolToObject(obj, "retryable", 0);
   cJSON_AddStringToObject(obj, "message", message ? message : "no result");
   char *json = cJSON_PrintUnformatted(obj);
   cJSON_Delete(obj);
   cJSON *content = text_content(json ? json : "{\"status\":\"empty\"}");
   free(json);
   return content;
}
static int send_mcp_result(server_conn_t *conn, cJSON *content)
{
   cJSON *resp = jo_ok();
   cJSON_AddItemToObject(resp, "content", content);
   return server_send_ok(conn, resp);
}
static int send_mcp_result_structured(server_conn_t *conn, cJSON *content, cJSON *structured)
{
   cJSON *resp = jo_ok();
   cJSON_AddItemToObject(resp, "content", content);
   cJSON_AddItemToObject(resp, "structuredContent", structured);
   return server_send_ok(conn, resp);
}

static int send_roundtable_mcp_result(server_conn_t *conn, cJSON *result)
{
   cJSON *content = json_result_content(cJSON_Duplicate(result, 1));
   return send_mcp_result_structured(conn, content, result);
}

static int handle_mcp_roundtable_review(server_conn_t *conn, cJSON *args)
{
   char err[320] = "";
   cJSON *verdict = mcp_roundtable_review(args, conn->capabilities, err, sizeof(err));
   return verdict ? send_roundtable_mcp_result(conn, verdict)
                  : server_send_error(conn, err[0] ? err : "roundtable review failed", NULL);
}
cJSON *tool_get_help(cJSON *args)
{
   cJSON *jtopic = cJSON_IsObject(args) ? cJSON_GetObjectItemCaseSensitive(args, "topic") : NULL;
   const char *topic =
       (cJSON_IsString(jtopic) && jtopic->valuestring[0]) ? jtopic->valuestring : NULL;

   char *doc = malloc(agent_help_data_len + 1);
   if (!doc)
      return text_content("error: out of memory");
   memcpy(doc, agent_help_data, agent_help_data_len);
   doc[agent_help_data_len] = '\0';

   if (!topic)
   {
      /* Return compact topic index */
      size_t cap = agent_help_data_len + 128;
      char *index = malloc(cap);
      if (!index)
      {
         free(doc);
         return text_content("error: out of memory");
      }
      size_t pos = 0;
      int n = snprintf(index + pos, cap - pos,
                       "Aimee delegate reference. Call get_help(topic) for details.\n\nTopics:\n");
      if (n < 0)
         n = 0;
      pos += (size_t)n < cap - pos ? (size_t)n : cap - pos - 1;
      char *p = doc;
      while (*p)
      {
         if (p[0] == '#' && p[1] == '#' && p[2] == ' ')
         {
            char *nl = strchr(p + 3, '\n');
            int len = nl ? (int)(nl - p - 3) : (int)strlen(p + 3);
            n = snprintf(index + pos, cap - pos, "  %.*s\n", len, p + 3);
            if (n < 0)
               n = 0;
            if ((size_t)n >= cap - pos)
            {
               pos = cap - 1;
               break;
            }
            pos += (size_t)n;
         }
         char *nl = strchr(p, '\n');
         p = nl ? nl + 1 : p + strlen(p);
      }
      index[pos] = '\0';
      free(doc);
      cJSON *content = text_content(index);
      free(index);
      return content;
   }

   /* Normalize topic: lowercase, map - and _ to space */
   char norm_topic[128];
   int tlen = (int)strlen(topic);
   if (tlen >= (int)sizeof(norm_topic))
      tlen = (int)sizeof(norm_topic) - 1;
   for (int i = 0; i < tlen; i++)
   {
      char c = (char)tolower((unsigned char)topic[i]);
      norm_topic[i] = (c == '-' || c == '_') ? ' ' : c;
   }
   norm_topic[tlen] = '\0';

   /* Scan for matching ## section */
   char *section_start = NULL;
   char *p = doc;
   while (*p)
   {
      char *nl = strchr(p, '\n');
      int linelen = nl ? (int)(nl - p) : (int)strlen(p);

      if (linelen > 3 && p[0] == '#' && p[1] == '#' && p[2] == ' ')
      {
         if (section_start)
         {
            /* Start of next section: null-terminate here and return */
            *p = '\0';
            break;
         }
         int slen = linelen - 3;
         char norm_sec[128];
         if (slen >= (int)sizeof(norm_sec))
            slen = (int)sizeof(norm_sec) - 1;
         for (int i = 0; i < slen; i++)
         {
            char c = (char)tolower((unsigned char)p[3 + i]);
            norm_sec[i] = (c == '-' || c == '_') ? ' ' : c;
         }
         norm_sec[slen] = '\0';
         if (strstr(norm_sec, norm_topic) || strstr(norm_topic, norm_sec))
            section_start = p;
      }
      p = nl ? nl + 1 : p + linelen;
   }

   if (!section_start)
   {
      /* Name the topics here: the CLI's `aimee get-help` with no topic prints its
       * own usage rather than this index, so "call it with no args" leads nowhere. */
      size_t cap = 256 + strlen(topic) + agent_help_data_len;
      char *errmsg = malloc(cap);
      if (!errmsg)
      {
         free(doc);
         return text_content("error: out of memory");
      }
      int n = snprintf(errmsg, cap, "unknown topic '%s'. Topics:", topic);
      size_t pos = (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
      const char *sep = " ";
      for (const char *q = (const char *)agent_help_data;
           q < (const char *)agent_help_data + agent_help_data_len;)
      {
         const char *end = memchr(q, '\n', (const char *)agent_help_data + agent_help_data_len - q);
         size_t linelen = end ? (size_t)(end - q)
                              : (size_t)((const char *)agent_help_data + agent_help_data_len - q);
         if (linelen > 3 && q[0] == '#' && q[1] == '#' && q[2] == ' ')
         {
            n = snprintf(errmsg + pos, cap - pos, "%s%.*s", sep, (int)(linelen - 3), q + 3);
            if (n > 0 && (size_t)n < cap - pos)
               pos += (size_t)n;
            sep = ", ";
         }
         q = end ? end + 1 : q + linelen;
      }
      free(doc);
      cJSON *content = text_content(errmsg);
      free(errmsg);
      return content;
   }

   cJSON *result = text_content(section_start);
   free(doc);
   return result;
}

void mcp_memory_scope_begin(cJSON *args, int *active_context_missing)
{
   char workspace[MAX_PATH_LEN] = "";
   char project[MAX_PATH_LEN] = "";
   cJSON *jworkspace = cJSON_GetObjectItemCaseSensitive(args, "workspace");
   cJSON *jproject = cJSON_GetObjectItemCaseSensitive(args, "project");
   /* Normal MCP calls receive cwd as transport metadata from cli_mcp_serve and
    * handle_mcp_call_inner. Direct clients can supply the documented cwd
    * argument or explicit project/workspace overrides. */
   cJSON *jcwd = cJSON_GetObjectItemCaseSensitive(args, "cwd");
   if (cJSON_IsString(jworkspace) && jworkspace->valuestring[0])
      snprintf(workspace, sizeof(workspace), "%s", jworkspace->valuestring);
   if (cJSON_IsString(jproject) && jproject->valuestring[0])
      snprintf(project, sizeof(project), "%s", jproject->valuestring);
   if ((!workspace[0] || !project[0]) && cJSON_IsString(jcwd) && jcwd->valuestring[0])
   {
      char resolved_workspace[MAX_PATH_LEN] = "";
      char resolved_project[MAX_PATH_LEN] = "";
      if (workspace_repo_identity(jcwd->valuestring, resolved_project, sizeof(resolved_project),
                                  resolved_workspace, sizeof(resolved_workspace)) == 0 ||
          server_active_project_from_cwd(jcwd->valuestring, resolved_project,
                                         sizeof(resolved_project)) == 0)
      {
         if (!workspace[0])
            snprintf(workspace, sizeof(workspace), "%s", resolved_workspace);
         if (!project[0])
            snprintf(project, sizeof(project), "%s", resolved_project);
      }
   }
   cJSON *jscope = cJSON_GetObjectItemCaseSensitive(args, "scope");
   int include_all = cJSON_IsString(jscope) && strcmp(jscope->valuestring, "all") == 0;
   int missing = !include_all && !workspace[0] && !project[0];
   /* An absent scope must query an impossible tenant, never clear the DB scope
    * and inherit the maintenance/all-rows behaviour. The request boundary
    * separately authorizes include_all before any tool reaches this helper. */
   if (missing)
   {
      snprintf(workspace, sizeof(workspace), "__aimee_scope_missing__");
      snprintf(project, sizeof(project), "__aimee_scope_missing__");
   }
   if (active_context_missing)
      *active_context_missing = missing;
   kb_client_memory_scope_context_set(workspace, project, include_all);
}

void mcp_memory_scope_end(void)
{
   kb_client_memory_scope_context_clear();
}

cJSON *tool_search_memory(cJSON *args)
{
   cJSON *jq = cJSON_GetObjectItemCaseSensitive(args, "query");
   if (!cJSON_IsString(jq))
      return text_content("error: missing 'query' parameter");

   int selection = server_memory_store_selection(args);
   if (selection < 0)
      return text_content("error: memory store must be user or kb");
   if (!selection)
   {
      cJSON *request = cJSON_CreateObject();
      cJSON_AddStringToObject(request, "operation", "search");
      cJSON_AddStringToObject(request, "query", jq->valuestring);
      cJSON_AddNumberToObject(request, "limit", 20);
      cJSON *reply = server_module_memory_data(request);
      cJSON_Delete(request);
      if (!reply)
         return text_content("error: user memory unavailable");
      cJSON_AddStringToObject(reply, "store", "user");
      return json_result_content(reply);
   }

   cJSON *request = cJSON_CreateObject();
   cJSON_AddStringToObject(request, "query", jq->valuestring);
   cJSON_AddStringToObject(request, "format", "mcp");
   cJSON_AddNumberToObject(request, "limit", 20);
   const cJSON *filter = cJSON_GetObjectItemCaseSensitive(args, "filter");
   if (filter)
      cJSON_AddItemToObject(request, "filter", cJSON_Duplicate(filter, 1));
   mcp_memory_scope_begin(args, NULL);
   kb_client_memory_scope_context_apply(request);
   char *raw = kb_v1_action_request("memory.find_facts_visible", request);
   mcp_memory_scope_end();
   cJSON *reply = raw ? cJSON_Parse(raw) : NULL;
   free(raw);
   if (!reply)
      return kb_last_result_content("knowledge service memory search failed");
   if (strcmp(jo_cstr(reply, "status"), "ok") != 0)
      return json_result_content(reply);
   const cJSON *text = cJSON_GetObjectItemCaseSensitive(reply, "text");
   if (!cJSON_IsString(text))
   {
      cJSON_Delete(reply);
      return text_content("error: memory search returned invalid output");
   }
   cJSON *content = text_content(text->valuestring);
   cJSON_Delete(reply);
   return content;
}

cJSON *tool_memory_mutate(cJSON *args)
{
   cJSON *jv = cJSON_GetObjectItemCaseSensitive(args, "verb");
   if (!cJSON_IsString(jv))
      return text_content("error: missing 'verb' parameter");
   const char *verb = jv->valuestring;

   const cJSON *input_confidence = cJSON_GetObjectItemCaseSensitive(args, "confidence");
   if ((strcmp(verb, "store") == 0 || strcmp(verb, "update") == 0 ||
        strcmp(verb, "supersede") == 0) &&
       input_confidence &&
       (!cJSON_IsNumber(input_confidence) ||
        !(input_confidence->valuedouble >= 0.0 && input_confidence->valuedouble <= 1.0)))
      return text_content("error: memory confidence must be between 0 and 1");

   int selection = server_memory_store_selection(args);
   if (selection < 0)
      return text_content("error: memory store must be user or kb");
   if (!selection)
   {
      if (strcmp(verb, "store") == 0)
         return json_result_content(memory_store_command(args, MEMORY_AUTHORITY_MODEL));
      if (strcmp(verb, "forget") == 0)
         return json_result_content(memory_delete_command(args, ""));
      if (strcmp(verb, "update") != 0 && strcmp(verb, "supersede") != 0)
         return text_content("error: this mutation requires store=kb");
      return json_result_content(memory_user_mcp_supersede_command(args));
   }

   const char *method = NULL;
   if (!strcmp(verb, "store"))
      method = "memory.store";
   else if (!strcmp(verb, "update"))
      method = "memory.update";
   else if (!strcmp(verb, "supersede"))
      method = "memory.supersede";
   else if (!strcmp(verb, "forget"))
      method = "memory.delete";
   else if (!strcmp(verb, "affirm"))
      method = "memory.touch";
   else if (!strcmp(verb, "reject"))
      method = "memory.reject";
   if (!method)
      return text_content("error: unknown memory mutation verb");
   cJSON *request = cJSON_CreateObject();
   const char *fields[] = {"id",
                           "key",
                           "content",
                           "tier",
                           "kind",
                           "confidence",
                           "reason",
                           "expected_version",
                           "idempotency_key",
                           NULL};
   for (int i = 0; fields[i]; i++)
   {
      const cJSON *value = cJSON_GetObjectItemCaseSensitive(args, fields[i]);
      if (value)
      {
         const char *field = fields[i];
         if (!strcmp(verb, "supersede"))
         {
            if (!strcmp(field, "id"))
               field = "old_id";
            if (!strcmp(field, "content"))
               field = "new_content";
         }
         cJSON_AddItemToObject(request, field, cJSON_Duplicate(value, 1));
      }
   }
   cJSON_AddStringToObject(request, "view", "mcp");
   /* This host seam represents model actions. Caller-supplied authority is
    * never copied; the Go owner applies admission and renders exact IDs. */
   mcp_memory_scope_begin(args, NULL);
   kb_client_memory_scope_context_apply(request);
   char *raw = kb_v1_action_request(method, request);
   mcp_memory_scope_end();
   cJSON *reply = raw ? cJSON_ParseWithOpts(raw, NULL, 1) : NULL;
   free(raw);
   if (!reply)
      return kb_last_result_content("memory mutation unavailable");
   if (strcmp(jo_cstr(reply, "status"), "ok"))
      return json_result_content(reply);
   const char *audit_text = jo_str(reply, "audit_id", NULL);
   if (audit_text)
   {
      errno = 0;
      char *end = NULL;
      long long audit_id = strtoll(audit_text, &end, 10);
      if (!errno && end && !*end && audit_id > 0 && audit_id <= INT64_MAX)
         kb_client_memory_audit_note(!strcmp(verb, "store") ? "memory.insert" : method, audit_id,
                                     NULL, NULL, NULL, 0.0, NULL, 1);
   }
   if (cJSON_HasObjectItem(reply, "mutation_receipt"))
      return json_result_content(reply);
   const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "text"));
   cJSON *content = text_content(text ? text : "error: invalid memory mutation output");
   cJSON_Delete(reply);
   return content;
}

cJSON *tool_memory_ask(cJSON *args, cJSON **structured_out)
{
   cJSON *jq = cJSON_GetObjectItemCaseSensitive(args, "query");
   if (!cJSON_IsString(jq))
      return text_content("error: missing 'query' parameter");
   int active_context_missing = 0;
   mcp_memory_scope_begin(args, &active_context_missing);
   cJSON *request = cJSON_CreateObject();
   kb_client_memory_scope_context_apply(request);
   cJSON_AddStringToObject(request, "query", jq->valuestring);
   cJSON_AddNumberToObject(request, "limit", jo_int(args, "limit", 5));
   char *raw = kb_v1_action_request("memory.ask", request);
   mcp_memory_scope_end();
   cJSON *result = raw ? cJSON_Parse(raw) : NULL;
   free(raw);
   if (!result || strcmp(jo_cstr(result, "status"), "ok") != 0)
   {
      cJSON *error = kb_last_result_content(
          jo_cstr(result, "message")[0] ? jo_cstr(result, "message") : "memory_ask failed");
      cJSON_Delete(result);
      return error;
   }
   cJSON *ids = cJSON_DetachItemFromObjectCaseSensitive(result, "citation_ids");
   if (!cJSON_IsArray(ids) || !cJSON_IsString(cJSON_GetObjectItemCaseSensitive(result, "answer")) ||
       !cJSON_IsBool(cJSON_GetObjectItemCaseSensitive(result, "no_answer")))
   {
      cJSON_Delete(ids);
      cJSON_Delete(result);
      return text_content("error: memory ask returned an invalid answer");
   }
   int no_answer = jo_bool(result, "no_answer", 0);
   cJSON_ReplaceItemInObjectCaseSensitive(result, "status",
                                          cJSON_CreateString(no_answer ? "abstained" : "ok"));
   cJSON_AddStringToObject(result, "query", jq->valuestring);
   cJSON_DeleteItemFromObjectCaseSensitive(result, "active_context_missing");
   cJSON_AddBoolToObject(result, "active_context_missing", active_context_missing);
   cJSON *citations = cJSON_AddArrayToObject(result, "citations");
   cJSON *id;
   cJSON_ArrayForEach(id, ids)
   {
      if (!cJSON_IsNumber(id))
         continue;
      cJSON *citation = cJSON_CreateObject();
      cJSON_AddNumberToObject(citation, "memory_id", id->valuedouble);
      cJSON_AddItemToArray(citations, citation);
   }
   cJSON_Delete(ids);
   *structured_out = result;
   if (!no_answer)
      return text_content(jo_cstr(result, "answer"));
   char summary[2048];
   snprintf(summary, sizeof(summary), "No confident answer for \"%s\"", jq->valuestring);
   return text_content(summary);
}

/* The account's own typed facts (local personal memory) for a graph view, as
 * an owned ok reply carrying `key` rows, or NULL when it has none. */
static cJSON *mcp_local_typed_rows(const char *operation, const char *field, const char *value,
                                   int limit, const char *key)
{
   cJSON *request = cJSON_CreateObject();
   if (!request || !cJSON_AddStringToObject(request, field, value) ||
       !cJSON_AddNumberToObject(request, "limit", limit))
   {
      cJSON_Delete(request);
      return NULL;
   }
   cJSON *local = memory_user_typed_command(operation, request);
   cJSON_Delete(request);
   if (cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(local, key)) <= 0)
   {
      cJSON_Delete(local);
      return NULL;
   }
   return local;
}

/* KB rows first, then the account's own; with no KB answer, the local rows. */
static char *mcp_merge_local_rows(char *raw, cJSON *local, const char *key)
{
   if (!local)
      return raw;
   if (!raw)
      return cJSON_PrintUnformatted(local);
   cJSON *response = cJSON_Parse(raw);
   cJSON *rows = cJSON_GetObjectItemCaseSensitive(response, key);
   if (!cJSON_IsObject(response) || strcmp(jo_cstr(response, "status"), "ok") != 0 ||
       !cJSON_IsArray(rows))
   {
      cJSON_Delete(response);
      return raw;
   }
   cJSON *row;
   cJSON_ArrayForEach(row, cJSON_GetObjectItemCaseSensitive(local, key))
       cJSON_AddItemToArray(rows, cJSON_Duplicate(row, 1));
   char *merged = cJSON_PrintUnformatted(response);
   cJSON_Delete(response);
   if (!merged)
      return raw;
   free(raw);
   return merged;
}

cJSON *tool_search_graph(cJSON *args)
{
   const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "query"));
   if (!value)
      return text_content("error: missing 'query' parameter");
   int active_context_missing = 0;
   mcp_memory_scope_begin(args, &active_context_missing);
   cJSON *request = cJSON_CreateObject();
   kb_client_memory_scope_context_apply(request);
   cJSON_AddStringToObject(request, "query", value);
   int limit = jo_int(args, "limit", 10);
   cJSON_AddNumberToObject(request, "limit", limit > 20 ? 20 : limit);
   char *raw = kb_v1_action_request("memory.search_graph", request);
   mcp_memory_scope_end();
   cJSON *local = mcp_local_typed_rows("user-search-graph", "query", value, limit > 20 ? 20 : limit,
                                       "relations");
   raw = mcp_merge_local_rows(raw, local, "relations");
   cJSON_Delete(local);
   if (!raw)
      return kb_last_result_content("memory search_graph unavailable");
   cJSON *response = cJSON_Parse(raw);
   free(raw);
   if (!cJSON_IsObject(response))
   {
      cJSON_Delete(response);
      return text_content("error: invalid memory search_graph response");
   }
   if (strcmp(jo_cstr(response, "status"), "ok") != 0)
   {
      return json_result_content(response);
   }
   cJSON *data = cJSON_GetObjectItemCaseSensitive(response, "relations");
   if (!cJSON_IsArray(data))
   {
      cJSON_Delete(response);
      return text_content("error: invalid memory search_graph result");
   }
   dstr_t body;
   dstr_init(&body);
   if (active_context_missing)
      dstr_append_str(
          &body, "Active project context is unavailable; showing shared/global memory only.\n\n");
   int count = cJSON_GetArraySize(data);
   if (!count)
      dstr_appendf(&body, "No graph relations found for '%s'", value);
   else
   {
      dstr_appendf(&body, "Found %d graph relation(s):\n\n", count);
      cJSON *row;
      cJSON_ArrayForEach(row, data)
      {
         const char *time = jo_cstr(row, "valid_at");
         dstr_appendf(&body, "- %s [%s] %s (%s)\n", jo_cstr(row, "src_entity"),
                      jo_cstr(row, "relation"), jo_cstr(row, "dst_entity"),
                      time[0] ? time : "undated");
      }
   }
   cJSON *content = text_content(dstr_cstr(&body));
   dstr_free(&body);
   cJSON_Delete(response);
   return content;
}

cJSON *tool_get_episode(cJSON *args)
{
   const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "episode_key"));
   if (!value)
      return text_content("error: missing 'episode_key' parameter");
   int active_context_missing = 0;
   mcp_memory_scope_begin(args, &active_context_missing);
   cJSON *request = cJSON_CreateObject();
   kb_client_memory_scope_context_apply(request);
   cJSON_AddStringToObject(request, "episode_key", value);
   char *raw = kb_v1_action_request("memory.get_episode", request);
   mcp_memory_scope_end();
   if (!raw)
      return kb_last_result_content("memory get_episode unavailable");
   cJSON *response = cJSON_Parse(raw);
   free(raw);
   if (!cJSON_IsObject(response))
   {
      cJSON_Delete(response);
      return text_content("error: invalid memory get_episode response");
   }
   if (strcmp(jo_cstr(response, "status"), "ok") != 0)
   {
      if (strcmp(jo_cstr(response, "kind"), "not_found") == 0)
      {
         cJSON_Delete(response);
         return kb_empty_result_content("memory episode not found");
      }
      return json_result_content(response);
   }
   cJSON *data = cJSON_GetObjectItemCaseSensitive(response, "episode");
   if (!cJSON_IsObject(data))
   {
      cJSON_Delete(response);
      return text_content("error: invalid memory get_episode result");
   }
   dstr_t body;
   dstr_init(&body);
   if (active_context_missing)
      dstr_append_str(
          &body, "Active project context is unavailable; showing shared/global memory only.\n\n");
   const char *time = jo_cstr(data, "reference_time");
   dstr_appendf(&body, "Episode: %s\nSession: %s\nTime: %s\nMemory ID: %.0f\n\n%s",
                jo_cstr(data, "episode_key"), jo_cstr(data, "source_session"),
                time[0] ? time : "unknown", jo_num(data, "memory_id", 0),
                jo_cstr(data, "episode_text"));
   cJSON *content = text_content(dstr_cstr(&body));
   dstr_free(&body);
   cJSON_Delete(response);
   return content;
}

cJSON *tool_get_entity(cJSON *args)
{
   const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "entity"));
   if (!value)
      return text_content("error: missing 'entity' parameter");
   int active_context_missing = 0;
   mcp_memory_scope_begin(args, &active_context_missing);
   cJSON *request = cJSON_CreateObject();
   kb_client_memory_scope_context_apply(request);
   cJSON_AddStringToObject(request, "entity", value);
   char *raw = kb_v1_action_request("memory.entity_profile", request);
   mcp_memory_scope_end();
   if (!raw)
      return kb_last_result_content("memory entity_profile unavailable");
   cJSON *response = cJSON_Parse(raw);
   free(raw);
   if (!cJSON_IsObject(response))
   {
      cJSON_Delete(response);
      return text_content("error: invalid memory entity_profile response");
   }
   if (strcmp(jo_cstr(response, "status"), "ok") != 0)
   {
      if (strcmp(jo_cstr(response, "kind"), "not_found") == 0)
      {
         cJSON_Delete(response);
         return kb_empty_result_content("memory profile not found");
      }
      return json_result_content(response);
   }
   cJSON *data = cJSON_GetObjectItemCaseSensitive(response, "profile");
   if (!cJSON_IsObject(data))
   {
      cJSON_Delete(response);
      return text_content("error: invalid memory entity_profile result");
   }
   dstr_t body;
   dstr_init(&body);
   if (active_context_missing)
      dstr_append_str(
          &body, "Active project context is unavailable; showing shared/global memory only.\n\n");
   dstr_appendf(&body, "Entity: %s\nMentions: %d\nRelations: %d\n", jo_cstr(data, "entity"),
                jo_int(data, "mention_count", 0), jo_int(data, "relation_count", 0));
   if (jo_cstr(data, "latest_episode")[0])
      dstr_appendf(&body, "Latest episode: %s\n", jo_cstr(data, "latest_episode"));
   if (jo_cstr(data, "summary")[0])
      dstr_appendf(&body, "Summary: %s\n", jo_cstr(data, "summary"));
   cJSON *content = text_content(dstr_cstr(&body));
   dstr_free(&body);
   cJSON_Delete(response);
   return content;
}

cJSON *tool_get_entity_edges(cJSON *args)
{
   const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "entity"));
   if (!value)
      return text_content("error: missing 'entity' parameter");
   int active_context_missing = 0;
   mcp_memory_scope_begin(args, &active_context_missing);
   cJSON *request = cJSON_CreateObject();
   kb_client_memory_scope_context_apply(request);
   cJSON_AddStringToObject(request, "entity", value);
   int limit = jo_int(args, "limit", 10);
   cJSON_AddNumberToObject(request, "limit", limit > 20 ? 20 : limit);
   char *raw = kb_v1_action_request("memory.entity_edges", request);
   mcp_memory_scope_end();
   cJSON *local =
       mcp_local_typed_rows("user-entity-edges", "entity", value, limit > 20 ? 20 : limit, "edges");
   raw = mcp_merge_local_rows(raw, local, "edges");
   cJSON_Delete(local);
   if (!raw)
      return kb_last_result_content("memory entity_edges unavailable");
   cJSON *response = cJSON_Parse(raw);
   free(raw);
   if (!cJSON_IsObject(response))
   {
      cJSON_Delete(response);
      return text_content("error: invalid memory entity_edges response");
   }
   if (strcmp(jo_cstr(response, "status"), "ok") != 0)
   {
      return json_result_content(response);
   }
   cJSON *data = cJSON_GetObjectItemCaseSensitive(response, "edges");
   if (!cJSON_IsArray(data))
   {
      cJSON_Delete(response);
      return text_content("error: invalid memory entity_edges result");
   }
   dstr_t body;
   dstr_init(&body);
   if (active_context_missing)
      dstr_append_str(
          &body, "Active project context is unavailable; showing shared/global memory only.\n\n");
   int count = cJSON_GetArraySize(data);
   if (!count)
      dstr_appendf(&body, "No edges found for entity '%s'", value);
   else
   {
      dstr_appendf(&body, "Edges for %s:\n\n", value);
      cJSON *row;
      cJSON_ArrayForEach(row, data)
      {
         dstr_appendf(&body, "- %s [%s] %s\n", jo_cstr(row, "src_entity"), jo_cstr(row, "relation"),
                      jo_cstr(row, "dst_entity"));
      }
   }
   cJSON *content = text_content(dstr_cstr(&body));
   dstr_free(&body);
   cJSON_Delete(response);
   return content;
}

cJSON *tool_get_context_block(cJSON *args)
{
   cJSON *jq = cJSON_GetObjectItemCaseSensitive(args, "query");
   cJSON *jb = cJSON_GetObjectItemCaseSensitive(args, "block_type");
   cJSON *jl = cJSON_GetObjectItemCaseSensitive(args, "limit");
   if (!cJSON_IsString(jq))
      return text_content("error: missing 'query' parameter");

   const char *block_type = cJSON_IsString(jb) ? jb->valuestring : "general";
   int limit = cJSON_IsNumber(jl) ? jl->valueint : 5;
   int active_context_missing = 0;
   mcp_memory_scope_begin(args, &active_context_missing);
   cJSON *request = cJSON_CreateObject();
   kb_client_memory_scope_context_apply(request);
   cJSON_AddStringToObject(request, "query", jq->valuestring);
   cJSON_AddStringToObject(request, "block_type", block_type);
   cJSON_AddNumberToObject(request, "limit", limit);
   char *raw = kb_v1_action_request("memory.context_block", request);
   mcp_memory_scope_end();
   if (!raw)
      return kb_last_result_content("memory context block unavailable");
   cJSON *response = cJSON_Parse(raw);
   free(raw);
   if (!cJSON_IsObject(response))
   {
      cJSON_Delete(response);
      return text_content("error: invalid memory context block response");
   }
   if (strcmp(jo_cstr(response, "status"), "ok") != 0)
      return json_result_content(response);
   const char *block = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(response, "block"));
   if (!block)
   {
      cJSON_Delete(response);
      return text_content("error: invalid memory context block result");
   }
   dstr_t body;
   dstr_init(&body);
   if (active_context_missing)
      dstr_append_str(
          &body, "Active project context is unavailable; showing shared/global memory only.\n\n");
   dstr_append_str(&body, block);
   const char *retraction = jo_cstr(response, "retraction");
   if (strcmp(retraction, "annotate_only") == 0 || strcmp(retraction, "operator_required") == 0 ||
       strcmp(retraction, "immutable") == 0)
      dstr_appendf(&body, "\nFact retraction declined: %s.\n", retraction);
   cJSON *result = text_content(dstr_cstr(&body));
   dstr_free(&body);
   cJSON_Delete(response);
   return result;
}

cJSON *tool_memory_get(cJSON *args)
{
   if (server_memory_store_selection(args) < 0)
      return text_content("error: memory store must be user or kb");
   cJSON *request = cJSON_Duplicate(args, 1);
   const char *handle = jo_str(args, "handle", "");
   if (handle[0])
   {
      const char *store = NULL;
      const char *number = NULL;
      if (strncmp(handle, "memory:", 7) == 0)
         store = "kb", number = handle + 7; /* existing KB preview handles */
      else if (strncmp(handle, "kb:memory:", 10) == 0)
         store = "kb", number = handle + 10;
      else if (strncmp(handle, "user:memory:", 12) == 0)
         store = "user", number = handle + 12;
      char *end = NULL;
      long long id = number ? strtoll(number, &end, 10) : 0;
      const char *explicit_store = jo_str(args, "store", store);
      cJSON *explicit_id = cJSON_GetObjectItemCaseSensitive(args, "id");
      if (!store || !end || *end || id <= 0 || strcmp(explicit_store, store) != 0 ||
          (explicit_id && (!cJSON_IsNumber(explicit_id) || explicit_id->valuedouble != (double)id)))
      {
         cJSON_Delete(request);
         return text_content("error: invalid or conflicting memory handle");
      }
      cJSON_DeleteItemFromObjectCaseSensitive(request, "id");
      cJSON_AddNumberToObject(request, "id", (double)id);
      cJSON_DeleteItemFromObjectCaseSensitive(request, "store");
      cJSON_AddStringToObject(request, "store", store);
   }
   cJSON *reply = memory_get_command(request);
   cJSON_Delete(request);
   return json_result_content(reply);
}

cJSON *tool_list_facts(cJSON *args)
{
   if (server_memory_store_selection(args) != 1)
      return json_result_content(memory_list_command(args));
   cJSON *request = cJSON_CreateObject();
   cJSON_AddStringToObject(request, "tier", "L2");
   cJSON_AddStringToObject(request, "kind", "fact");
   cJSON_AddNumberToObject(request, "limit", 64);
   cJSON_AddStringToObject(request, "format", "mcp");
   mcp_memory_scope_begin(args, NULL);
   kb_client_memory_scope_context_apply(request);
   char *raw = kb_v1_action_request("memory.list", request);
   mcp_memory_scope_end();
   cJSON *reply = raw ? cJSON_ParseWithOpts(raw, NULL, 1) : NULL;
   free(raw);
   if (!reply)
      return kb_last_result_content("knowledge service fact list failed");
   if (strcmp(jo_cstr(reply, "status"), "ok"))
      return json_result_content(reply);
   const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "text"));
   cJSON *content = text_content(text ? text : "error: invalid memory fact list output");
   cJSON_Delete(reply);
   return content;
}

cJSON *tool_memory_briefing(cJSON *args)
{
   cJSON *request = cJSON_CreateObject();
   cJSON_AddStringToObject(request, "format", "mcp");
   const cJSON *limit = cJSON_GetObjectItemCaseSensitive(args, "limit_tokens");
   if (cJSON_IsNumber(limit))
      cJSON_AddItemToObject(request, "limit_tokens", cJSON_Duplicate(limit, 1));
   mcp_memory_scope_begin(args, NULL);
   kb_client_memory_scope_context_apply(request);
   char *raw = kb_v1_action_request("memory.briefing", request);
   mcp_memory_scope_end();
   cJSON *reply = raw ? cJSON_Parse(raw) : NULL;
   free(raw);
   if (!reply)
      return kb_last_result_content("memory briefing failed");
   if (strcmp(jo_cstr(reply, "status"), "ok") != 0)
      return json_result_content(reply);
   const cJSON *output = cJSON_GetObjectItemCaseSensitive(reply, "output");
   if (!cJSON_IsString(output))
   {
      cJSON_Delete(reply);
      return text_content("error: memory briefing returned invalid output");
   }
   cJSON *content = text_content(output->valuestring);
   cJSON_Delete(reply);
   return content;
}

cJSON *tool_memory_alerts(cJSON *args)
{
   cJSON *request = cJSON_CreateObject();
   cJSON_AddStringToObject(request, "format", "mcp");
   const cJSON *since = cJSON_GetObjectItemCaseSensitive(args, "since");
   if (cJSON_IsString(since))
      cJSON_AddItemToObject(request, "since", cJSON_Duplicate(since, 1));
   mcp_memory_scope_begin(args, NULL);
   kb_client_memory_scope_context_apply(request);
   char *raw = kb_v1_action_request("memory.alerts", request);
   mcp_memory_scope_end();
   cJSON *reply = raw ? cJSON_Parse(raw) : NULL;
   free(raw);
   if (!reply)
      return kb_last_result_content("memory alerts failed");
   if (strcmp(jo_cstr(reply, "status"), "ok") != 0)
      return json_result_content(reply);
   const cJSON *output = cJSON_GetObjectItemCaseSensitive(reply, "output");
   if (!cJSON_IsString(output))
   {
      cJSON_Delete(reply);
      return text_content("error: memory alerts returned invalid output");
   }
   cJSON *content = text_content(output->valuestring);
   cJSON_Delete(reply);
   return content;
}

cJSON *tool_get_identity(void)
{
   if (!config_present())
      return text_content("error: could not load config");

   cJSON *obj = cJSON_CreateObject();
   if (!obj)
      return text_content("error: out of memory");
   cJSON_AddItemToObject(obj, "charter", identity_charter_json());
   cJSON_AddItemToObject(obj, "local_operator", identity_local_operator_json());
   cJSON_AddItemToObject(obj, "working_profile", identity_working_profile_json());

   char *rendered = cJSON_PrintUnformatted(obj);
   cJSON_Delete(obj);
   if (!rendered)
      return text_content("error: could not render identity");
   cJSON *content = text_content(rendered);
   free(rendered);
   return content;
}

cJSON *tool_list_curiosity_items(cJSON *args)
{
   cJSON *js = cJSON_GetObjectItemCaseSensitive(args, "state");
   cJSON *jl = cJSON_GetObjectItemCaseSensitive(args, "limit");
   const char *state = CURIOSITY_STATE_OPEN;
   if (cJSON_IsString(js))
      state = js->valuestring[0] ? js->valuestring : NULL;
   int limit = cJSON_IsNumber(jl) ? jl->valueint : 20;
   if (limit <= 0)
      limit = 20;
   if (limit > 128)
      limit = 128;

   /* Shared knowledge lives behind the knowledge service; aimee-server reaches it via RPC.
    * The response already has the {"status":"ok","items":[...]} shape
    * the agent expects, so we forward it as the tool result. */
   char *json = kb_client_curiosity_list_json(state, limit);
   if (!json)
      return kb_last_result_content("knowledge service curiosity list failed");
   cJSON *content = text_content(json);
   free(json);
   return content;
}

cJSON *tool_create_prospective_memory(cJSON *args)
{
   cJSON *jt = cJSON_GetObjectItemCaseSensitive(args, "trigger_text");
   cJSON *ja = cJSON_GetObjectItemCaseSensitive(args, "action_text");
   if (!cJSON_IsString(jt) || !jt->valuestring[0])
      return text_content("error: missing 'trigger_text'");
   if (!cJSON_IsString(ja) || !ja->valuestring[0])
      return text_content("error: missing 'action_text'");

   const char *ae = cJSON_IsString(cJSON_GetObjectItemCaseSensitive(args, "anchor_entity"))
                        ? cJSON_GetObjectItemCaseSensitive(args, "anchor_entity")->valuestring
                        : "";
   const char *af = cJSON_IsString(cJSON_GetObjectItemCaseSensitive(args, "anchor_file"))
                        ? cJSON_GetObjectItemCaseSensitive(args, "anchor_file")->valuestring
                        : "";
   const char *re = cJSON_IsString(cJSON_GetObjectItemCaseSensitive(args, "recurrence"))
                        ? cJSON_GetObjectItemCaseSensitive(args, "recurrence")->valuestring
                        : NULL;
   const char *vu = cJSON_IsString(cJSON_GetObjectItemCaseSensitive(args, "valid_until"))
                        ? cJSON_GetObjectItemCaseSensitive(args, "valid_until")->valuestring
                        : "";

   cJSON *create_args = cJSON_CreateObject();
   int withheld =
       !create_args ||
       kb_client_pii_add_string_required(create_args, "trigger_text", jt->valuestring) != 0 ||
       kb_client_pii_add_string_required(create_args, "action_text", ja->valuestring) != 0 ||
       kb_client_pii_add_string(create_args, "anchor_entity", ae) != 0 ||
       kb_client_pii_identifier_sensitive(af);
   char *envelope = NULL;
   if (withheld)
   {
      cJSON_Delete(create_args);
      kb_client_memory_audit_note("memory.prospective_create.withheld_pii", 0, NULL, NULL, NULL, 0,
                                  NULL, 0);
      envelope = kb_client_pii_withheld_json();
   }
   else
   {
      if (af)
         cJSON_AddStringToObject(create_args, "anchor_file", af);
      if (re)
         cJSON_AddStringToObject(create_args, "recurrence", re);
      if (vu)
         cJSON_AddStringToObject(create_args, "valid_until", vu);
      envelope = kb_v1_action_request("memory.prospective_create", create_args);
   }
   cJSON *resp = envelope ? cJSON_Parse(envelope) : NULL;
   free(envelope);
   cJSON *status = resp ? cJSON_GetObjectItemCaseSensitive(resp, "status") : NULL;
   if (!cJSON_IsString(status) || strcmp(status->valuestring, "ok") != 0)
   {
      cJSON *msg = resp ? cJSON_GetObjectItemCaseSensitive(resp, "message") : NULL;
      const char *err = cJSON_IsString(msg)
                            ? msg->valuestring
                            : "create_prospective_memory failed (check recurrence value)";
      char buf[256];
      snprintf(buf, sizeof(buf), "error: %s", err);
      cJSON_Delete(resp);
      return text_content(buf);
   }
   cJSON *prospective = cJSON_GetObjectItemCaseSensitive(resp, "prospective");
   char *rendered = NULL;
   if (cJSON_IsObject(prospective))
   {
      cJSON *detached = cJSON_DetachItemViaPointer(resp, prospective);
      rendered = detached ? cJSON_PrintUnformatted(detached) : NULL;
      cJSON_Delete(detached);
   }
   cJSON_Delete(resp);
   if (!rendered)
      return text_content("error: render failed");
   cJSON *content = text_content(rendered);
   free(rendered);
   return content;
}

cJSON *tool_list_prospective_memories(cJSON *args)
{
   const char *state = NULL;
   cJSON *jst = cJSON_GetObjectItemCaseSensitive(args, "state");
   if (cJSON_IsString(jst) && jst->valuestring[0])
      state = jst->valuestring;
   int limit = 50;
   cJSON *jl = cJSON_GetObjectItemCaseSensitive(args, "limit");
   if (cJSON_IsNumber(jl))
      limit = (int)jl->valuedouble;
   if (limit < 1)
      limit = 1;
   if (limit > 256)
      limit = 256;

   cJSON *list_args = cJSON_CreateObject();
   if (state && state[0])
      cJSON_AddStringToObject(list_args, "state", state);
   cJSON_AddNumberToObject(list_args, "limit", limit);
   char *envelope = kb_v1_action_request("memory.prospective_list", list_args);
   cJSON *resp = envelope ? cJSON_Parse(envelope) : NULL;
   free(envelope);
   cJSON *prospectives = resp ? cJSON_GetObjectItemCaseSensitive(resp, "prospectives") : NULL;
   char *rendered = NULL;
   if (cJSON_IsArray(prospectives))
   {
      cJSON *detached = cJSON_DetachItemViaPointer(resp, prospectives);
      rendered = detached ? cJSON_PrintUnformatted(detached) : NULL;
      cJSON_Delete(detached);
   }
   cJSON_Delete(resp);
   cJSON *content = rendered ? text_content(rendered)
                             : kb_last_result_content("prospective memory list returned no result");
   free(rendered);
   return content;
}

cJSON *tool_complete_prospective_memory(cJSON *args)
{
   cJSON *ji = cJSON_GetObjectItemCaseSensitive(args, "id");
   if (!cJSON_IsNumber(ji))
      return text_content("error: missing 'id'");
   int64_t id = (int64_t)ji->valuedouble;
   cJSON *complete_args = cJSON_CreateObject();
   cJSON_AddNumberToObject(complete_args, "id", (double)(id));
   char *envelope = kb_v1_action_request("memory.prospective_complete", complete_args);
   cJSON *resp = envelope ? cJSON_Parse(envelope) : NULL;
   free(envelope);
   cJSON *status = resp ? cJSON_GetObjectItemCaseSensitive(resp, "status") : NULL;
   int ok = (cJSON_IsString(status) && strcmp(status->valuestring, "ok") == 0);
   cJSON_Delete(resp);
   if (!ok)
      return text_content("error: could not complete reminder (already terminal or missing)");
   char buf[128];
   snprintf(buf, sizeof(buf), "{\"id\":%lld,\"state\":\"completed\"}", (long long)id);
   return text_content(buf);
}

cJSON *tool_get_host(cJSON *args)
{
   cJSON *jn = cJSON_GetObjectItemCaseSensitive(args, "name");
   if (!cJSON_IsString(jn))
      return text_content("error: missing 'name' parameter");

   agent_config_t cfg;
   if (agent_load_config(&cfg) != 0 || !cfg.network.ssh_entry[0])
      return text_content("error: no network configuration found");

   for (int i = 0; i < cfg.network.host_count; i++)
   {
      agent_net_host_t *h = &cfg.network.hosts[i];
      if (strcasecmp(h->name, jn->valuestring) == 0)
      {
         char buf[512];
         if (h->port > 0)
            snprintf(buf, sizeof(buf), "Host: %s\nIP: %s\nPort: %d\nUser: %s\nDescription: %s",
                     h->name, h->ip, h->port, h->user, h->desc);
         else
            snprintf(buf, sizeof(buf), "Host: %s\nIP: %s\nUser: %s\nDescription: %s", h->name,
                     h->ip, h->user, h->desc);
         return text_content(buf);
      }
   }

   char buf[256];
   snprintf(buf, sizeof(buf), "Host '%s' not found. Use list_hosts to see all available hosts.",
            jn->valuestring);
   return text_content(buf);
}

cJSON *tool_list_hosts(void)
{
   agent_config_t cfg;
   if (agent_load_config(&cfg) != 0 || !cfg.network.ssh_entry[0])
      return text_content("No network configuration found.");

   char buf[16384];
   int pos = 0;
   agent_network_t *nw = &cfg.network;

   pos = mcp_appendf(buf, pos, (int)sizeof(buf), "SSH Entry: %s\n\n", nw->ssh_entry);

   if (nw->network_count > 0)
   {
      pos = mcp_appendf(buf, pos, (int)sizeof(buf), "Networks:\n");
      for (int i = 0; i < nw->network_count; i++)
         pos = mcp_appendf(buf, pos, (int)sizeof(buf), "  %-16s %-20s %s\n", nw->networks[i].name,
                           nw->networks[i].cidr, nw->networks[i].desc);
      pos = mcp_appendf(buf, pos, (int)sizeof(buf), "\n");
   }

   if (nw->host_count > 0)
   {
      pos = mcp_appendf(buf, pos, (int)sizeof(buf), "Hosts (%d):\n", nw->host_count);
      for (int i = 0; i < nw->host_count && pos < (int)sizeof(buf) - 256; i++)
      {
         agent_net_host_t *h = &nw->hosts[i];
         if (h->port > 0)
            pos = mcp_appendf(buf, pos, (int)sizeof(buf), "  %-20s %s:%d  %-8s %s\n", h->name,
                              h->ip, h->port, h->user, h->desc);
         else
            pos = mcp_appendf(buf, pos, (int)sizeof(buf), "  %-20s %-20s %-8s %s\n", h->name, h->ip,
                              h->user, h->desc);
      }
   }

   return text_content(buf);
}

/* Look one identifier up and append its section to `buf`. Split out of
 * smcp_tool_find_symbol so a batched call can loop it: resolving five symbols
 * cost five round trips, and a round trip re-sends the whole conversation
 * prefix. Returns the new write position, or -1 if the index lookup itself
 * failed (the caller decides whether that kills the batch). */
static int fs_append_one(const char *ident, const char *project, int all_projects, char *buf,
                         int pos, int cap)
{
   term_hit_t hits[20];
   int count = kb_client_index_find_scoped(project, all_projects, ident, hits, 20);
   if (count < 0)
   {
      /* Name the dependency that actually failed. "symbol index unavailable"
       * reads as "the kb's index is broken" and sent an investigation at a
       * healthy kb; a failed client-side auth or an unresolved scope produced
       * the identical string with nothing in the log to correct it. */
      aimee_log(LOG_WARN, "mcp.code_find",
                "index_find_scoped failed: status=%s project=%s all_projects=%d",
                kb_client_result_status_name(kb_client_last_result_status()),
                project ? project : "(none)", all_projects);
      return -1;
   }
   int matched = 0;
   for (int i = 0; i < count; i++)
      if (all_projects || !project || strcmp(hits[i].project, project) == 0)
         matched++;

   if (matched == 0)
      return mcp_appendf(buf, pos, cap, "No symbol found for '%s'%s%s%s\n", ident,
                         project ? " in project '" : "", project ? project : "",
                         project ? "'" : "");

   pos = mcp_appendf(buf, pos, cap, "Found %d match(es) for '%s':\n\n", matched, ident);
   for (int i = 0; i < count && pos < cap - 256; i++)
   {
      if (!all_projects && project && strcmp(hits[i].project, project) != 0)
         continue;
      /* Show the body span (line-line_end) when known, so a `file::symbol`
       * read can fetch exactly that range; fall back to the start line. */
      if (hits[i].line_end > hits[i].line)
         pos = mcp_appendf(buf, pos, cap, "- %s:%d-%d [%s] in project '%s'\n", hits[i].file_path,
                           hits[i].line, hits[i].line_end, hits[i].kind, hits[i].project);
      else
         pos = mcp_appendf(buf, pos, cap, "- %s:%d [%s] in project '%s'\n", hits[i].file_path,
                           hits[i].line, hits[i].kind, hits[i].project);
   }
   return pos;
}

cJSON *smcp_tool_find_symbol(cJSON *args)
{
   cJSON *jid = cJSON_GetObjectItemCaseSensitive(args, "identifier");
   cJSON *jids = cJSON_GetObjectItemCaseSensitive(args, "identifiers");
   int batch = cJSON_IsArray(jids) && cJSON_GetArraySize(jids) > 0;
   if (!batch && !cJSON_IsString(jid))
      return text_content("error: missing 'identifier' parameter");

   int all_projects = mcp_code_scope_all(args);
   if (all_projects < 0)
      return text_content("error: scope must be 'current' or 'all'");
   const char *project = mcp_code_project_from_args(args);
   if (!all_projects && !project)
      return text_content("error: no active project determined from cwd; pass 'project' or "
                          "scope='all' explicitly");

   /* One section per identifier, so the batch buffer scales with the request. */
   static const int FS_BUF = 16384;
   char *buf = calloc(1, (size_t)FS_BUF);
   if (!buf)
      return text_content("error: out of memory");
   int pos = 0;

   if (!batch)
   {
      pos = fs_append_one(jid->valuestring, project, all_projects, buf, pos, FS_BUF);
      if (pos < 0)
      {
         free(buf);
         return kb_last_result_content("code index lookup failed; see result_status for whether "
                                       "the knowledge service was unreachable, unauthorized, or "
                                       "the scope did not resolve");
      }
   }
   else
   {
      cJSON *it = NULL;
      int failed = 0;
      cJSON_ArrayForEach(it, jids)
      {
         if (!cJSON_IsString(it) || !it->valuestring[0])
            continue; /* skip the malformed entry; the rest of the batch still answers */
         if (pos >= FS_BUF - 512)
         {
            pos = mcp_appendf(buf, pos, FS_BUF, "\n(truncated: remaining identifiers omitted)\n");
            break;
         }
         int next = fs_append_one(it->valuestring, project, all_projects, buf, pos, FS_BUF);
         if (next < 0)
         {
            /* One lookup failing must not discard the ones that worked -- say so
             * against that identifier and keep going. */
            failed++;
            next = mcp_appendf(buf, pos, FS_BUF, "Lookup failed for '%s' (see server log)\n",
                               it->valuestring);
         }
         pos = next;
         pos = mcp_appendf(buf, pos, FS_BUF, "\n");
      }
      if (pos == 0)
         pos = mcp_appendf(buf, pos, FS_BUF, "No usable identifiers in 'identifiers'");
      (void)failed;
   }

   cJSON *out = text_content(buf);
   free(buf);
   return out;
}

cJSON *smcp_tool_search_docs(cJSON *args)
{
   cJSON *query = cJSON_GetObjectItemCaseSensitive(args, "query");
   cJSON *jmax = cJSON_GetObjectItemCaseSensitive(args, "max_results");
   if (!cJSON_IsString(query) || !query->valuestring[0])
      return text_content("error: missing 'query' parameter");

   int max_results = cJSON_IsNumber(jmax) ? jmax->valueint : 3;
   if (max_results < 1)
      max_results = 1;
   if (max_results > 8)
      max_results = 8;

   /* The kb owns the corpus and its embedder.  Only override that embedder when
    * the operator explicitly configured a command on this server; resolving an
    * unset value to the 384-dim builtin can mismatch a remote kb's corpus. */
   const char *embedding_command = config_embedder_command_field();
   /* "builtin" is also the resolver's fallback value on a thin server. It is
    * not evidence that the remote corpus was built with the 384-dim shim, so
    * leave selection to the KB just as we do for an empty field. */
   if (!embedding_command[0] || strcmp(embedding_command, "builtin") == 0)
      embedding_command = NULL;
   int all_projects = mcp_code_scope_all(args);
   if (all_projects < 0)
      return text_content("error: scope must be 'current' or 'all'");
   const char *project = mcp_code_project_from_args(args);
   if (!all_projects && !project)
      return text_content("error: no active project determined from cwd; pass 'project' or "
                          "scope='all' explicitly");
   char *envelope = kb_client_search_json_scoped_ex(project, all_projects, query->valuestring,
                                                    embedding_command, max_results, NULL, NULL);
   cJSON *response = envelope ? cJSON_Parse(envelope) : NULL;
   free(envelope);
   char *rendered = td_search_result_from_response(response, query->valuestring);
   cJSON_Delete(response);
   cJSON *content = text_content(rendered ? rendered : "error: knowledge search unavailable");
   free(rendered);
   return content;
}

cJSON *tool_preview_blast_radius(cJSON *args)
{
   cJSON *jproj = cJSON_GetObjectItemCaseSensitive(args, "project");
   cJSON *jpaths = cJSON_GetObjectItemCaseSensitive(args, "paths");
   int all_projects = mcp_code_scope_all(args);
   if (all_projects != 0)
      return text_content(all_projects < 0 ? "error: scope must be 'current'"
                                           : "error: blast preview requires one project");
   const char *project = cJSON_IsString(jproj) && jproj->valuestring[0]
                             ? jproj->valuestring
                             : mcp_code_project_from_args(args);
   if (!project || !cJSON_IsArray(jpaths))
      return text_content("error: missing 'paths' or active project; pass 'project' explicitly");

   int cnt = cJSON_GetArraySize(jpaths);
   if (cnt < 1 || cnt > 100)
      return text_content("error: paths must contain 1-100 entries");

   char *paths[100];
   for (int i = 0; i < cnt; i++)
   {
      cJSON *item = cJSON_GetArrayItem(jpaths, i);
      paths[i] = cJSON_IsString(item) ? item->valuestring : "";
   }

   char *json = kb_client_index_blast_radius_preview_json(project, paths, cnt);
   cJSON *content =
       json ? text_content(json) : kb_last_result_content("knowledge service unavailable");
   free(json);
   return content;
}

cJSON *tool_record_attempt(cJSON *args)
{
   cJSON *jap = cJSON_GetObjectItemCaseSensitive(args, "approach");
   cJSON *joc = cJSON_GetObjectItemCaseSensitive(args, "outcome");
   if (!cJSON_IsString(jap) || !cJSON_IsString(joc))
      return text_content("error: missing 'approach' or 'outcome' parameter");

   cJSON *jtc = cJSON_GetObjectItemCaseSensitive(args, "task_context");
   cJSON *jls = cJSON_GetObjectItemCaseSensitive(args, "lesson");

   cJSON *val = cJSON_CreateObject();
   cJSON_AddStringToObject(val, "task_context", cJSON_IsString(jtc) ? jtc->valuestring : "");
   cJSON_AddStringToObject(val, "approach", jap->valuestring);
   cJSON_AddStringToObject(val, "outcome", joc->valuestring);
   cJSON_AddStringToObject(val, "lesson", cJSON_IsString(jls) ? jls->valuestring : "");

   char *json_val = cJSON_PrintUnformatted(val);
   cJSON_Delete(val);
   if (!json_val)
      return text_content("error: failed to serialize attempt");

   char key[64];
   static int attempt_counter = 0;
   snprintf(key, sizeof(key), "attempt:%d", ++attempt_counter);

   const char *sid = session_id();
   int rc = db1_wm_set(sid, key, json_val, "attempt", 14400);
   free(json_val);

   char buf[128];
   if (rc == 0)
      snprintf(buf, sizeof(buf), "Recorded attempt as %s", key);
   else
      snprintf(buf, sizeof(buf), "error: failed to store attempt");
   return text_content(buf);
}

cJSON *tool_list_attempts(cJSON *args)
{
   cJSON *jf = cJSON_GetObjectItemCaseSensitive(args, "filter");
   const char *filter = cJSON_IsString(jf) ? jf->valuestring : NULL;

   const char *sid = session_id();
   wm_entry_t entries[WM_MAX_RESULTS];
   int count = db1_wm_list(sid, "attempt", entries, WM_MAX_RESULTS);

   char buf[8192];
   int pos = 0;

   if (count == 0)
      pos = mcp_appendf(buf, pos, (int)sizeof(buf), "No attempts recorded this session.");
   else
   {
      pos = mcp_appendf(buf, pos, (int)sizeof(buf), "Previous attempts (%d total):\n\n", count);
      for (int i = 0; i < count && pos < (int)sizeof(buf) - 256; i++)
      {
         cJSON *v = cJSON_Parse(entries[i].value);
         if (!v)
            continue;

         cJSON *jtc = cJSON_GetObjectItemCaseSensitive(v, "task_context");
         cJSON *jap = cJSON_GetObjectItemCaseSensitive(v, "approach");
         cJSON *joc = cJSON_GetObjectItemCaseSensitive(v, "outcome");
         cJSON *jls = cJSON_GetObjectItemCaseSensitive(v, "lesson");

         const char *tc = cJSON_IsString(jtc) ? jtc->valuestring : "";
         const char *ap = cJSON_IsString(jap) ? jap->valuestring : "";
         const char *oc = cJSON_IsString(joc) ? joc->valuestring : "";
         const char *ls = cJSON_IsString(jls) ? jls->valuestring : "";

         if (filter && filter[0] && !strstr(tc, filter) && !strstr(ap, filter))
         {
            cJSON_Delete(v);
            continue;
         }

         pos +=
             snprintf(buf + pos, sizeof(buf) - (size_t)pos,
                      "- Context: %s\n  Tried: %s\n  Result: %s\n  Lesson: %s\n\n", tc, ap, oc, ls);
         cJSON_Delete(v);
      }
   }

   return text_content(buf);
}

/* --- Workflow tool handler --- */

cJSON *tool_store_workflow(cJSON *args)
{
   cJSON *request = args ? cJSON_Duplicate(args, 1) : cJSON_CreateObject();
   if (!request)
      return text_content("error: workflow owner unavailable");
   while (cJSON_HasObjectItem(request, "mode"))
      cJSON_DeleteItemFromObjectCaseSensitive(request, "mode");
   while (cJSON_HasObjectItem(request, "session_id"))
      cJSON_DeleteItemFromObjectCaseSensitive(request, "session_id");
   cJSON_AddStringToObject(request, "mode", "explicit");
   cJSON_AddStringToObject(request, "session_id", session_id());
   cJSON *result = workflow_execute(request);
   cJSON_Delete(request);
   const cJSON *output = cJSON_GetObjectItemCaseSensitive(result, "output");
   cJSON *content = text_content(cJSON_IsString(output) ? output->valuestring
                                                        : "error: workflow owner unavailable");
   cJSON_Delete(result);
   return content;
}

/* --- Note tool handlers --- */

cJSON *smcp_tool_create_note(cJSON *args)
{
   cJSON *jt = cJSON_GetObjectItemCaseSensitive(args, "title");
   cJSON *jc = cJSON_GetObjectItemCaseSensitive(args, "content");
   if (!cJSON_IsString(jt) || !cJSON_IsString(jc))
      return text_content("error: missing 'title' and/or 'content' parameters");

   cJSON *jtg = cJSON_GetObjectItemCaseSensitive(args, "tags");
   const char *tags = cJSON_IsString(jtg) ? jtg->valuestring : NULL;

   /* Shared knowledge lives behind the knowledge service; aimee-server reaches it via RPC. */
   char *json = kb_client_note_create_json(jt->valuestring, jc->valuestring, tags, session_id());
   if (!json)
      return text_content("error: knowledge service unavailable for note create");

   /* Decode the response and render the human-readable summary the
    * existing tool contract returned. */
   cJSON *resp = cJSON_Parse(json);
   free(json);
   if (!resp)
      return text_content("error: invalid response from knowledge service");

   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (!cJSON_IsString(status) || strcmp(status->valuestring, "ok") != 0)
   {
      cJSON *msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
      char err[256];
      snprintf(err, sizeof(err), "error: failed to create note: %s",
               cJSON_IsString(msg) ? msg->valuestring : "unknown");
      cJSON_Delete(resp);
      return text_content(err);
   }
   cJSON *note = cJSON_GetObjectItemCaseSensitive(resp, "note");
   cJSON *title = note ? cJSON_GetObjectItemCaseSensitive(note, "title") : NULL;
   cJSON *slug = note ? cJSON_GetObjectItemCaseSensitive(note, "slug") : NULL;
   cJSON *id = note ? cJSON_GetObjectItemCaseSensitive(note, "id") : NULL;
   char buf[512];
   snprintf(buf, sizeof(buf), "Note saved: **%s** (slug: %s, id: %lld)",
            cJSON_IsString(title) ? title->valuestring : "",
            cJSON_IsString(slug) ? slug->valuestring : "",
            cJSON_IsNumber(id) ? (long long)id->valuedouble : 0LL);
   cJSON_Delete(resp);
   return text_content(buf);
}

static cJSON *render_notes_response(const char *json, const char *empty_msg, int include_content)
{
   if (!json)
      return text_content("error: knowledge service unavailable for notes");
   cJSON *resp = cJSON_Parse(json);
   if (!resp)
      return text_content("error: invalid response from knowledge service");
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (!cJSON_IsString(status) || strcmp(status->valuestring, "ok") != 0)
   {
      cJSON *msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
      char err[256];
      snprintf(err, sizeof(err), "error: %s",
               cJSON_IsString(msg) ? msg->valuestring : "notes lookup failed");
      cJSON_Delete(resp);
      return text_content(err);
   }
   cJSON *notes = cJSON_GetObjectItemCaseSensitive(resp, "notes");
   int count = cJSON_IsArray(notes) ? cJSON_GetArraySize(notes) : 0;
   char buf[8192];
   int pos = 0;
   if (count == 0)
      pos = mcp_appendf(buf, pos, (int)sizeof(buf), "%s", empty_msg);
   else
   {
      pos = mcp_appendf(buf, pos, (int)sizeof(buf),
                        include_content ? "Found %d note(s):\n\n" : "Investigation notes (%d):\n\n",
                        count);
      cJSON *n = NULL;
      cJSON_ArrayForEach(n, notes)
      {
         if (pos >= (int)sizeof(buf) - 1024)
            break;
         cJSON *t = cJSON_GetObjectItemCaseSensitive(n, "title");
         cJSON *tg = cJSON_GetObjectItemCaseSensitive(n, "tags");
         cJSON *u = cJSON_GetObjectItemCaseSensitive(n, "updated_at");
         cJSON *c = cJSON_GetObjectItemCaseSensitive(n, "content");
         const char *title = cJSON_IsString(t) ? t->valuestring : "";
         const char *tags = cJSON_IsString(tg) ? tg->valuestring : "";
         const char *updated = cJSON_IsString(u) ? u->valuestring : "";
         if (include_content)
         {
            const char *content = cJSON_IsString(c) ? c->valuestring : "";
            pos = mcp_appendf(buf, pos, (int)sizeof(buf),
                              "### %s\n*Tags: %s | Updated: %s*\n\n%s\n\n---\n\n", title, tags,
                              updated, content);
         }
         else
            pos = mcp_appendf(buf, pos, (int)sizeof(buf), "- **%s** [%s] (updated: %s)\n", title,
                              tags, updated);
      }
   }
   cJSON_Delete(resp);
   return text_content(buf);
}

cJSON *smcp_tool_list_notes(cJSON *args)
{
   cJSON *jtg = cJSON_GetObjectItemCaseSensitive(args, "tag");
   cJSON *jlm = cJSON_GetObjectItemCaseSensitive(args, "limit");
   const char *tag = cJSON_IsString(jtg) ? jtg->valuestring : NULL;
   int limit = cJSON_IsNumber(jlm) ? jlm->valueint : 20;

   char *json = kb_client_note_list_json(tag, limit);
   cJSON *out = render_notes_response(json, "No investigation notes found.", 0);
   free(json);
   return out;
}

cJSON *smcp_tool_search_notes(cJSON *args)
{
   cJSON *jq = cJSON_GetObjectItemCaseSensitive(args, "query");
   if (!cJSON_IsString(jq))
      return text_content("error: missing 'query' parameter");

   char *json = kb_client_note_search_json(jq->valuestring, 10);
   char empty[256];
   snprintf(empty, sizeof(empty), "No notes matching '%s'.", jq->valuestring);
   cJSON *out = render_notes_response(json, empty, 1);
   free(json);
   return out;
}

/* --- Coordinated job tools --- */

cJSON *tool_job_start(cJSON *args)
{
   cJSON *jp = cJSON_GetObjectItemCaseSensitive(args, "plan_id");
   if (!cJSON_IsNumber(jp))
      return text_content("error: missing 'plan_id' parameter");

   int plan_id = jp->valueint;
   cJSON *jmc = cJSON_GetObjectItemCaseSensitive(args, "max_concurrent");
   int max_concurrent = cJSON_IsNumber(jmc) ? jmc->valueint : DB1_COORD_DEFAULT_PAR;

   /* Load plan steps */
   plan_t plan;
   if (db1_execution_plan_get(plan_id, &plan) != 0)
      return text_content("error: plan not found");

   int job_id = db1_coord_job_create(plan_id, max_concurrent);
   if (job_id < 0)
      return text_content("error: failed to create job");
   if (server_coord_owner_save(job_id) != 0)
   {
      db1_coord_job_cancel(job_id);
      return text_content("error: failed to record the job's owner");
   }

   int added = 0;
   for (int i = 0; i < plan.step_count; i++)
   {
      if (db1_coord_job_add_task(job_id, plan.steps[i].id, "[]", "", NULL, "", "engineer") > 0)
         added++;
   }

   char buf[256];
   snprintf(buf, sizeof(buf), "Created job #%d from plan #%d: %d tasks, max %d concurrent", job_id,
            plan_id, added, max_concurrent);
   return text_content(buf);
}

cJSON *tool_job_status(cJSON *args)
{
   cJSON *jid = cJSON_GetObjectItemCaseSensitive(args, "job_id");
   if (!cJSON_IsNumber(jid))
      return text_content("error: missing 'job_id' parameter");
   int job_id = jid->valueint;
   db1_coord_job_t job;
   if (db1_coord_job_get(job_id, &job) != 0)
      return text_content("error: job not found");
   db1_coord_task_t tasks[DB1_COORD_MAX_TASKS];
   int count = db1_coord_job_list_tasks(job_id, tasks, DB1_COORD_MAX_TASKS);
   agent_config_t agent_cfg;
   agent_config_t *agent_cfg_ptr = NULL;
   memset(&agent_cfg, 0, sizeof(agent_cfg));
   if (agent_load_config(&agent_cfg) == 0)
      agent_cfg_ptr = &agent_cfg;
   delegate_economics_report_t econ;
   delegate_economics_build_report(&job, tasks, count, agent_cfg_ptr, &econ);
   delegate_patch_report_t patches;
   delegate_patch_coordinator_build_report(&job, tasks, count, &patches);
   char buf[8192];
   int pos = 0;
   pos = mcp_appendf(buf, pos, (int)sizeof(buf),
                     "Job #%d (plan #%d): **%s**\n\n"
                     "| Metric | Value |\n|---|---|\n"
                     "| Max concurrent | %d |\n| Total tasks | %d |\n| Done | %d |\n"
                     "| Running | %d |\n| Failed | %d |\n| Pending | %d |\n",
                     job.id, job.plan_id, job.status, job.max_concurrent, job.total_tasks,
                     job.done_tasks, job.running_tasks, job.failed_tasks,
                     job.total_tasks - job.done_tasks - job.failed_tasks - job.running_tasks);
   pos += snprintf(
       buf + pos, sizeof(buf) - (size_t)pos,
       "\n### Delegation report\n\n"
       "| Metric | Value |\n|---|---|\n"
       "| Cost model | %s |\n| Delegates | %d total, %d tier-0, %d tier-1, %d tier-2, %d tier-3, "
       "%d unknown |\n"
       "| Delegate tokens estimated | %d%s |\n| Supervisor prompt tokens estimated | %d |\n"
       "| Focused tests run by delegates | %d/%d |\n| Structured handoffs valid | %d/%d |\n"
       "| Invalid handoffs | %d |\n| Manual integration events | %d |\n"
       "| Reviewer blocking findings | %d |\n| Supervisor work remaining | %d decisions |\n"
       "| Verdict | %s |\n| Recommendation | %s |\n",
       econ.cost_model_label, econ.delegate_count, econ.tier_counts[0], econ.tier_counts[1],
       econ.tier_counts[2], econ.tier_counts[3], econ.unknown_tier_count,
       econ.delegate_tokens_estimated, econ.tokenized_delegate_results == 0 ? " (unavailable)" : "",
       econ.supervisor_prompt_tokens_estimated, econ.delegates_with_focused_tests,
       econ.delegate_count, econ.valid_handoffs, econ.handoff_count, econ.invalid_handoffs,
       econ.manual_integration_events, econ.reviewer_findings_blocking,
       econ.supervisor_actions_required, econ.verdict_label, econ.recommendation);
   char patch_brief[1024];
   pos = mcp_appendf(buf, pos, (int)sizeof(buf), "\n### Patch coordinator\n\n```text\n%s\n```\n",
                     delegate_patch_coordinator_brief(&patches, patch_brief, sizeof(patch_brief)));
   if (count > 0)
   {
      pos = mcp_appendf(buf, pos, (int)sizeof(buf),
                        "\n### Tasks\n\n| ID | Status | Patch | Delegate | Step | Files |\n"
                        "|---|---|---|---|---|---|\n");
      for (int i = 0; i < count && pos < (int)sizeof(buf) - 256; i++)
      {
         const char *patch = "-";
         if (i < patches.task_count && patches.tasks[i].patch_state[0])
            patch = patches.tasks[i].patch_state;
         pos = mcp_appendf(buf, pos, (int)sizeof(buf), "| %d | %s | %s | %s | %d | %s |\n",
                           tasks[i].id, tasks[i].status, patch,
                           tasks[i].claimed_by[0] ? tasks[i].claimed_by : "-", tasks[i].step_id,
                           (tasks[i].files[0] && strcmp(tasks[i].files, "[]") != 0) ? tasks[i].files
                                                                                    : "-");
      }
   }
   return text_content(buf);
}

static void conn_active_verify(server_conn_t *conn, const char *sid, int set)
{
   if (!conn || !sid || !sid[0])
      return;
   pthread_mutex_lock(&conn->mutex);
   if (set && !conn->closing)
      snprintf(conn->active_verify_session, sizeof(conn->active_verify_session), "%s", sid);
   else if (!set && strcmp(conn->active_verify_session, sid) == 0)
      conn->active_verify_session[0] = '\0';
   pthread_mutex_unlock(&conn->mutex);
}

/* The git MCP tools, in one table: handler + whether the op mutates the tree
 * (which gates it on a worktree/HEAD mismatch). Single source of truth — the
 * dispatch and the mutating-guard below both read it, so adding a git tool is
 * one row. git_verify is dispatched separately (it takes ctx + verify_sid). */
typedef cJSON *(*git_tool_fn)(cJSON *args);
static const struct
{
   const char *name;
   git_tool_fn fn;
   int mutating;
} git_tool_table[] = {
    {"git_status", handle_git_status, 0},
    {"git_commit", handle_git_commit, 1},
    {"git_push", handle_git_push, 1},
    {"git_branch", handle_git_branch, 0},
    {"git_log", handle_git_log, 0},
    {"git_diff_summary", handle_git_diff_summary, 0},
    {"git_pr", handle_git_pr, 1},
    {"git_actions", handle_git_actions, 1},
    {"git_pull", handle_git_pull, 1},
    {"git_clone", handle_git_clone, 0},
    {"git_stash", handle_git_stash, 0},
    {"git_tag", handle_git_tag, 0},
    {"git_fetch", handle_git_fetch, 0},
    {"git_reset", handle_git_reset, 1},
    {"git_restore", handle_git_restore, 1},
    {"git_issue", handle_git_issue, 0},
    {"git_merge", handle_git_merge, 1},
    {"git_rebase", handle_git_rebase, 1},
    {"git_cherry_pick", handle_git_cherry_pick, 1},
    {"git_revert", handle_git_revert, 1},
    {"git_sync", handle_git_sync, 1},
    {"git_add", handle_git_add, 1},
    {"git_switch", handle_git_switch, 0},
    {"git_checkout", handle_git_checkout, 1},
};

static cJSON *dispatch_git_tool_inner(server_ctx_t *ctx, server_conn_t *conn, const char *tool,
                                      cJSON *args, const char *sid)
{
   char verify_sid_buf[SERVER_SESSION_ID_MAX] = "";
   const char *verify_sid = sid;
   int is_verify = strcmp(tool, "git_verify") == 0;
   if (is_verify && (!verify_sid || !verify_sid[0]))
      snprintf(verify_sid_buf, sizeof(verify_sid_buf), "conn-%ld-%p",
               conn ? (long)conn->peer_pid : 0L, (void *)conn);
   if (verify_sid_buf[0])
      verify_sid = verify_sid_buf;
   if (is_verify)
      conn_active_verify(conn, verify_sid, 1);
   if (sid && sid[0])
      session_id_set_override(sid);

   /* Cross-repo GitHub Actions queries (repo= or url=) need no local checkout. */
   if (strcmp(tool, "git_actions") == 0 &&
       (cJSON_IsString(cJSON_GetObjectItemCaseSensitive(args, "repo")) ||
        cJSON_IsString(cJSON_GetObjectItemCaseSensitive(args, "url"))))
   {
      cJSON *unknown = mcp_git_refuse_unknown_args(tool, args);
      cJSON *res = unknown ? unknown : handle_git_actions(args);
      if (sid && sid[0])
         session_id_clear_override();
      return res;
   }

   /* Acquire using the registered client identity before replacing any path.
    * Resolving first loses the mirror's retained directory capability and makes
    * a failed reconstruction look like an ordinary server-local fallback.
    * Clone's path is a destination, not the source workspace identity. */
   cJSON *jpath = cJSON_GetObjectItemCaseSensitive(args, "path");
   cJSON *jcwd = cJSON_GetObjectItemCaseSensitive(args, "cwd");
   const char *path_arg = cJSON_IsString(jpath) ? jpath->valuestring : NULL;
   const char *cwd_arg = cJSON_IsString(jcwd) ? jcwd->valuestring : NULL;
   const char *git_target = workspace_turn_git_target(tool, path_arg, cwd_arg);
   int target_is_path = git_target && path_arg && git_target == path_arg;
   int clone_has_destination = strcmp(tool, "git_clone") == 0 && path_arg && path_arg[0];
   const char *git_target_key = target_is_path ? "path" : "cwd";
   workspace_turn_scope_t *workspace_scope = NULL;
   int workspace_bound = git_target ? workspace_turn_scope_begin(git_target, &workspace_scope) : 0;
   if (workspace_bound < 0)
   {
      if (is_verify)
         conn_active_verify(conn, verify_sid, 0);
      return text_content("error: cannot retain nested Git workspace context");
   }
   char mirror_target[MAX_PATH_LEN] = "";
   int mirror_target_authorized = 0;
   const char *resolved_workspace = workspace_bound > 0 ? workspace_turn_active_cwd() : NULL;
   if (resolved_workspace && resolved_workspace[0])
   {
      snprintf(mirror_target, sizeof mirror_target, "%s", resolved_workspace);
      cJSON *replacement = cJSON_CreateString(mirror_target);
      if (!replacement || !cJSON_ReplaceItemInObject(args, git_target_key, replacement))
      {
         cJSON_Delete(replacement);
         (void)workspace_turn_scope_end(workspace_scope);
         if (is_verify)
            conn_active_verify(conn, verify_sid, 0);
         return text_content("error: cannot retain reconstructed Git workspace path");
      }
      mirror_target_authorized = target_is_path;
      /* A reconstructed cwd is the selected source, never a hint below an old
       * session tracking file. Explicit path already has this behavior. */
      if (!target_is_path)
      {
         while (cJSON_HasObjectItem(args, "no_session_redirect"))
            cJSON_DeleteItemFromObjectCaseSensitive(args, "no_session_redirect");
         if (!cJSON_AddBoolToObject(args, "no_session_redirect", 1))
         {
            (void)workspace_turn_scope_end(workspace_scope);
            if (is_verify)
               conn_active_verify(conn, verify_sid, 0);
            return text_content("error: cannot retain reconstructed Git workspace routing");
         }
      }
   }

   char *mismatch_err = NULL;
   cJSON *resolve_args = args;
   if (clone_has_destination)
   {
      resolve_args = cJSON_Duplicate(args, 1);
      if (resolve_args)
         cJSON_DeleteItemFromObjectCaseSensitive(resolve_args, "path");
      else
         resolve_args = args;
   }
   int resolved = mcp_chdir_git_root_authorized(NULL, 0, resolve_args, &mismatch_err,
                                                mirror_target_authorized);
   if (resolve_args != args)
      cJSON_Delete(resolve_args);

   if (resolved < 0)
   {
      run_cmd_set_cwd(NULL);
      (void)workspace_turn_scope_end(workspace_scope);
      if (sid && sid[0])
         session_id_clear_override();
      if (is_verify)
         conn_active_verify(conn, verify_sid, 0);
      free(mismatch_err);
      if (resolved == -2)
         return text_content(
             "error: requested git path is outside the session checkout or unavailable through "
             "the registered workspace runner. The explicit path was not ignored; refusing to "
             "fall back to another checkout. Rebind/adopt that workspace, mount it into the "
             "Aimee session, or serve it as a detached workspace.");
      return text_content("error: session worktree is unavailable (chdir failed). Refusing to run "
                          "git operation on the main repository.");
   }
   /* A clone runs in its cwd, which is not a repository yet, so the resolver above
    * found no root there and left no directory bound. The command then reached
    * the detached runner with the server's own home as its directory
    * ("cd: /var/lib/aimee: No such file or directory") and cloned into whatever
    * directory the runner happened to start in (2026-10-27). */
   if (strcmp(tool, "git_clone") == 0 && mcp_git_bind_clone_cwd(args) < 0)
   {
      run_cmd_set_cwd(NULL);
      (void)workspace_turn_scope_end(workspace_scope);
      if (sid && sid[0])
         session_id_clear_override();
      free(mismatch_err);
      return text_content("error: clone cwd is outside every registered workspace; register it "
                          "first (`aimee workspace add <dir>`), or let `aimee git clone` do so");
   }
   /* Resolve the handler + mutating-ness from the one git-tool table. git_verify
    * is not in the table (different handler signature); it is dispatched below. */
   git_tool_fn git_fn = NULL;
   int is_mutating = 0;
   for (size_t i = 0; i < sizeof(git_tool_table) / sizeof(git_tool_table[0]); i++)
      if (strcmp(tool, git_tool_table[i].name) == 0)
      {
         git_fn = git_tool_table[i].fn;
         is_mutating = git_tool_table[i].mutating;
         break;
      }
   if (mismatch_err && is_mutating)
   {
      run_cmd_set_cwd(NULL);
      (void)workspace_turn_scope_end(workspace_scope);
      if (sid && sid[0])
         session_id_clear_override();
      cJSON *err_resp = text_content(mismatch_err);
      free(mismatch_err);
      return err_resp;
   }
   cJSON *content = NULL;

   if (strcmp(tool, "git_verify") == 0)
      content = handle_git_verify(ctx, args, verify_sid);
   else if (git_fn)
      content = git_fn(args);

   run_cmd_set_cwd(NULL);
   (void)workspace_turn_scope_end(workspace_scope);
   if (sid && sid[0])
      session_id_clear_override();
   if (is_verify)
      conn_active_verify(conn, verify_sid, 0);
   if (mismatch_err && content)
   {
      cJSON *item = cJSON_GetArrayItem(content, 0);
      if (item)
      {
         cJSON *text = cJSON_GetObjectItem(item, "text");
         if (text && cJSON_IsString(text))
         {
            char *new_text = malloc(strlen(mismatch_err) + strlen(text->valuestring) + 16);
            if (new_text)
            {
               sprintf(new_text, "%s\n\n%s", mismatch_err, text->valuestring);
               cJSON_ReplaceItemInObject(item, "text", cJSON_CreateString(new_text));
               free(new_text);
            }
         }
      }
      free(mismatch_err);
   }
   else if (mismatch_err)
   {
      free(mismatch_err);
   }

   return content;
}

/* Git resolution may temporarily replace legacy ownership context. Restore the
 * caller rather than assuming that this tool is the outermost request. */
static cJSON *dispatch_git_tool(server_ctx_t *ctx, server_conn_t *conn, const char *tool,
                                cJSON *args, const char *sid)
{
   /* Before any state changes: an argument the tool does not take is refused,
    * not ignored (a dropped --dry-run once pushed for real). */
   cJSON *refused = mcp_git_refuse_unknown_args(tool, args);
   if (refused)
      return refused;
   char previous_cwd[MAX_PATH_LEN], previous_session[128] = "";
   const char *cwd = run_cmd_get_cwd();
   snprintf(previous_cwd, sizeof previous_cwd, "%s", cwd ? cwd : "");
   int previous_override = session_id_override_active();
   if (previous_override)
      snprintf(previous_session, sizeof previous_session, "%s", session_id());
   int previous_worktree = mcp_git_get_worktree();
   /* sid can itself borrow the caller's TLS override, which resolution changes. */
   char *operation_session = sid ? strdup(sid) : NULL;
   if (sid && !operation_session)
      return text_content("error: cannot retain Git session context");
   cJSON *content = dispatch_git_tool_inner(ctx, conn, tool, args, operation_session);
   free(operation_session);
   run_cmd_set_cwd(previous_cwd[0] ? previous_cwd : NULL);
   mcp_git_set_worktree(previous_worktree);
   if (previous_override)
      session_id_set_override(previous_session);
   else
      session_id_clear_override();
   return content;
}

/* See mcp_git.h. The native agent surface's door into the git tools: one dispatch
 * path, so a delegate committing through git_commit gets byte-for-byte the same
 * chdir/worktree refusal, mutating-context guard, branch-ownership check and
 * attribution strip an external MCP client gets. Without a server pool, configured
 * verification uses its synchronous owner and the same session cancellation ledger. */
cJSON *mcp_git_run_tool(const char *tool, cJSON *args, const char *sid)
{
   if (!tool || !tool[0])
      return NULL;
   int known = strcmp(tool, "git_verify") == 0;
   for (size_t i = 0; i < sizeof(git_tool_table) / sizeof(git_tool_table[0]); i++)
      if (strcmp(tool, git_tool_table[i].name) == 0)
      {
         known = 1;
         break;
      }
   if (!known)
      return NULL;
   return dispatch_git_tool(NULL, NULL, tool, args, sid);
}

/* ── Discovery meta-tools (P2) ────────────────────────────────────────────────
 * find_tools / describe_tool introspect the FULL served catalog (unfiltered by
 * the presentation profile) so a lean tools/list loses no reach: the model can
 * discover any tool's name + schema and then call it by name. Read-only; they
 * return MCP `content` like any other content-producing tool. */
static cJSON *mcp_tool_find_tools(cJSON *args)
{
   cJSON *jq = cJSON_GetObjectItemCaseSensitive(args, "query");
   const char *q = cJSON_IsString(jq) ? jq->valuestring : NULL;
   int limit = 50;
   cJSON *jl = cJSON_GetObjectItemCaseSensitive(args, "limit");
   if (cJSON_IsNumber(jl) && jl->valueint > 0)
      limit = jl->valueint;

   cJSON *all = mcp_build_full_served_list();
   cJSON *result = cJSON_CreateObject();
   cJSON *matches = cJSON_AddArrayToObject(result, "tools");
   int shown = 0, total = 0;
   cJSON *t = NULL;
   cJSON_ArrayForEach(t, all)
   {
      cJSON *nm = cJSON_GetObjectItemCaseSensitive(t, "name");
      cJSON *ds = cJSON_GetObjectItemCaseSensitive(t, "description");
      const char *name = cJSON_IsString(nm) ? nm->valuestring : "";
      const char *desc = cJSON_IsString(ds) ? ds->valuestring : "";
      if (!mcp_tool_matches_query(t, q))
         continue;
      total++;
      if (shown >= limit)
         continue;
      cJSON *m = cJSON_CreateObject();
      cJSON_AddStringToObject(m, "name", name);
      cJSON_AddStringToObject(m, "description", desc);
      cJSON_AddItemToArray(matches, m);
      shown++;
   }
   cJSON_AddNumberToObject(result, "count", shown);
   cJSON_AddNumberToObject(result, "total", total);
   if (total > shown)
      cJSON_AddBoolToObject(result, "truncated", 1);
   cJSON_AddStringToObject(
       result, "hint",
       "Call describe_tool(name) for a tool's input schema, then call the tool by name.");
   cJSON_Delete(all);
   return json_result_content(result);
}

static cJSON *mcp_tool_describe_tool(cJSON *args)
{
   cJSON *jn = cJSON_GetObjectItemCaseSensitive(args, "name");
   if (!cJSON_IsString(jn) || !jn->valuestring[0])
      return text_content("error: describe_tool requires a 'name'");
   const char *want = jn->valuestring;

   cJSON *all = mcp_build_full_served_list();
   cJSON *found = NULL;
   cJSON *t = NULL;
   cJSON_ArrayForEach(t, all)
   {
      cJSON *nm = cJSON_GetObjectItemCaseSensitive(t, "name");
      if (cJSON_IsString(nm) && strcmp(nm->valuestring, want) == 0)
      {
         found = cJSON_Duplicate(t, 1);
         break;
      }
   }
   cJSON_Delete(all);
   if (!found)
   {
      char msg[160];
      snprintf(msg, sizeof(msg), "error: unknown tool '%s' (use find_tools to discover names)",
               want);
      return text_content(msg);
   }
   return json_result_content(found);
}

/* Idempotently register an MCP session in the server_sessions registry, tagged
 * client_type "mcp", so a session is locatable after a crash/restart -- matching
 * every other session entry seam (handle_hooks_session_start,
 * handle_session_create, chat_session_register). MCP sessions are pure tool calls
 * and never drive a chat turn, so the MCP request handlers are the only seam that
 * can log them; without this an MCP serve session left no findable record.
 * Best-effort: a NULL/empty/unsafe sid or a DB failure is a silent no-op and must
 * never fail the request. */
void mcp_session_register(server_conn_t *conn, const char *sid)
{
   if (!conn || !sid || !sid[0] || !is_safe_id(sid))
      return;
   db1_server_session_owner_t existing;
   if (db1_server_session_owner_get(sid, &existing) == 0)
      return; /* already registered */
   char principal[32];
   snprintf(principal, sizeof(principal), "uid:%d", (int)conn->peer_uid);
   (void)db1_server_session_create(sid, "mcp", principal);
}

/* Served tool-call outcome, thread-local so concurrent served calls do not clobber
 * each other. handle_mcp_call_inner sets the resolved tool and, at its
 * refusal/error return paths, a fixed verdict/reason enum; the wrapper emits one
 * "served" completion row. It is the SERVED-DISPATCH outcome (refused / bad tool /
 * dispatched) — a delegate's own deeper success/failure is audited where it runs. */
static __thread const char *g_served_verdict = "ok";
static __thread const char *g_served_reason = "";
static __thread char g_served_tool[96] = "";

static void served_outcome(const char *verdict, const char *reason)
{
   g_served_verdict = verdict;
   g_served_reason = reason;
}

/* Public setter so a sub-handler in another TU (delegate / roundtable / pipeline)
 * that admission-refuses or bad-args-rejects a served call — and sends its own
 * response, then returns to handle_mcp_call — can record the true verdict rather
 * than letting the wrapper default to ok=dispatched. It runs on the same thread as
 * handle_mcp_call, so it writes the same thread-local outcome. */
void server_mcp_served_outcome(const char *verdict, const char *reason)
{
   served_outcome(verdict, reason);
}

static int handle_mcp_call_inner(server_ctx_t *ctx, server_conn_t *conn, cJSON *req);

int handle_mcp_call(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   g_served_verdict = "ok";
   g_served_reason = "";
   g_served_tool[0] = '\0';

   int rc = handle_mcp_call_inner(ctx, conn, req);

   /* One served completion row per call: mode=served, the resolved tool, the
    * caller's session id, and the classified verdict/reason. Identity + enums
    * only — no argument or result content, never the raw error text. */
   cJSON *jsid = cJSON_GetObjectItemCaseSensitive(req, "session_id");
   const char *sid = (jsid && cJSON_IsString(jsid)) ? jsid->valuestring : NULL;
   agent_tool_completion_t o = {.actor = (sid && sid[0]) ? sid : "mcp-client",
                                .verdict = g_served_verdict,
                                .reason_code = g_served_reason,
                                .mode = "served"};
   agent_tools_emit_tool_completion(g_served_tool[0] ? g_served_tool : "?", &o);
   return rc;
}

int handle_get_help(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   if (!req || !cJSON_IsObject(req))
      return server_send_error(conn, "invalid help request", NULL);
   cJSON_DeleteItemFromObjectCaseSensitive(req, "tool");
   cJSON_AddStringToObject(req, "tool", "get_help");
   return handle_mcp_call(ctx, conn, req);
}

static int handle_mcp_call_inner(server_ctx_t *ctx, server_conn_t *conn, cJSON *req)
{
   cJSON *jtool = cJSON_GetObjectItemCaseSensitive(req, "tool");
   cJSON *jargs = cJSON_GetObjectItemCaseSensitive(req, "arguments");
   cJSON *jsid = cJSON_GetObjectItemCaseSensitive(req, "session_id");
   cJSON *jcwd = cJSON_GetObjectItemCaseSensitive(req, "cwd");
   const char *sid = (jsid && cJSON_IsString(jsid)) ? jsid->valuestring : NULL;

   /* Log this MCP session in server_sessions before dispatching the tool. */
   mcp_session_register(conn, sid);

   if (!cJSON_IsString(jtool))
   {
      served_outcome("error", "bad_args");
      return server_send_error(conn, "missing 'tool' parameter", NULL);
   }

   int owns_jargs = 0;
   if (!jargs)
   {
      jargs = cJSON_CreateObject();
      if (!jargs)
      {
         served_outcome("error", "internal");
         return server_send_error(conn, "out of memory", NULL);
      }
      owns_jargs = 1;
   }
   if (cJSON_IsString(jcwd) && jcwd->valuestring[0] && cJSON_IsObject(jargs) &&
       !cJSON_GetObjectItemCaseSensitive(jargs, "cwd"))
      cJSON_AddStringToObject(jargs, "cwd", jcwd->valuestring);
   server_mcp_inject_active_project(
       jargs, cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(jargs, "cwd")));

   const char *tool = jtool->valuestring;
   snprintf(g_served_tool, sizeof g_served_tool, "%s", tool); /* served audit identity */
   cJSON *content = NULL;
   cJSON *structured = NULL;

   /* Schema-bound MCP hosts cannot call tools omitted from tools/list even when
    * find_tools/describe_tool reveal their names and schemas. Resolve the
    * advertised call_tool bridge before family demux and every policy/dispatch
    * seam so the target tool receives the same authorization and audit path as
    * a directly advertised call. */
   {
      const char *target = NULL;
      cJSON *target_args = NULL;
      int bridged = mcp_call_tool_demux(tool, jargs, &target, &target_args);
      if (bridged < 0)
      {
         served_outcome("error", "bad_args");
         if (owns_jargs)
            cJSON_Delete(jargs);
         return server_send_error(
             conn, "call_tool requires a non-recursive 'name' and object 'arguments'", NULL);
      }
      if (bridged == 1)
      {
         tool = target;
         jargs = target_args;
         if (cJSON_IsString(jcwd) && jcwd->valuestring[0] &&
             !cJSON_GetObjectItemCaseSensitive(jargs, "cwd"))
            cJSON_AddStringToObject(jargs, "cwd", jcwd->valuestring);
         server_mcp_inject_active_project(
             jargs, cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(jargs, "cwd")));
         snprintf(g_served_tool, sizeof g_served_tool, "%s", tool);
      }
   }

   cJSON *requested_scope = cJSON_GetObjectItemCaseSensitive(jargs, "scope");
   if (cJSON_IsString(requested_scope) && strcmp(requested_scope->valuestring, "all") == 0 &&
       (!conn || (conn->capabilities & CAP_CROSS_SCOPE_READ) == 0))
   {
      served_outcome("refused", "cross_scope_forbidden");
      if (owns_jargs)
         cJSON_Delete(jargs);
      return server_send_error(conn, "forbidden: scope=all requires operator authority", NULL);
   }

   /* Family multiplex (P4): if `tool` is a collapsed family (pipeline/diagnose/
    * session/lsp/note/…), rewrite it to the legacy <family>_<command> name so all
    * downstream routing + capability gating runs unchanged. */
   char fam_tool[96];
   {
      int fd = mcp_family_demux(tool, jargs, fam_tool, sizeof(fam_tool));
      if (fd < 0)
      {
         char emsg[160];
         snprintf(emsg, sizeof(emsg), "%s requires a valid 'command' (see describe_tool)", tool);
         served_outcome("error", "bad_args");
         if (owns_jargs)
            cJSON_Delete(jargs);
         return server_send_error(conn, emsg, NULL);
      }
      if (fd == 1)
      {
         tool = fam_tool;
         snprintf(g_served_tool, sizeof g_served_tool, "%s", tool); /* expanded family name */
      }
   }

   /* Native SDK callbacks carry an isolated host-owned permission snapshot.
    * Admit the resolved callable, including call_tool -> family -> member, before
    * any early handler or gateway branch, then apply directive/execution policy.
    * Ordinary authenticated MCP clients keep their capability-based admission.
    * Effects/approvals remain separate. */
   if (agent_tools_scope_isolated())
   {
      char error[512];
      const char *reason = server_native_tool_admit(tool, jargs, sid, error, sizeof error);
      if (reason)
      {
         served_outcome("refused", reason);
         int rc = server_send_error(conn, error, NULL);
         if (owns_jargs)
            cJSON_Delete(jargs);
         return rc;
      }
   }

   /* S2 sub-slice 4: pre-delivery externalization guard at the tool-DISPATCH seam.
    * A bound enforced run whose gate.deliver has not passed may not call an
    * externalization primitive (pr.open/merge, push, egress, ...) regardless of tool
    * visibility -- this is the narrow run-state invariant behind the ingress surface
    * strip ("tool visibility alone is not a security boundary"). Default-OFF (dial
    * unset -> ALLOW); soft warns + allows; hard refuses. The decision is audited
    * inside the guard. Runs before every dispatch branch so it also covers the
    * workflow-tool and git_ externalization paths. */
   {
      char deny_msg[256] = "";
      if (wfe_mcp_toolcall_action(sid, tool, deny_msg, sizeof deny_msg) == WFE_TC_DENY)
      {
         served_outcome("refused", "policy");
         if (owns_jargs)
            cJSON_Delete(jargs);
         return server_send_error(conn,
                                  deny_msg[0] ? deny_msg
                                              : "refused: this action externalizes work before the "
                                                "review/delivery gate has passed",
                                  NULL);
      }
   }

   if (strcmp(tool, "delegate") == 0)
   {
      int rc = handle_mcp_delegate_call(ctx, conn, jargs, sid);
      if (owns_jargs)
         cJSON_Delete(jargs);
      return rc;
   }

   if (strcmp(tool, "delegate_status") == 0)
   {
      int rc = handle_delegate_status(ctx, conn, jargs);
      if (owns_jargs)
         cJSON_Delete(jargs);
      return rc;
   }

   if (strcmp(tool, "roundtable_review") == 0)
   {
      int rc = handle_mcp_roundtable_review(conn, jargs);
      if (owns_jargs)
         cJSON_Delete(jargs);
      return rc;
   }

   /* Roundtable authoring pipeline tools (first-class MCP citizens): route each
    * pipeline_* tool to its handler, which sends its own response on conn (like
    * roundtable_review/delegate). Capability is enforced against the matching
    * pipeline.* method (status/list = read; others = delegate; gate also needs an
    * operator principal inside the handler). MCP arg names mirror the method's. */
   if (strncmp(tool, "pipeline_", 9) == 0)
   {
      static const struct
      {
         const char *tool;
         const char *method;
         int (*fn)(server_ctx_t *, server_conn_t *, cJSON *);
      } pipeline_tools[] = {
          {"pipeline_start", "pipeline.start", handle_pipeline_start},
          {"pipeline_status", "pipeline.status", handle_pipeline_status},
          {"pipeline_list", "pipeline.list", handle_pipeline_list},
          {"pipeline_cancel", "pipeline.cancel", handle_pipeline_cancel},
          {"pipeline_resume", "pipeline.resume", handle_pipeline_resume},
          {"pipeline_advance", "pipeline.advance", handle_pipeline_advance},
          {"pipeline_gate", "pipeline.gate", handle_pipeline_gate},
      };
      for (size_t i = 0; i < sizeof(pipeline_tools) / sizeof(pipeline_tools[0]); i++)
      {
         if (strcmp(tool, pipeline_tools[i].tool) != 0)
            continue;
         uint32_t required = server_capability_for_method(pipeline_tools[i].method);
         if (required && conn && (conn->capabilities & required) == 0)
         {
            served_outcome("refused", "role");
            if (owns_jargs)
               cJSON_Delete(jargs);
            return server_send_error(conn, "forbidden: insufficient capabilities", NULL);
         }
         int rc = pipeline_tools[i].fn(ctx, conn, jargs);
         if (owns_jargs)
            cJSON_Delete(jargs);
         return rc;
      }
   }

   /* Discovery meta-tools (P2): pure introspection of the full catalog; set
    * content and fall through to the normal send path. */
   if (strcmp(tool, "find_tools") == 0)
      content = mcp_tool_find_tools(jargs);
   else if (strcmp(tool, "describe_tool") == 0)
      content = mcp_tool_describe_tool(jargs);

   struct mcp_call call = {ctx, conn, jargs, sid, tool, &structured};
   mcp_tool_handler_fn handler = content ? NULL : mcp_tool_lookup(tool);
   if (handler)
   {
      extern int agent_tool_source_scope_begin(agent_tool_source_scope_t * scope)
          __attribute__((weak));
      extern void agent_tool_source_scope_abort(agent_tool_source_scope_t * scope)
          __attribute__((weak));
      agent_tool_source_scope_t src_scope = {0};
      int scoped = agent_tool_source_scope_begin && agent_tool_source_scope_abort &&
                   agent_tool_source_scope_begin(&src_scope) == 0;
      content = handler(&call);
      if (scoped)
         agent_tool_source_scope_abort(&src_scope);
   }
   else if (server_mcp_is_ensemble_tool(tool))
   {
      int rc = server_mcp_handle_ensemble_tool(conn, tool, jargs, &content, &structured);
      if (rc != 0)
      {
         served_outcome("error", "tool_error");
         if (owns_jargs)
            cJSON_Delete(jargs);
         return rc;
      }
   }
   else if (strncmp(tool, "git_", 4) == 0)
   {
      content = dispatch_git_tool(ctx, conn, tool, jargs, sid);
   }
   if (!content)
   {
      cJSON *gateway_result = mcp_gateway_tool_dispatch(tool, jargs);
      if (gateway_result)
      {
         if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(gateway_result, "isError")))
            served_outcome("error", "tool_error");
         if (owns_jargs)
            cJSON_Delete(jargs);
         return server_send_ok(conn, gateway_result);
      }
   }
   if (!content)
      content = server_mcp_process_tool(tool, jargs);
   if (!content)
   {
      served_outcome("error", "unknown_tool");
      char errmsg[256];
      snprintf(errmsg, sizeof(errmsg), "unknown MCP tool: %s", tool);
      if (owns_jargs)
         cJSON_Delete(jargs);
      return server_send_error(conn, errmsg, NULL);
   }

   if (cJSON_IsArray(content))
   {
      extern int vault_content_resolve_text(const char *text, char **resolved)
          __attribute__((weak));
      if (vault_content_resolve_text)
      {
         cJSON *item = NULL;
         cJSON_ArrayForEach(item, content)
         {
            cJSON *txt = cJSON_GetObjectItemCaseSensitive(item, "text");
            if (cJSON_IsString(txt) && txt->valuestring && strstr(txt->valuestring, "[[vault:v1:"))
            {
               char *rep = NULL;
               if (vault_content_resolve_text(txt->valuestring, &rep) == 0 && rep)
               {
                  free(txt->valuestring);
                  txt->valuestring = rep;
               }
            }
         }
      }
   }

   int rc;
   if (structured)
      rc = send_mcp_result_structured(conn, content, structured);
   else
      rc = send_mcp_result(conn, content);
   if (owns_jargs)
      cJSON_Delete(jargs);
   return rc;
}
