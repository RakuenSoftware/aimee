/* server_http_body.c: request-body buffer growth for the /v1 listener.
 *
 * Its own translation unit because server_http.c sits one line under the
 * line-check ceiling (2499 of 2500), so anything added there fails the build.
 * The concern is self-contained anyway, and it keeps company with the other
 * small HTTP helpers -- http_content_encoding.c, server_http_keepalive.c. */
#include <aimee/tools/agent_tools.h>
#include "server_http_internal.h"
#include "server_conn_io.h"
#include "server.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

/* Grow *body to hold `need` bytes, doubling, never past `hard`. Returns 0 on
 * failure with *body still valid and owned by the caller.
 *
 * This exists because Content-Length is a CLAIM, not data. The body buffer used
 * to be malloc'd at the declared length before a single body byte was read, so a
 * request that merely SAID it was large reserved that much memory for free --
 * and on /v1/roundtable/review the ceiling was 128MB, so a few concurrent
 * connections could pin gigabytes without ever sending a payload. Growing as
 * bytes actually arrive ties the allocation to real data; the declared length is
 * still the hard ceiling (checked against the route limit by the caller, and
 * passed in here as `hard`).
 *
 * The doubling guard is `next < hard - next` rather than `next * 2 < hard`, so
 * the size never overflows on the way up; when doubling cannot reach `need`, the
 * ceiling itself is used. */
static int http_body_reserve(char **body, size_t *cap, size_t need, size_t hard)
{
   if (need <= *cap)
      return 1;
   if (need > hard)
      return 0;
   size_t next = *cap ? *cap : (size_t)HTTP_BODY_INITIAL_ALLOC;
   while (next < need && next < hard - next)
      next *= 2;
   if (next < need)
      next = hard;
   if (next > hard)
      next = hard;
   char *grown = realloc(*body, next);
   if (!grown)
      return 0;
   *body = grown;
   *cap = next;
   return 1;
}

/* Read a `declared`-byte request body: the `prefix_len` bytes already sitting in
 * the header buffer, then whatever is still on the wire. Returns a
 * NUL-terminated buffer with the bytes ACTUALLY read in *out_len (which is short
 * of `declared` if the peer stopped early -- the caller decides whether that is
 * fatal), or NULL if the first slab could not be allocated.
 *
 * The caller has already rejected a `declared` over the route limit; this
 * function never allocates that much on the strength of the claim alone. */
char *http_read_body(int fd, const char *prefix, int prefix_len, int declared, int *out_len)
{
   size_t hard = (size_t)declared + 1;
   size_t cap = hard < HTTP_BODY_INITIAL_ALLOC ? hard : (size_t)HTTP_BODY_INITIAL_ALLOC;
   char *body = malloc(cap);
   if (!body)
      return NULL;

   int already = 0;
   if (prefix && prefix_len > 0)
   {
      if (!http_body_reserve(&body, &cap, (size_t)prefix_len + 1, hard))
      {
         free(body);
         return NULL;
      }
      memcpy(body, prefix, (size_t)prefix_len);
      already = prefix_len;
   }

   while (already < declared)
   {
      if (!http_body_reserve(&body, &cap, (size_t)already + 2, hard))
      {
         free(body);
         return NULL;
      }
      int want = (int)(cap - 1 - (size_t)already);
      if (want > declared - already)
         want = declared - already;
      if (want <= 0)
         break;
      int n = server_conn_io_read(fd, body + already, want);
      if (n <= 0)
         break;
      already += n;
   }

   body[already] = '\0';
   *out_len = already;
   return body;
}

static int is_model_proxy_path(const char *path)
{
   return path && (!strcmp(path, "/v1/messages") || !strcmp(path, "/v1/chat/completions") ||
                   !strcmp(path, "/v1/responses") || !strcmp(path, "/v1/completions"));
}

void server_http_sanitize_json_nul_escapes(const char *path, char *body, int body_len)
{
   if (!is_model_proxy_path(path) || !body || body_len < 6)
      return;
   int in_string = 0;
   for (int i = 0; i < body_len; i++)
   {
      unsigned char c = (unsigned char)body[i];
      if (!in_string)
      {
         if (c == '"')
            in_string = 1;
         continue;
      }
      if (c == '"')
      {
         in_string = 0;
         continue;
      }
      if (c == '\\')
      {
         if (i + 5 < body_len && body[i + 1] == 'u' && body[i + 2] == '0' && body[i + 3] == '0' &&
             body[i + 4] == '0' && body[i + 5] == '0')
         {
            body[i + 2] = 'F';
            body[i + 3] = 'F';
            body[i + 4] = 'F';
            body[i + 5] = 'D';
            i += 5;
         }
         else if (i + 1 < body_len)
         {
            i++; /* skip escaped character (including \\ so \\u0000 is untouched) */
         }
      }
   }
}

extern char *persona_compose_primary_instructions(const char *name, const char *cwd)
    __attribute__((weak));
extern char *role_template_build(const char *project_root, const char *role, const char *task,
                                 const char *context) __attribute__((weak));
extern void aimee_ir_resolve_active_persona_name(char *out, size_t cap) __attribute__((weak));
extern char *server_native_primitive_budget_instructions(const char *persona_text,
                                                         const char *role_text, int limit_tokens,
                                                         int *tokens_used_out)
    __attribute__((weak));

int server_http_native_primitive_dispatch(const char *raw_body,
                                          int (*recall_fn)(const char *wire_body, void *ctx,
                                                           char *resp, int cap),
                                          void *ctx, char *resp, int cap)
{
   cJSON *body = raw_body ? cJSON_Parse(raw_body) : NULL;
   if (!cJSON_IsObject(body))
   {
      cJSON_Delete(body);
      snprintf(resp, (size_t)cap, "{\"error\":\"native primitive requires a JSON object\"}");
      return 400;
   }
   const cJSON *jl = cJSON_GetObjectItemCaseSensitive(body, "limit_tokens");
   int limit_tokens = (cJSON_IsNumber(jl) && jl->valuedouble >= 1.0 && jl->valuedouble <= 32768.0)
                          ? (int)jl->valuedouble
                          : 1024;
   char *instructions = NULL;
   int instr_tokens = 0;
   if (server_native_primitive_budget_instructions)
   {
      char persona_name[64] = "";
      const cJSON *jp = cJSON_GetObjectItemCaseSensitive(body, "persona");
      if (cJSON_IsString(jp) && jp->valuestring[0])
         snprintf(persona_name, sizeof(persona_name), "%s", jp->valuestring);
      else if (aimee_ir_resolve_active_persona_name)
         aimee_ir_resolve_active_persona_name(persona_name, sizeof(persona_name));
      else
         snprintf(persona_name, sizeof(persona_name), "engineer");
      const cJSON *jr = cJSON_GetObjectItemCaseSensitive(body, "role");
      const char *role_name = (cJSON_IsString(jr) && jr->valuestring[0]) ? jr->valuestring : NULL;
      char *p_text = persona_compose_primary_instructions
                         ? persona_compose_primary_instructions(persona_name, NULL)
                         : NULL;
      char *r_text = (role_name && role_template_build)
                         ? role_template_build(NULL, role_name, NULL, NULL)
                         : NULL;
      instructions =
          server_native_primitive_budget_instructions(p_text, r_text, limit_tokens, &instr_tokens);
      free(p_text);
      free(r_text);
   }
   int mem_budget = limit_tokens > instr_tokens ? limit_tokens - instr_tokens : 0;
   if (instructions && instructions[0] && mem_budget == 0)
   {
      cJSON_Delete(body);
      cJSON *out = cJSON_CreateObject();
      int ok = out != NULL;
      if (out)
      {
         cJSON_AddNumberToObject(out, "schema", 1);
         cJSON_AddStringToObject(out, "instructions", instructions);
         cJSON_AddItemToObject(out, "records", cJSON_CreateArray());
         char *rendered = cJSON_PrintUnformatted(out);
         if (rendered && strlen(rendered) < (size_t)cap)
            snprintf(resp, (size_t)cap, "%s", rendered);
         else
            ok = 0;
         free(rendered);
         cJSON_Delete(out);
      }
      free(instructions);
      if (!ok)
         snprintf(resp, (size_t)cap, "{\"error\":\"native primitive unavailable\"}");
      return ok ? 200 : 502;
   }
   if (instr_tokens > 0)
   {
      cJSON_DeleteItemFromObjectCaseSensitive(body, "limit_tokens");
      cJSON_AddNumberToObject(body, "limit_tokens", mem_budget);
   }
   cJSON_DeleteItemFromObjectCaseSensitive(body, "native_primitive");
   cJSON_AddBoolToObject(body, "native_primitive", 1);
   char *wire = cJSON_PrintUnformatted(body);
   cJSON_Delete(body);
   if (!wire)
   {
      free(instructions);
      snprintf(resp, (size_t)cap, "{\"error\":\"native primitive unavailable\"}");
      return 500;
   }
   int status = recall_fn(wire, ctx, resp, cap);
   free(wire);
   if (status == 200 && instructions && instructions[0])
   {
      cJSON *out = cJSON_Parse(resp);
      if (cJSON_IsObject(out))
      {
         cJSON_DeleteItemFromObjectCaseSensitive(out, "instructions");
         cJSON_AddStringToObject(out, "instructions", instructions);
         char *merged = cJSON_PrintUnformatted(out);
         if (merged && strlen(merged) < (size_t)cap)
            snprintf(resp, (size_t)cap, "%s", merged);
         free(merged);
      }
      cJSON_Delete(out);
   }
   free(instructions);
   return status;
}

/* Intake policy selects middleware, not additional routes.
 * Model-API proxy frontends (/v1/messages, /v1/chat/completions, /v1/responses,
 * /v1/completions) must never rewrite caller or tool-result inputs with
 * [[vault:v1:...]] placeholders — doing so corrupts source files and SPDX
 * headers read by coding agents and written back to disk. */
int server_http_private_content_route(const char *path)
{
   return path && (!strncmp(path, "/v1/memory/", 11) || !strcmp(path, "/v1/runs") ||
                   !strcmp(path, "/v1/chat/stream"));
}

extern int vault_content_resolve_json(const char *json, char **resolved) __attribute__((weak));
extern int server_chatlog_synth_handle_http(const char *body, char *resp, int cap)
    __attribute__((weak));
#pragma weak agent_tool_source_scope_begin
#pragma weak agent_tool_source_scope_abort

static int native_primitive_route_cb(const char *wire, void *ctx, char *resp, int cap)
{
   (void)ctx;
   return server_http_route("POST", "/v1/native/primitive", wire, wire ? (int)strlen(wire) : 0,
                            resp, cap);
}

int server_http_dispatch_route(const char *method, const char *path, const char *body, int body_len,
                               char *resp, int cap)
{
   agent_tool_source_scope_t src_scope = {0};
   int is_mcp = path && (!strcmp(path, "/v1/mcp/call") || !strcmp(path, "/mcp"));
   int scoped = is_mcp && agent_tool_source_scope_begin && agent_tool_source_scope_abort &&
                agent_tool_source_scope_begin(&src_scope) == 0;
   int status =
       (method && path && strcmp(method, "POST") == 0 && strcmp(path, "/v1/native/primitive") == 0)
           ? server_http_native_primitive_dispatch(body, native_primitive_route_cb, NULL, resp, cap)
       : (method && path && strcmp(method, "POST") == 0 &&
          strcmp(path, "/v1/memory/synthesize-chatlog") == 0 && server_chatlog_synth_handle_http)
           ? server_chatlog_synth_handle_http(body, resp, cap)
           : server_http_route(method, path, body, body_len, resp, cap);
   if (scoped)
      agent_tool_source_scope_abort(&src_scope);
   if (status == 200 && vault_content_resolve_json && path && resp && cap > 0 &&
       (strncmp(path, "/v1/memory/", 11) == 0 || is_mcp ||
        strcmp(path, "/v1/native/primitive") == 0) &&
       strstr(resp, "[[vault:v1:"))
   {
      char *resolved = NULL;
      int rc = vault_content_resolve_json(resp, &resolved);
      if (rc == 1)
      {
         snprintf(resp, (size_t)cap,
                  "{\"status\":\"error\",\"kind\":\"forbidden\","
                  "\"message\":\"memory requires authorized vault owner\"}");
         return 403;
      }
      if (rc == 0 && resolved)
      {
         size_t len = strlen(resolved);
         if ((int)len < cap)
            memcpy(resp, resolved, len + 1);
         memset(resolved, 0, len);
         free(resolved);
      }
   }
   return status;
}
