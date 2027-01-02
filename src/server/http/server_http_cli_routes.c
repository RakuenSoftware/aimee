/* server_http_cli_routes.c: CLI command invocation, manifest, native tools,
 * and paired clients HTTP routes. Split from server_http_config_routes.c. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "server_http_internal.h"
#include "cli_command_defs.h"
#include "cli_dispatch_defs.h"
#include "cli_marshal_defs.h"
#include "cli_argspec_defs.h"
#include "../server_native_tools.h"
#include "../server_native_runtime_helpers.h"
#include "server_http.h"
#include "server.h"
#include "aimee_version.h"
#include "command_registry.h"
#include "config.h"
#include "dstr.h"
#include "headers/module_commands.h"
#include "headers/tls_buf.h"
#include "log.h"
#include "request_context.h"
#include "server_http_identity.h"
#include "util.h"
#include "cJSON.h"
#include <ctype.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* GET /v1/cli/manifest -- the method -> route map, read off the live registry.
 *
 * The thin client used to carry this map compiled in: 245 rows generated from
 * g_v1_routes by scripts/gen-cli-v1-routes.py, with a lint check diffing the
 * two. That kept the SOURCE TREE consistent with itself and could say nothing
 * about a deployed client against a deployed server, which is the only pairing
 * that exists at runtime. A client 324 commits behind its server could not
 * reach anything added in between and reported "has no /v1 route" --
 * indistinguishable from a typo. The static copy had also silently drifted: it
 * was missing workspace.mirror-sync, a route the server had all along.
 *
 * `op` is the method the client asks for. `async` marks rows whose POST returns
 * a run handle to poll rather than a final response -- the client must know
 * that to drive the request and cannot infer it from the path.
 *
 * RM_PREFIX rows are omitted: their path carries an inline {id} the client
 * substitutes, which is a different marshalling contract
 * (cli_v1_pathid_route_for_method). Rows with no `op` are not
 * method-addressable at all.
 */
/* POST /v1/commands/<group>.<verb> -- invoke a command from THE registry.
 *
 * Until this existed, aimee_command_register() had no consumer that could
 * actually CALL anything: neither aimee_command_find_method nor a command's own
 * handler had a production caller, so a registered command appeared in listings
 * and could not be invoked from any surface. That is worse than not appearing --
 * command_registry.h's whole point is that a listed capability is a reachable one.
 *
 * The body is the command's argument object, passed to its handler unchanged;
 * shaping it is the surface's job, not the handler's. */
static int emit_for_model_cli_error(const char *method_id, int http_status, const char *err_msg,
                                    char *resp, int cap)
{
   char group[96] = "";
   char verb[96] = "";
   if (method_id && method_id[0])
   {
      const char *dot = strchr(method_id, '.');
      if (dot)
      {
         size_t gl = (size_t)(dot - method_id);
         if (gl >= sizeof(group))
            gl = sizeof(group) - 1;
         memcpy(group, method_id, gl);
         group[gl] = '\0';
         snprintf(verb, sizeof(verb), "%s", dot + 1);
      }
      else
      {
         snprintf(group, sizeof(group), "%s", method_id);
      }
   }

   cJSON *commands = cli_command_defs_to_json();
   cJSON *dispatch = cli_dispatch_defs_to_json();
   cJSON *req = cJSON_CreateObject();
   int st = 502;
   cJSON *proj = (commands && dispatch && req)
                     ? server_native_tools_project(commands, dispatch, NULL, req,
                                                   aimee_command_registry_generation(),
                                                   server_capability_for_method, &st)
                     : NULL;
   cJSON *receipt = server_native_format_cli_error(
       group, verb, err_msg, proj ? cJSON_GetObjectItemCaseSensitive(proj, "commands") : NULL);
   cJSON_Delete(proj);
   cJSON_Delete(req);
   cJSON_Delete(dispatch);
   cJSON_Delete(commands);
   if (!receipt)
      return err_json(resp, cap, http_status, err_msg);
   char *wire = cJSON_PrintUnformatted(receipt);
   cJSON_Delete(receipt);
   if (!wire || (int)strlen(wire) >= cap)
   {
      free(wire);
      return err_json(resp, cap, http_status, err_msg);
   }
   snprintf(resp, (size_t)cap, "%s", wire);
   free(wire);
   return http_status;
}

static int is_positive_int_str(const char *s)
{
   if (!s || !s[0])
      return 0;
   for (const char *p = s; *p; p++)
   {
      if (*p < '0' || *p > '9')
         return 0;
   }
   return atoi(s) > 0;
}

/* Map CLI positional/flag `args` arrays (sent by aimee-native `aimee_cli`) onto
 * the named JSON fields expected by built-in `rh_dispatch_op` handlers. Existing
 * named fields on `req` always take precedence. */
static void normalize_builtin_command_args(const char *method, cJSON *req)
{
   if (!method || !req || !cJSON_IsObject(req))
      return;
   cJSON *jargs = cJSON_GetObjectItemCaseSensitive(req, "args");
   if (!cJSON_IsArray(jargs))
      return;

   const char *pos[32];
   int npos = 0;
   int n = cJSON_GetArraySize(jargs);
   for (int i = 0; i < n; i++)
   {
      cJSON *item = cJSON_GetArrayItem(jargs, i);
      if (!cJSON_IsString(item) || !item->valuestring)
         continue;
      const char *tok = item->valuestring;
      if (strcmp(tok, "--project") == 0 && i + 1 < n)
      {
         cJSON *v = cJSON_GetArrayItem(jargs, ++i);
         if (cJSON_IsString(v) && v->valuestring && v->valuestring[0] &&
             !cJSON_GetObjectItemCaseSensitive(req, "project"))
            cJSON_AddStringToObject(req, "project", v->valuestring);
         continue;
      }
      if (strcmp(tok, "--scope") == 0 && i + 1 < n)
      {
         cJSON *v = cJSON_GetArrayItem(jargs, ++i);
         if (cJSON_IsString(v) && v->valuestring && v->valuestring[0] &&
             !cJSON_GetObjectItemCaseSensitive(req, "scope"))
            cJSON_AddStringToObject(req, "scope", v->valuestring);
         continue;
      }
      if (strcmp(tok, "--cwd") == 0 && i + 1 < n)
      {
         cJSON *v = cJSON_GetArrayItem(jargs, ++i);
         if (cJSON_IsString(v) && v->valuestring && v->valuestring[0] &&
             !cJSON_GetObjectItemCaseSensitive(req, "cwd"))
            cJSON_AddStringToObject(req, "cwd", v->valuestring);
         continue;
      }
      if (strcmp(tok, "--json") == 0)
         continue;
      if (tok[0] == '-' && tok[1] == '-')
         continue;
      if (npos < 32)
         pos[npos++] = tok;
   }

   if (strcmp(method, "index.find") == 0)
   {
      if (npos >= 1 && !cJSON_GetObjectItemCaseSensitive(req, "identifier"))
         cJSON_AddStringToObject(req, "identifier", pos[0]);
   }
   else if (strcmp(method, "index.find_callers") == 0 || strcmp(method, "index.find_callees") == 0)
   {
      if (npos >= 1 && !cJSON_GetObjectItemCaseSensitive(req, "symbol"))
         cJSON_AddStringToObject(req, "symbol", pos[0]);
   }
   else if (strcmp(method, "index.structure") == 0 || strcmp(method, "index.blast_radius") == 0)
   {
      if (npos >= 2 && !cJSON_GetObjectItemCaseSensitive(req, "project") &&
          !cJSON_GetObjectItemCaseSensitive(req, "file_path"))
      {
         cJSON_AddStringToObject(req, "project", pos[0]);
         cJSON_AddStringToObject(req, "file_path", pos[1]);
      }
      else if (npos >= 1 && !cJSON_GetObjectItemCaseSensitive(req, "file_path"))
      {
         cJSON_AddStringToObject(req, "file_path", pos[0]);
      }
   }
   else if (strcmp(method, "index.span") == 0)
   {
      int fi = 0;
      if (npos >= 2 && !is_positive_int_str(pos[1]) &&
          !cJSON_GetObjectItemCaseSensitive(req, "project"))
      {
         cJSON_AddStringToObject(req, "project", pos[0]);
         fi = 1;
      }
      if (fi < npos && !cJSON_GetObjectItemCaseSensitive(req, "file_path"))
         cJSON_AddStringToObject(req, "file_path", pos[fi]);
      if (fi + 1 < npos && is_positive_int_str(pos[fi + 1]) &&
          !cJSON_GetObjectItemCaseSensitive(req, "line_start"))
         cJSON_AddNumberToObject(req, "line_start", atoi(pos[fi + 1]));
      if (fi + 2 < npos && is_positive_int_str(pos[fi + 2]) &&
          !cJSON_GetObjectItemCaseSensitive(req, "line_end"))
         cJSON_AddNumberToObject(req, "line_end", atoi(pos[fi + 2]));
   }
   else if (strcmp(method, "index.hybrid") == 0)
   {
      if (npos > 1 && !cJSON_GetObjectItemCaseSensitive(req, "queries"))
      {
         cJSON *arr = cJSON_AddArrayToObject(req, "queries");
         if (arr)
         {
            for (int i = 0; i < npos; i++)
               cJSON_AddItemToArray(arr, cJSON_CreateString(pos[i]));
         }
         cJSON_DeleteItemFromObjectCaseSensitive(req, "query");
      }
      else if (npos == 1 && !cJSON_GetObjectItemCaseSensitive(req, "query"))
      {
         cJSON_AddStringToObject(req, "query", pos[0]);
      }
   }
   else if (strcmp(method, "delegate.status") == 0)
   {
      if (npos == 1 && is_positive_int_str(pos[0]) &&
          !cJSON_GetObjectItemCaseSensitive(req, "job_id"))
      {
         cJSON_AddNumberToObject(req, "job_id", atoi(pos[0]));
      }
      else if (npos > 1 && !cJSON_GetObjectItemCaseSensitive(req, "job_ids"))
      {
         cJSON *arr = cJSON_AddArrayToObject(req, "job_ids");
         if (arr)
         {
            for (int i = 0; i < npos; i++)
            {
               if (is_positive_int_str(pos[i]))
                  cJSON_AddItemToArray(arr, cJSON_CreateNumber(atoi(pos[i])));
            }
         }
      }
   }
   else if (strcmp(method, "help.get") == 0)
   {
      if (!cJSON_GetObjectItemCaseSensitive(req, "arguments"))
      {
         cJSON *hargs = cJSON_AddObjectToObject(req, "arguments");
         if (hargs && npos > 0)
         {
            char topic[256] = "";
            size_t off = 0;
            for (int i = 0; i < npos && off + 2 < sizeof(topic); i++)
            {
               int w = snprintf(topic + off, sizeof(topic) - off, "%s%s", i ? " " : "", pos[i]);
               if (w > 0)
                  off += (size_t)w < sizeof(topic) - off ? (size_t)w : sizeof(topic) - off - 1;
            }
            cJSON_AddStringToObject(hargs, "topic", topic);
         }
      }
   }

   cJSON_DeleteItemFromObjectCaseSensitive(req, "args");
}

/* Match a short repo/project name (e.g. "aimee" or "project-zenogias") or a
 * remote client cwd (e.g. "/home/user/dev/aimee/.aimee/worktrees/<id>/main")
 * to a unique registered index project name (e.g. "rakuensoftware/aimee"). */
static int match_unique_index_project_json(const char *cand, const cJSON *projects, char *out,
                                           size_t out_cap)
{
   if (!cand || !cand[0] || !cJSON_IsArray(projects) || !out || out_cap == 0)
      return -1;
   /* 1. Exact project name match always wins. */
   const cJSON *item = NULL;
   cJSON_ArrayForEach(item, projects)
   {
      const cJSON *jn = cJSON_GetObjectItemCaseSensitive(item, "name");
      if (cJSON_IsString(jn) && jn->valuestring && strcmp(jn->valuestring, cand) == 0)
      {
         snprintf(out, out_cap, "%s", jn->valuestring);
         return 0;
      }
   }
   /* 2. Unique "/<cand>" repo-suffix match (case-insensitive). */
   size_t clen = strlen(cand);
   const char *matched_name = NULL;
   int matches = 0;
   cJSON_ArrayForEach(item, projects)
   {
      const cJSON *jn = cJSON_GetObjectItemCaseSensitive(item, "name");
      if (!cJSON_IsString(jn) || !jn->valuestring || !jn->valuestring[0])
         continue;
      const char *name = jn->valuestring;
      const char *slash = strrchr(name, '/');
      const char *repo = slash ? slash + 1 : name;
      if (strlen(repo) == clen && strcasecmp(repo, cand) == 0)
      {
         matched_name = name;
         matches++;
      }
   }
   if (matches == 1 && matched_name)
   {
      snprintf(out, out_cap, "%s", matched_name);
      return 0;
   }
   return -1;
}

static pthread_mutex_t g_index_projects_cache_mu = PTHREAD_MUTEX_INITIALIZER;
static cJSON *g_index_projects_cache = NULL;
static time_t g_index_projects_cache_at = 0;

static cJSON *get_cached_index_projects(void)
{
   time_t now = time(NULL);
   pthread_mutex_lock(&g_index_projects_cache_mu);
   if (g_index_projects_cache && now - g_index_projects_cache_at < 60)
   {
      cJSON *copy = cJSON_Duplicate(g_index_projects_cache, 1);
      pthread_mutex_unlock(&g_index_projects_cache_mu);
      return copy;
   }
   pthread_mutex_unlock(&g_index_projects_cache_mu);

   aimee_tls_buf_slot_t *list_slot = NULL;
   char *list_buf = aimee_tls_buf_acquire(SHTTP_RESP_MAX, &list_slot);
   if (!list_buf)
      return NULL;
   list_buf[0] = '\0';
   static const char list_req[] = "{\"method\":\"index.list\"}";
   int lrc = loopback_rpc(list_req, (int)(sizeof(list_req) - 1), list_buf, SHTTP_RESP_MAX,
                          g_rpc_conn_caps);
   size_t list_len = strlen(list_buf);
   cJSON *list_resp = (lrc >= 200 && lrc < 300 && list_len > 0) ? cJSON_Parse(list_buf) : NULL;
   aimee_tls_buf_release(list_slot, list_buf, list_len + 1);
   cJSON *projects =
       list_resp ? cJSON_DetachItemFromObjectCaseSensitive(list_resp, "projects") : NULL;
   cJSON_Delete(list_resp);
   if (!cJSON_IsArray(projects) || cJSON_GetArraySize(projects) <= 0)
   {
      cJSON_Delete(projects);
      return NULL;
   }

   pthread_mutex_lock(&g_index_projects_cache_mu);
   cJSON_Delete(g_index_projects_cache);
   g_index_projects_cache = cJSON_Duplicate(projects, 1);
   g_index_projects_cache_at = time(NULL);
   pthread_mutex_unlock(&g_index_projects_cache_mu);
   return projects;
}

static void resolve_builtin_index_project(cJSON *req)
{
   if (!req || !cJSON_IsObject(req))
      return;
   const cJSON *jproj = cJSON_GetObjectItemCaseSensitive(req, "project");
   const cJSON *jcwd = cJSON_GetObjectItemCaseSensitive(req, "cwd");
   const char *proj = (cJSON_IsString(jproj) && jproj->valuestring) ? jproj->valuestring : "";
   const char *cwd = (cJSON_IsString(jcwd) && jcwd->valuestring) ? jcwd->valuestring : "";
   if (!proj[0] && !cwd[0])
      return;

   cJSON *projects = get_cached_index_projects();
   if (!projects)
      return;

   char resolved[MAX_PATH_LEN] = "";
   if (proj[0] && match_unique_index_project_json(proj, projects, resolved, sizeof(resolved)) == 0)
   {
      if (strcmp(proj, resolved) != 0)
         cJSON_ReplaceItemInObjectCaseSensitive(req, "project", cJSON_CreateString(resolved));
      cJSON_Delete(projects);
      return;
   }

   /* Walk cwd components from leaf to root so worktree paths like
    * /home/user/dev/aimee/.aimee/worktrees/<id>/main match "rakuensoftware/aimee". */
   if (cwd[0])
   {
      char pathbuf[MAX_PATH_LEN];
      snprintf(pathbuf, sizeof(pathbuf), "%s", cwd);
      /* Strip "/.aimee/worktrees/..." if present so the repo directory is the leaf. */
      char *wt = strstr(pathbuf, "/.aimee/worktrees/");
      if (wt)
         *wt = '\0';
      size_t plen = strlen(pathbuf);
      while (plen > 1 && pathbuf[plen - 1] == '/')
         pathbuf[--plen] = '\0';
      while (plen > 0)
      {
         char *slash = strrchr(pathbuf, '/');
         const char *seg = slash ? slash + 1 : pathbuf;
         if (seg[0] &&
             match_unique_index_project_json(seg, projects, resolved, sizeof(resolved)) == 0)
         {
            cJSON_DeleteItemFromObjectCaseSensitive(req, "project");
            cJSON_AddStringToObject(req, "project", resolved);
            cJSON_Delete(projects);
            return;
         }
         if (!slash)
            break;
         *slash = '\0';
         plen = (size_t)(slash - pathbuf);
      }
   }
   cJSON_Delete(projects);
}

/* Fallback for built-in synchronous dispatch-backed commands (`g_v1_routes` rows
 * routed via `rh_dispatch_op`, such as `index.find`, `index.structure`, `index.span`,
 * `index.hybrid`, `index.find_callers`, `index.blast_radius`, `delegate.status`,
 * `help.get`). Returns HTTP status >= 200 when handled, or -1 if not a built-in op. */
static int invoke_builtin_command(const char *method, const cJSON *args, int for_model,
                                  int max_result_tokens, char *resp, int cap)
{
   const http_route_t *matched = NULL;
   for (int i = 0; g_v1_routes[i].verb; i++)
   {
      const http_route_t *e = &g_v1_routes[i];
      if (e->kind == RM_EXACT && e->handler == rh_dispatch_op && e->op &&
          strcmp(e->op, method) == 0)
      {
         matched = e;
         break;
      }
   }
   if (!matched)
      return -1;

   uint32_t need = matched->caps ? matched->caps : server_capability_for_method(method);
   if (need && (g_rpc_conn_caps & need) != need)
      return for_model ? emit_for_model_cli_error(method, 403, "forbidden", resp, cap)
                       : err_json(resp, cap, 403, "forbidden");

   cJSON *req = (args && cJSON_IsObject(args)) ? cJSON_Duplicate(args, 1) : cJSON_CreateObject();
   if (!req)
      return err_json(resp, cap, 500, "out of memory");
   normalize_builtin_command_args(method, req);
   if (strncmp(method, "index.", 6) == 0)
      resolve_builtin_index_project(req);
   cJSON_DeleteItemFromObjectCaseSensitive(req, "method");
   cJSON_AddStringToObject(req, "method", method);

   char *line = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!line)
      return err_json(resp, cap, 500, "out of memory");

   aimee_tls_buf_slot_t *rpc_slot = NULL;
   char *rpc_buf = aimee_tls_buf_acquire(SHTTP_RESP_MAX, &rpc_slot);
   if (!rpc_buf)
   {
      free(line);
      return err_json(resp, cap, 500, "out of memory");
   }
   rpc_buf[0] = '\0';
   int rc = loopback_rpc(line, (int)strlen(line), rpc_buf, SHTTP_RESP_MAX, g_rpc_conn_caps);
   free(line);

   size_t rpc_len = strlen(rpc_buf);
   cJSON *parsed = rpc_len > 0 ? cJSON_Parse(rpc_buf) : NULL;
   aimee_tls_buf_release(rpc_slot, rpc_buf, rpc_len + 1);
   if (!parsed)
      return for_model
                 ? emit_for_model_cli_error(method, rc >= 400 ? rc : 502,
                                            "built-in command returned invalid response", resp, cap)
                 : err_json(resp, cap, rc >= 400 ? rc : 502,
                            "built-in command returned invalid response");

   const cJSON *jst = cJSON_GetObjectItemCaseSensitive(parsed, "status");
   int is_err = (rc >= 400) || (cJSON_IsString(jst) && strcmp(jst->valuestring, "error") == 0);
   if (is_err)
   {
      const cJSON *jmsg = cJSON_GetObjectItemCaseSensitive(parsed, "message");
      if (!cJSON_IsString(jmsg))
         jmsg = cJSON_GetObjectItemCaseSensitive(parsed, "error");
      const char *msg = (cJSON_IsString(jmsg) && jmsg->valuestring && jmsg->valuestring[0])
                            ? jmsg->valuestring
                            : "built-in command failed";
      int st = rc >= 400 ? rc : 400;
      int out_rc = for_model ? emit_for_model_cli_error(method, st, msg, resp, cap)
                             : err_json(resp, cap, st, msg);
      cJSON_Delete(parsed);
      return out_rc;
   }

   int truncated = 0;
   if (for_model)
   {
      cJSON *shaped = server_native_shape_tool_output(parsed, max_result_tokens, &truncated);
      cJSON_Delete(parsed);
      parsed = shaped;
      if (!parsed)
         return err_json(resp, cap, 500, "out of memory");
   }

   cJSON *root = cJSON_CreateObject();
   if (!root)
   {
      cJSON_Delete(parsed);
      return err_json(resp, cap, 500, "out of memory");
   }
   cJSON_AddStringToObject(root, "status", "ok");
   if (for_model)
      cJSON_AddBoolToObject(root, "truncated", truncated);
   cJSON_AddItemToObject(root, "result", parsed);
   return emit(resp, cap, root);
}

int rh_command_invoke(const route_req_t *rq, char *resp, int cap)
{
   if (!rq->id || !rq->id[0])
      return err_json(resp, cap, 400, "missing command method");

   cJSON *args = NULL;
   int for_model = 0;
   int max_result_tokens = AIMEE_NATIVE_RESULT_DEFAULT_MAX_TOKENS;
   if (rq->body && rq->body_len > 0)
   {
      args = cJSON_ParseWithLength(rq->body, (size_t)rq->body_len);
      if (!args)
         return err_json(resp, cap, 400, "invalid JSON body");
      if (cJSON_IsObject(args))
      {
         cJSON *jfm = cJSON_GetObjectItemCaseSensitive(args, "for_model");
         if (cJSON_IsTrue(jfm))
            for_model = 1;
         cJSON *jmt = cJSON_GetObjectItemCaseSensitive(args, "max_result_tokens");
         if (cJSON_IsNumber(jmt) && jmt->valuedouble >= 16.0 && jmt->valuedouble <= 8192.0)
            max_result_tokens = (int)jmt->valuedouble;
         cJSON_DeleteItemFromObjectCaseSensitive(args, "for_model");
         cJSON_DeleteItemFromObjectCaseSensitive(args, "max_result_tokens");
      }
   }

   /* A plugin instance may have attached since the last refresh; converge before
    * deciding a command does not exist. */
   aimee_module_commands_refresh(2000);

   const aimee_command_t *cmd = aimee_command_find_method(rq->id);
   if (!cmd || !cmd->fn)
   {
      int builtin_rc =
          invoke_builtin_command(rq->id, args, for_model, max_result_tokens, resp, cap);
      cJSON_Delete(args);
      if (builtin_rc >= 0)
         return builtin_rc;
      return for_model ? emit_for_model_cli_error(rq->id, 404, "no such command", resp, cap)
                       : err_json(resp, cap, 404, "no such command");
   }
   if (!(cmd->surfaces & AIMEE_SURFACE_RPC))
   {
      cJSON_Delete(args);
      return for_model ? emit_for_model_cli_error(rq->id, 404, "command is not on the RPC surface",
                                                  resp, cap)
                       : err_json(resp, cap, 404, "command is not on the RPC surface");
   }

   const char *account = server_request_account();
   const char *principal = request_context_principal();
   if (!account)
      account = "";
   cJSON *context = cJSON_CreateObject();
   if (!context)
   {
      cJSON_Delete(args);
      return err_json(resp, cap, 500, "out of memory");
   }
   cJSON_AddBoolToObject(context, "authenticated", account[0] || principal[0]);
   cJSON_AddBoolToObject(context, "user_authority", account[0] != 0);
   cJSON_AddStringToObject(context, "principal", account[0] ? account : principal);
   cJSON_AddStringToObject(context, "transport_identity", principal);
   cJSON *result = NULL;
   int dispatched = aimee_module_commands_dispatch_raw_context(rq->id, args, context, &result);
   cJSON_Delete(context);
   if (!dispatched)
      result = cmd->fn(args, cmd->ud);
   cJSON_Delete(args);
   if (!result)
      return for_model ? emit_for_model_cli_error(rq->id, 502, "command handler failed", resp, cap)
                       : err_json(resp, cap, 502, "command handler failed");

   int truncated = 0;
   if (for_model)
   {
      cJSON *shaped = server_native_shape_tool_output(result, max_result_tokens, &truncated);
      cJSON_Delete(result);
      result = shaped;
      if (!result)
         return err_json(resp, cap, 500, "out of memory");
   }

   cJSON *root = cJSON_CreateObject();
   if (!root)
   {
      cJSON_Delete(result);
      return err_json(resp, cap, 500, "out of memory");
   }
   cJSON_AddStringToObject(root, "status", "ok");
   if (for_model)
      cJSON_AddBoolToObject(root, "truncated", truncated);
   cJSON_AddItemToObject(root, "result", result);
   return emit(resp, cap, root);
}

int rh_cli_manifest(const route_req_t *rq, char *resp, int cap)
{
   (void)rq;
   cJSON *root = cJSON_CreateObject();
   cJSON *routes = cJSON_CreateArray();
   if (!root || !routes)
   {
      cJSON_Delete(root);
      cJSON_Delete(routes);
      return err_json(resp, cap, 500, "out of memory");
   }
   for (int i = 0; g_v1_routes[i].verb; i++)
   {
      const http_route_t *e = &g_v1_routes[i];
      if (!e->op || !e->op[0] || e->kind != RM_EXACT)
         continue;
      if (e->handler != rh_dispatch_op && e->handler != rh_dispatch_op_async)
         continue;
      cJSON *row = cJSON_CreateObject();
      if (!row)
         continue;
      cJSON_AddStringToObject(row, "op", e->op);
      cJSON_AddStringToObject(row, "verb", e->verb);
      cJSON_AddStringToObject(row, "path", e->path);
      if (e->handler == rh_dispatch_op_async)
         cJSON_AddBoolToObject(row, "async", 1);
      cJSON_AddItemToArray(routes, row);
   }
   /* Commands a MODULE declared, which no compiled route table can know.
    *
    * A plugin module hosts one MCP server or pluggy plugin and declares its
    * tools over the bus; those commands exist only while that instance is
    * attached, so they cannot come from g_v1_routes. Refreshing here rather
    * than at boot is what lets an instance that started after the daemon show
    * up without a restart -- the TTL keeps that from costing a bus round trip
    * per attached instance on every request.
    *
    * They are added to the SAME `routes` array on purpose: a client already
    * knows how to read it, and the whole point of the command registry is that
    * one declaration reaches every surface. A dynamic row that collides with a
    * static one is skipped, so a plugin can never shadow a built-in route. */
   aimee_module_commands_refresh(2000);
   for (size_t i = 0; i < aimee_command_count(); i++)
   {
      const aimee_command_t *c = aimee_command_at(i);
      if (!c || !(c->surfaces & AIMEE_SURFACE_RPC))
         continue;
      char op[192];
      snprintf(op, sizeof op, "%s.%s", c->group, c->verb);
      int shadowed = 0;
      cJSON *existing = NULL;
      cJSON_ArrayForEach(existing, routes)
      {
         const cJSON *existing_op = cJSON_GetObjectItemCaseSensitive(existing, "op");
         if (cJSON_IsString(existing_op) && strcmp(existing_op->valuestring, op) == 0)
         {
            shadowed = 1;
            break;
         }
      }
      if (shadowed)
         continue;
      cJSON *row = cJSON_CreateObject();
      if (!row)
         continue;
      cJSON_AddStringToObject(row, "op", op);
      cJSON_AddStringToObject(row, "verb", "POST");
      /* The FULL path, not the prefix. An earlier draft advertised the bare
       * "/v1/commands/" here, which is a route no client can reach -- exactly
       * the "listed but unroutable" failure the registry exists to remove. */
      char path[224];
      snprintf(path, sizeof path, "/v1/commands/%s", op);
      cJSON_AddStringToObject(row, "path", path);
      cJSON_AddBoolToObject(row, "module", 1);
      if (c->summary && c->summary[0])
         cJSON_AddStringToObject(row, "summary", c->summary);
      cJSON_AddItemToArray(routes, row);
   }

   /* Bumped only when the SHAPE of this document changes. A client that does
    * not recognise the version must say so rather than guess at the rows. */
   cJSON_AddNumberToObject(root, "manifest_version", 1);
   cJSON_AddStringToObject(root, "server_version", AIMEE_VERSION);
   cJSON_AddItemToObject(root, "routes", routes);
   /* The catalogue a human is shown. `routes` says how to ADDRESS a method;
    * this says what exists and what it is for. Both answer "what can I do?",
    * so both ride one document and one round trip. Absent rather than empty if
    * it cannot be built: a client that gets no catalogue falls back to its
    * bootstrap list and says so, which beats rendering an empty command list as
    * though the server had none. */
   cJSON *commands = cli_command_defs_to_json();
   if (commands)
   {
      /* Include module-declared CLI command groups (e.g., `re`) so `aimee --help`
       * and `aimee <group> --help` surface attached optional/plugin modules. */
      for (size_t i = 0; i < aimee_command_count(); i++)
      {
         const aimee_command_t *c = aimee_command_at(i);
         if (!c || !(c->surfaces & AIMEE_SURFACE_CLI) || !c->group || !c->group[0])
            continue;
         int seen = 0;
         cJSON *existing = NULL;
         cJSON_ArrayForEach(existing, commands)
         {
            const cJSON *nm = cJSON_GetObjectItemCaseSensitive(existing, "name");
            if (cJSON_IsString(nm) && strcmp(nm->valuestring, c->group) == 0)
            {
               seen = 1;
               break;
            }
         }
         if (seen)
            continue;
         dstr_t subs;
         dstr_init(&subs);
         for (size_t j = 0; j < aimee_command_count(); j++)
         {
            const aimee_command_t *v = aimee_command_at(j);
            if (!v || !(v->surfaces & AIMEE_SURFACE_CLI) || strcmp(v->group, c->group) != 0)
               continue;
            dstr_appendf(&subs, "  %-16s %s\n", v->verb, v->summary ? v->summary : "");
         }
         cJSON *row = cJSON_CreateObject();
         if (row)
         {
            cJSON_AddStringToObject(row, "name", c->group);
            cJSON_AddStringToObject(
                row, "summary",
                strcmp(c->group, "re") == 0
                    ? "Reverse engineering (read-only static binary/archive/model inspection)"
                    : (c->summary ? c->summary : "Module commands"));
            cJSON_AddStringToObject(row, "tier", "advanced");
            if (subs.data && subs.len > 0)
               cJSON_AddStringToObject(row, "subcommands", subs.data);
            cJSON_AddItemToArray(commands, row);
         }
         dstr_free(&subs);
      }
      cJSON_AddItemToObject(root, "commands", commands);
   }
   /* How the words a user types become a method. `routes` says how to ADDRESS a
    * method and `commands` says what exists; without this the client can render
    * a new command in help and still not be able to invoke it. */
   cJSON *dispatch = cli_dispatch_defs_to_json();
   if (dispatch)
   {
      for (size_t i = 0; i < aimee_command_count(); i++)
      {
         const aimee_command_t *c = aimee_command_at(i);
         if (!c || !(c->surfaces & AIMEE_SURFACE_CLI) || !c->group || !c->group[0] || !c->verb ||
             !c->verb[0])
            continue;
         int shadowed = 0;
         cJSON *existing = NULL;
         cJSON_ArrayForEach(existing, dispatch)
         {
            const cJSON *ec = cJSON_GetObjectItemCaseSensitive(existing, "cmd");
            const cJSON *es = cJSON_GetObjectItemCaseSensitive(existing, "sub");
            if (cJSON_IsString(ec) && strcmp(ec->valuestring, c->group) == 0 &&
                cJSON_IsString(es) && strcmp(es->valuestring, c->verb) == 0)
            {
               shadowed = 1;
               break;
            }
         }
         if (shadowed)
            continue;
         char method[192];
         snprintf(method, sizeof(method), "%s.%s", c->group, c->verb);
         cJSON *row = cJSON_CreateObject();
         if (row)
         {
            cJSON_AddStringToObject(row, "cmd", c->group);
            cJSON_AddStringToObject(row, "sub", c->verb);
            cJSON_AddStringToObject(row, "method", method);
            cJSON_AddNumberToObject(row, "timeout_ms", 60000);
            cJSON_AddItemToArray(dispatch, row);
         }
      }
      cJSON_AddItemToObject(root, "dispatch", dispatch);
   }
   /* The last link: a client that knows a command exists, how to address it and
    * how to reach it still refuses to send anything unless it knows what body
    * to build. "Takes no arguments" is the part of that which is pure data;
    * the argument specs are the part that describes how words become fields.
    * Both are `marshal` rows — one list, distinguished by whether `args` is
    * the string "none" or an object — so a client reads one thing rather than
    * learning where to look for each kind. */
   cJSON *marshal = cli_marshal_defs_to_json();
   if (marshal)
   {
      cJSON *specs = cli_argspec_defs_to_json();
      /* Detached one at a time rather than moved wholesale: cJSON has no
       * splice, and re-parenting the array's children by hand is how lists get
       * silently truncated. */
      while (specs && cJSON_GetArraySize(specs) > 0)
         cJSON_AddItemToArray(marshal, cJSON_DetachItemFromArray(specs, 0));
      cJSON_Delete(specs);
      cJSON_AddItemToObject(root, "marshal", marshal);
   }

   char *s = cJSON_PrintUnformatted(root);
   int n = s ? snprintf(resp, (size_t)cap, "%s", s) : -1;
   free(s);
   cJSON_Delete(root);
   if (n <= 0 || n >= cap)
      return err_json(resp, cap, 500, "cli manifest too large");
   return 200;
}

/* POST /v1/native/tools -- export a 16k-budgeted, CLI-surface Native Tool Bank
 * for aimee-native model plugins (Radiance + vLLM). No MCP dependency: derives
 * directly from cli_command_defs, cli_dispatch_defs, command_registry.h, and
 * server_capability_for_method(). */
int rh_native_tools(const route_req_t *rq, char *resp, int cap)
{
   cJSON *body = rq->body ? cJSON_Parse(rq->body) : NULL;
   if (!cJSON_IsObject(body))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "native tools requires a JSON object");
   }

   aimee_module_commands_refresh(2000);
   cJSON *commands = cli_command_defs_to_json();
   cJSON *dispatch = cli_dispatch_defs_to_json();
   cJSON *reg_cmds = cJSON_CreateArray();
   if (reg_cmds)
   {
      for (size_t i = 0; i < aimee_command_count(); i++)
      {
         const aimee_command_t *c = aimee_command_at(i);
         if (!c || !(c->surfaces & AIMEE_SURFACE_CLI))
            continue;
         cJSON *row = cJSON_CreateObject();
         if (!row)
            continue;
         cJSON_AddStringToObject(row, "group", c->group ? c->group : "");
         cJSON_AddStringToObject(row, "verb", c->verb ? c->verb : "");
         if (c->summary && c->summary[0])
            cJSON_AddStringToObject(row, "summary", c->summary);
         cJSON_AddItemToArray(reg_cmds, row);
      }
   }

   int status = 502;
   cJSON *out = server_native_tools_project(commands, dispatch, reg_cmds, body,
                                            aimee_command_registry_generation(),
                                            server_capability_for_method, &status);
   cJSON_Delete(body);
   cJSON_Delete(commands);
   cJSON_Delete(dispatch);
   cJSON_Delete(reg_cmds);

   if (!out)
      return err_json(resp, cap, status == 400 ? 400 : 502,
                      status == 400 ? "invalid native tools request" : "native tools unavailable");

   char *wire = cJSON_PrintUnformatted(out);
   cJSON_Delete(out);
   if (!wire || (int)strlen(wire) >= cap)
   {
      free(wire);
      return err_json(resp, cap, 502, "native tools response too large");
   }
   snprintf(resp, (size_t)cap, "%s", wire);
   free(wire);
   return 200;
}

/* Client pairing is independent of model deployment and works without a Docker
 * socket. A browser identity is required; the DB additionally enforces owner. */
int rh_clients(const route_req_t *rq, char *resp, int cap)
{
   const char *principal = server_http_identity_principal();
   if (!principal || strncmp(principal, "webuser:", 8) != 0)
      return err_json(resp, cap, 403, "client management requires the signed-in server owner");
   cJSON *body = rq->body && rq->body[0] ? cJSON_Parse(rq->body) : NULL;
   const char *action = strcmp(rq->method, "GET") == 0                ? "list"
                        : strcmp(rq->path, "/v1/clients/revoke") == 0 ? "revoke"
                                                                      : "create";
   cJSON *name = body ? cJSON_GetObjectItemCaseSensitive(body, "name") : NULL;
   cJSON *id = body ? cJSON_GetObjectItemCaseSensitive(body, "id") : NULL;
   if ((strcmp(action, "create") == 0 && !cJSON_IsString(name)) ||
       (strcmp(action, "revoke") == 0 && !cJSON_IsString(id)))
   {
      cJSON_Delete(body);
      return err_json(resp, cap, 400, "a client name or ID is required");
   }
   int status =
       server_http_clients_manage(principal, action, cJSON_IsString(id) ? id->valuestring : "",
                                  cJSON_IsString(name) ? name->valuestring : "", resp, (size_t)cap);
   cJSON_Delete(body);
   if (status == 503)
      return err_json(resp, cap, 503, "client authorization store unavailable");
   if (status == 403)
      return err_json(resp, cap, 403, "only the server owner can manage clients");
   if (status == 400)
      return err_json(resp, cap, 400, "invalid client name or ID");
   if (status == 404)
      return err_json(resp, cap, 404, "client not found");
   return status;
}
