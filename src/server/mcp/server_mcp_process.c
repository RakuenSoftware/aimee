/* server_mcp_process.c: MCP wrappers for background process tools and
 * dynamic bus-attached module group tools (e.g., `re`). */
#include "server_mcp_process.h"
#include "command_registry.h"
#include "headers/module_commands.h"
#include "mcp_reply.h"
#include "process_mgr.h"
#include "request_context.h"
#include "server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#pragma weak aimee_module_commands_refresh
#pragma weak aimee_command_count
#pragma weak aimee_command_at
#pragma weak aimee_command_find_method
#pragma weak aimee_module_commands_dispatch_raw_context
#pragma weak server_request_account
#pragma weak request_context_principal
#endif

static cJSON *server_mcp_module_group_tool(const char *tool, cJSON *args)
{
   if (!aimee_module_commands_refresh || !aimee_command_count || !aimee_command_at ||
       !aimee_command_find_method || !aimee_module_commands_dispatch_raw_context)
      return NULL;
   aimee_module_commands_refresh(2000);
   int is_mod_group = 0;
   for (size_t i = 0; i < aimee_command_count(); i++)
   {
      const aimee_command_t *c = aimee_command_at(i);
      if (c && (c->surfaces & AIMEE_SURFACE_MCP) && strcmp(c->group, tool) == 0)
      {
         is_mod_group = 1;
         break;
      }
   }
   if (!is_mod_group)
      return NULL;

   const char *verb = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "command"));
   if (!verb || !verb[0])
      verb = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "verb"));
   if (!verb || !verb[0])
   {
      char msg[256];
      snprintf(msg, sizeof(msg),
               "error: '%s' requires a 'command' parameter (use describe_tool('%s') for valid "
               "commands)",
               tool, tool);
      return mcp_text(msg);
   }

   char method[192];
   snprintf(method, sizeof(method), "%s.%s", tool, verb);
   const aimee_command_t *cmd = aimee_command_find_method(method);
   if (!cmd || !(cmd->surfaces & AIMEE_SURFACE_MCP))
   {
      char msg[256];
      snprintf(msg, sizeof(msg), "error: unknown command '%s' for tool '%s'", verb, tool);
      return mcp_text(msg);
   }

   cJSON *fwd_args = cJSON_IsObject(args) ? cJSON_Duplicate(args, 1) : cJSON_CreateObject();
   if (fwd_args)
   {
      cJSON_DeleteItemFromObjectCaseSensitive(fwd_args, "command");
      cJSON_DeleteItemFromObjectCaseSensitive(fwd_args, "verb");
   }
   const char *account = server_request_account ? server_request_account() : NULL;
   const char *principal = request_context_principal ? request_context_principal() : "";
   if (!account)
      account = "";
   if (!principal)
      principal = "";
   cJSON *mctx = cJSON_CreateObject();
   if (mctx)
   {
      cJSON_AddBoolToObject(mctx, "authenticated", account[0] || principal[0]);
      cJSON_AddBoolToObject(mctx, "user_authority", account[0] != 0);
      cJSON_AddStringToObject(mctx, "principal", account[0] ? account : principal);
      cJSON_AddStringToObject(mctx, "transport_identity", principal);
   }
   cJSON *mod_result = NULL;
   int dispatched = aimee_module_commands_dispatch_raw_context(method, fwd_args, mctx, &mod_result);
   cJSON_Delete(mctx);
   if (!dispatched && cmd->fn)
      mod_result = cmd->fn(fwd_args, cmd->ud);
   cJSON_Delete(fwd_args);
   if (!mod_result)
   {
      char msg[256];
      snprintf(msg, sizeof(msg), "error: module command '%s' failed", method);
      return mcp_text(msg);
   }
   char *rendered = cJSON_PrintUnformatted(mod_result);
   cJSON_Delete(mod_result);
   cJSON *out = mcp_text(rendered ? rendered : "{}");
   free(rendered);
   return out;
}

cJSON *server_mcp_process_tool(const char *tool, cJSON *args)
{
   if (!tool)
      return NULL;

   if (strcmp(tool, "run_background_process") == 0)
   {
      cJSON *cmd = cJSON_GetObjectItemCaseSensitive(args, "command");
      cJSON *cwd = cJSON_GetObjectItemCaseSensitive(args, "cwd");
      if (!cJSON_IsString(cmd) || !cmd->valuestring[0])
         return mcp_text("error: missing 'command' parameter");

      char errbuf[256] = "";
      const char *cwd_str = cJSON_IsString(cwd) ? cwd->valuestring : NULL;
      int id = proc_start(cmd->valuestring, cwd_str, errbuf, sizeof(errbuf));
      if (id < 0)
         return mcp_text(errbuf[0] ? errbuf : "error: proc_start failed");

      char out[64];
      snprintf(out, sizeof(out), "{\"id\":%d,\"status\":\"started\"}", id);
      return mcp_text(out);
   }

   if (strcmp(tool, "get_background_output") == 0)
   {
      cJSON *jid = cJSON_GetObjectItemCaseSensitive(args, "id");
      cJSON *jtail = cJSON_GetObjectItemCaseSensitive(args, "tail_lines");
      if (!cJSON_IsNumber(jid))
         return mcp_text("error: missing 'id' parameter");

      int tail = cJSON_IsNumber(jtail) ? jtail->valueint : 50;
      char *out = malloc(131072);
      if (!out)
         return mcp_text("error: out of memory");
      proc_get_output(jid->valueint, tail, out, 131072);
      cJSON *content = mcp_text(out);
      free(out);
      return content;
   }

   if (strcmp(tool, "kill_background_process") == 0)
   {
      cJSON *jid = cJSON_GetObjectItemCaseSensitive(args, "id");
      if (!cJSON_IsNumber(jid))
         return mcp_text("error: missing 'id' parameter");

      if (proc_kill(jid->valueint) == 0)
      {
         char out[64];
         snprintf(out, sizeof(out), "{\"id\":%d,\"status\":\"killed\"}", jid->valueint);
         return mcp_text(out);
      }

      char out[96];
      snprintf(out, sizeof(out), "error: process id %d not found or already exited", jid->valueint);
      return mcp_text(out);
   }

   if (strcmp(tool, "list_background_processes") == 0)
   {
      char *out = malloc(32768);
      if (!out)
         return mcp_text("[]");
      proc_list(out, 32768);
      cJSON *content = mcp_text(out);
      free(out);
      return content;
   }

   return server_mcp_module_group_tool(tool, args);
}
