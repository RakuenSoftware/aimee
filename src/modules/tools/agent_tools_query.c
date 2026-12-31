/* agent_tools_query.c: read-only query, verify, git inspection, input, and notes tools.
 *
 * Split out of agent_tools.c along the clean read-only / query seam.
 */
#include "aimee.h"
#include "util.h"
#include <aimee/tools/agent_tools.h>
#include "log.h"
#include "agent_tools_internal.h"
#include "agent_source_authority.h"
#include "agent_exec.h"
#include "config.h"
#include "notes.h"
#include "kb_client.h"
#include <aimee/core/connection/socket.h>
#include <aimee/core/connection/tls_openssl.h>
#include "modules/workspace/workspace_provider.h"
#include "dstr.h"
#include "cJSON.h"
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

/* Item 5: Verify tool - check assertions */

/* Direct HTTP HEAD status check via sockets + OpenSSL */
static int http_head_status(const char *url)
{
   int use_ssl;
   int port;
   const char *p;

   if (strncmp(url, "https://", 8) == 0)
   {
      use_ssl = 1;
      port = 443;
      p = url + 8;
   }
   else if (strncmp(url, "http://", 7) == 0)
   {
      use_ssl = 0;
      port = 80;
      p = url + 7;
   }
   else
      return -1;

   /* Parse host and path */
   char host[256];
   char path[2048];
   const char *slash = strchr(p, '/');
   const char *colon = strchr(p, ':');
   size_t hostlen;

   if (colon && (!slash || colon < slash))
   {
      hostlen = (size_t)(colon - p);
      port = atoi(colon + 1);
   }
   else
      hostlen = slash ? (size_t)(slash - p) : strlen(p);

   if (hostlen == 0 || hostlen >= sizeof(host))
      return -1;
   memcpy(host, p, hostlen);
   host[hostlen] = '\0';
   snprintf(path, sizeof(path), "%s", slash ? slash : "/");

   /* Connect with 5s timeout */
   char port_str[16];
   snprintf(port_str, sizeof(port_str), "%d", port);

   int fd = aimee_core_socket_connect(host, port_str, 5000);
   if (fd < 0 || aimee_core_socket_set_timeouts(fd, 10000, 10000) != 0)
   {
      aimee_core_socket_close(fd);
      return -1;
   }

   SSL *ssl = NULL;
   if (use_ssl)
   {
      /* Re-use the global SSL_CTX from agent_http_init() via a local context */
      SSL_CTX *ctx = aimee_core_tls_client_context();
      if (!ctx)
      {
         aimee_core_socket_close(fd);
         return -1;
      }
      SSL_CTX_set_default_verify_paths(ctx);
      SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);

      ssl = aimee_core_tls_client_session_new(ctx, fd, host, 1);
      SSL_CTX_free(ctx); /* SSL holds a ref */
      if (!ssl)
      {
         aimee_core_socket_close(fd);
         return -1;
      }
      if (aimee_core_tls_handshake_client(ssl) != 0)
      {
         SSL_free(ssl);
         aimee_core_socket_close(fd);
         return -1;
      }
   }

   /* Send HEAD request */
   char req[4096];
   int reqlen = snprintf(req, sizeof(req),
                         "HEAD %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);

   if (ssl)
   {
      if (reqlen <= 0 || (size_t)reqlen >= sizeof(req) ||
          aimee_core_tls_write_all(ssl, req, (size_t)reqlen) != 0)
      {
         aimee_core_tls_session_free(ssl);
         aimee_core_socket_close(fd);
         return -1;
      }
   }
   else
   {
      if (reqlen <= 0 || (size_t)reqlen >= sizeof(req) ||
          aimee_core_socket_write_all(fd, req, (size_t)reqlen) != 0)
      {
         aimee_core_socket_close(fd);
         return -1;
      }
   }

   /* Read response status line */
   char resp[4096];
   int rlen = 0;
   while (rlen < (int)sizeof(resp) - 1)
   {
      int n;
      if (ssl)
         n = (int)aimee_core_tls_read(ssl, resp + rlen, sizeof(resp) - 1 - (size_t)rlen);
      else
         n = (int)aimee_core_socket_read(fd, resp + rlen, sizeof(resp) - 1 - (size_t)rlen);
      if (n <= 0)
         break;
      rlen += n;
      resp[rlen] = '\0';
      if (strstr(resp, "\r\n"))
         break; /* got status line at minimum */
   }

   if (ssl)
   {
      aimee_core_tls_session_free(ssl);
   }
   aimee_core_socket_close(fd);

   /* Parse "HTTP/1.x NNN" */
   if (rlen < 12 || (strncmp(resp, "HTTP/1.0", 8) != 0 && strncmp(resp, "HTTP/1.1", 8) != 0))
      return -1;

   int code = atoi(resp + 9);
   return (code >= 100 && code <= 999) ? code : -1;
}

char *tool_verify(const char *check_type, const char *target, const char *expected)
{
   cJSON *result = cJSON_CreateObject();

   if (strcmp(check_type, "http_status") == 0)
   {
      /* Direct HTTP HEAD request (no shell) */
      int code = http_head_status(target);
      if (code < 0)
      {
         cJSON_AddBoolToObject(result, "pass", 0);
         cJSON_AddStringToObject(result, "reason", "HTTP request failed");
      }
      else
      {
         char status[16];
         snprintf(status, sizeof(status), "%d", code);
         int pass = expected ? (strcmp(status, expected) == 0) : (status[0] == '2');
         cJSON_AddBoolToObject(result, "pass", pass);
         cJSON_AddStringToObject(result, "actual", status);
         cJSON_AddStringToObject(result, "expected", expected ? expected : "2xx");
      }
   }
   else if (strcmp(check_type, "file_contains") == 0)
   {
      char resolved[MAX_PATH_LEN];
      const char *verr = guardrails_check_sensitive_path(target, resolved, sizeof(resolved));
      if (verr)
      {
         cJSON_AddBoolToObject(result, "pass", 0);
         cJSON_AddStringToObject(result, "reason", verr);
         char *json = cJSON_PrintUnformatted(result);
         cJSON_Delete(result);
         return json;
      }
      FILE *f = fopen(target, "r");
      if (!f)
      {
         cJSON_AddBoolToObject(result, "pass", 0);
         cJSON_AddStringToObject(result, "reason", "file not found");
      }
      else
      {
         char buf[AGENT_TOOL_OUTPUT_MAX + 1];
         size_t n = fread(buf, 1, AGENT_TOOL_OUTPUT_MAX, f);
         buf[n] = '\0';
         fclose(f);
         int pass = expected && strstr(buf, expected) != NULL;
         cJSON_AddBoolToObject(result, "pass", pass);
         if (!pass)
            cJSON_AddStringToObject(result, "reason", "string not found in file");
      }
   }
   else if (strcmp(check_type, "command_succeeds") == 0)
   {
      if (agent_tools_parent_write_guard_root())
      {
         cJSON_AddBoolToObject(result, "pass", 0);
         cJSON_AddStringToObject(
             result, "reason",
             "command_succeeds is blocked while the parent worktree is read-only");
      }
      /* Reject commands with shell metacharacters */
      else if (has_shell_metachar(target))
      {
         cJSON_AddBoolToObject(result, "pass", 0);
         cJSON_AddStringToObject(result, "reason", "command contains shell metacharacters");
      }
      else
      {
         /* Parse into argv and exec directly without shell */
         char *tokens[64];
         int tc = shlex_split(target, tokens, 64);
         if (tc <= 0)
         {
            cJSON_AddBoolToObject(result, "pass", 0);
            cJSON_AddStringToObject(result, "reason", "empty command");
         }
         else
         {
            const char *argv[65];
            for (int j = 0; j < tc && j < 64; j++)
               argv[j] = tokens[j];
            argv[tc] = NULL;
            char *output = NULL;
            int rc = safe_exec_capture(argv, &output, agent_tool_output_cap());
            int pass = (rc == 0);
            cJSON_AddBoolToObject(result, "pass", pass);
            cJSON_AddNumberToObject(result, "exit_code", rc);
            free(output);
            for (int j = 0; j < tc; j++)
               free(tokens[j]);
         }
      }
   }
   else
   {
      cJSON_AddBoolToObject(result, "pass", 0);
      cJSON_AddStringToObject(result, "reason", "unknown check_type");
   }

   char *json = cJSON_PrintUnformatted(result);
   cJSON_Delete(result);
   return json;
}

/* --- grep/search: pattern search in files with regex support --- */
char *tool_grep(const char *path, const char *pattern, int max_results)
{
   if (!path || !pattern)
      return safe_strdup("error: missing path or pattern");
   if (max_results <= 0)
      max_results = 50;
   if (max_results > 200)
      max_results = 200;

   char cwd_path[MAX_PATH_LEN];
   const char *actual_path = path_in_thread_cwd(path, cwd_path, sizeof(cwd_path));
   char resolved[MAX_PATH_LEN];
   const char *verr = guardrails_check_sensitive_path(actual_path, resolved, sizeof(resolved));
   if (verr)
      return safe_strdup(verr);

   struct stat st;
   if (stat(actual_path, &st) != 0)
      return safe_strdup("error: path does not exist");

   char max_str[16];
   snprintf(max_str, sizeof(max_str), "%d", max_results);

   // clang-format off
   const char *argv[] = {"grep", "--binary-files=without-match", "-rn", "--exclude-dir=.git", "--exclude-dir=.aimee", "--exclude-dir=build", "--exclude-dir=dist", "--exclude-dir=node_modules", "-m", max_str, "--", pattern, actual_path, NULL};
   // clang-format on
   char *output = NULL;
   int rc = safe_exec_capture(argv, &output, agent_tool_output_cap());

   if (rc != 0 && rc != 1 && (!output || !output[0]))
   {
      free(output);
      return safe_strdup("no matches found");
   }

   return output ? output : safe_strdup("no matches found");
}
/* --- git_diff: show working tree changes --- */
char *tool_git_diff(const char *repo_path, const char *ref)
{
   if (!repo_path)
      return safe_strdup("error: missing repo path");

   char cwd_path[MAX_PATH_LEN];
   const char *actual_path = path_in_thread_cwd(repo_path, cwd_path, sizeof(cwd_path));
   struct stat st;
   if (stat(actual_path, &st) != 0 || !S_ISDIR(st.st_mode))
      return safe_strdup("error: repo path is not a directory");

   const char *argv[8];
   int ai = 0;
   argv[ai++] = "git";
   argv[ai++] = "-C";
   argv[ai++] = actual_path;
   argv[ai++] = "diff";
   if (ref && ref[0])
      argv[ai++] = ref;
   argv[ai] = NULL;

   const workspace_provider_t *ws = workspace_provider_active();
   char *output = NULL;
   int rc = ws->exec(ws, argv, &output, agent_tool_output_cap());
   if (rc != 0 && (!output || !output[0]))
   {
      free(output);
      return safe_strdup("error: git diff failed");
   }
   return output ? output : safe_strdup("");
}

/* --- git_status: show working tree status --- */

char *tool_git_status(const char *repo_path)
{
   if (!repo_path)
      return safe_strdup("error: missing repo path");

   char cwd_path[MAX_PATH_LEN];
   const char *actual_path = path_in_thread_cwd(repo_path, cwd_path, sizeof(cwd_path));
   struct stat st;
   if (stat(actual_path, &st) != 0 || !S_ISDIR(st.st_mode))
      return safe_strdup("error: repo path is not a directory");

   const char *argv[] = {"git", "-C", actual_path, "status", "--porcelain", NULL};
   const workspace_provider_t *ws = workspace_provider_active();
   char *output = NULL;
   int rc = ws->exec(ws, argv, &output, agent_tool_output_cap());
   if (rc != 0 && (!output || !output[0]))
   {
      free(output);
      return safe_strdup("error: git status failed");
   }
   return output ? output : safe_strdup("");
}

/* --- env_get: query environment variables safely --- */

char *tool_env_get(const char *name)
{
   if (!name || !name[0])
      return safe_strdup("error: missing variable name");

   /* Reject names with shell metacharacters */
   for (const char *p = name; *p; p++)
   {
      if (!isalnum((unsigned char)*p) && *p != '_')
         return safe_strdup("error: invalid variable name");
   }

   const char *val = getenv(name);
   if (!val)
      return safe_strdup("(not set)");
   return safe_strdup(val);
}

/* --- test: check file/dir existence, permissions, types --- */

char *tool_test(const char *path, const char *check)
{
   if (!path)
      return safe_strdup("{\"pass\":false,\"reason\":\"missing path\"}");
   if (!check)
      check = "exists";

   char cwd_path[MAX_PATH_LEN];
   const char *actual_path = path_in_thread_cwd(path, cwd_path, sizeof(cwd_path));
   struct stat st;
   int exists = (lstat(actual_path, &st) == 0);

   cJSON *result = cJSON_CreateObject();

   if (strcmp(check, "exists") == 0)
   {
      cJSON_AddBoolToObject(result, "pass", exists);
      if (exists)
      {
         cJSON_AddStringToObject(result, "type",
                                 S_ISDIR(st.st_mode)   ? "directory"
                                 : S_ISLNK(st.st_mode) ? "symlink"
                                 : S_ISREG(st.st_mode) ? "file"
                                                       : "other");
         cJSON_AddNumberToObject(result, "size", (double)st.st_size);
      }
   }
   else if (strcmp(check, "is_file") == 0)
   {
      cJSON_AddBoolToObject(result, "pass", exists && S_ISREG(st.st_mode));
   }
   else if (strcmp(check, "is_dir") == 0)
   {
      cJSON_AddBoolToObject(result, "pass", exists && S_ISDIR(st.st_mode));
   }
   else if (strcmp(check, "readable") == 0)
   {
      cJSON_AddBoolToObject(result, "pass", access(actual_path, R_OK) == 0);
   }
   else if (strcmp(check, "writable") == 0)
   {
      cJSON_AddBoolToObject(result, "pass", access(actual_path, W_OK) == 0);
   }
   else if (strcmp(check, "executable") == 0)
   {
      cJSON_AddBoolToObject(result, "pass", access(actual_path, X_OK) == 0);
   }
   else
   {
      cJSON_AddBoolToObject(result, "pass", 0);
      cJSON_AddStringToObject(result, "reason", "unknown check type");
   }

   char *json = cJSON_PrintUnformatted(result);
   cJSON_Delete(result);
   return json;
}

/* Item 7: Git log tool (safe: no shell, uses fork/exec) */
char *tool_git_log(const char *repo_path, int count)
{
   if (count <= 0)
      count = 10;
   if (count > 50)
      count = 50;

   char cwd_path[MAX_PATH_LEN];
   const char *actual_path = path_in_thread_cwd(repo_path, cwd_path, sizeof(cwd_path));
   /* Validate repo_path is a directory */
   struct stat st;
   if (stat(actual_path, &st) != 0 || !S_ISDIR(st.st_mode))
      return safe_strdup("error: repo path is not a directory");

   char count_str[16];
   snprintf(count_str, sizeof(count_str), "%d", count);

   const char *argv[] = {"git", "-C", actual_path, "log", "--oneline", "-n", count_str, NULL};
   char *output = NULL;
   int rc = safe_exec_capture(argv, &output, agent_tool_output_cap());

   if (rc != 0 && (!output || !output[0]))
   {
      free(output);
      return safe_strdup("error: git log failed");
   }

   return output ? output : safe_strdup("");
}

/* Map internal tool arg format to guardrail-compatible JSON.
 * Guardrails expect "file_path" for edit tools and "command" for Bash. */
char *delegation_request_input(const char *question) __attribute__((weak));
char *delegation_request_input(const char *question)
{
   (void)question;
   return NULL;
}

char *tool_request_input(const char *question)
{
   if (!question || !question[0])
      return safe_strdup("error: missing question");

   char *reply = delegation_request_input(question);
   if (!reply)
      return safe_strdup("error: request_input is only available during delegated execution");

   return reply;
}

char *tool_code_search(const char *query, const char *project, int max_results)
{
   if (!query || !query[0])
      return safe_strdup("error: missing query");

   if (max_results <= 0)
      max_results = 50;
   if (max_results > 200)
      max_results = 200;

   char *local = agent_source_code_search(query, project, max_results);
   if (local)
      return local;

   /* Another project, or no checkout: the server's default-branch index. */
   code_search_hit_t *hits = calloc((size_t)max_results, sizeof(code_search_hit_t));
   if (!hits)
      return safe_strdup("error: out of memory");
   int count = kb_client_index_code_search(query, project, hits, max_results);
   cJSON *arr = cJSON_CreateArray();
   for (int i = 0; i < count; i++)
   {
      cJSON *h = cJSON_CreateObject();
      cJSON_AddStringToObject(h, "project", hits[i].project);
      cJSON_AddStringToObject(h, "file", hits[i].file_path);
      cJSON_AddStringToObject(h, "snippet", hits[i].snippet);
      cJSON_AddNumberToObject(h, "rank", hits[i].rank);
      cJSON_AddStringToObject(h, "source", "default_branch");
      cJSON_AddItemToArray(arr, h);
   }
   free(hits);

   char *json = cJSON_PrintUnformatted(arr);
   cJSON_Delete(arr);
   return json ? json : safe_strdup("[]");
}

/* --- Investigation note tools (delegate-facing) ---
 * Shared knowledge lives behind the knowledge service; server-side delegates
 * reach it via the kb_client RPC bridge. */

static char *render_notes_json_to_text(const char *json, const char *empty_msg, int include_content)
{
   if (!json)
      return safe_strdup("error: knowledge service unavailable for notes");
   cJSON *resp = cJSON_Parse(json);
   if (!resp)
      return safe_strdup("error: invalid response from knowledge service");
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (!cJSON_IsString(status) || strcmp(status->valuestring, "ok") != 0)
   {
      cJSON *msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
      char err[256];
      snprintf(err, sizeof(err), "error: %s",
               cJSON_IsString(msg) ? msg->valuestring : "notes lookup failed");
      cJSON_Delete(resp);
      return safe_strdup(err);
   }
   cJSON *notes = cJSON_GetObjectItemCaseSensitive(resp, "notes");
   int count = cJSON_IsArray(notes) ? cJSON_GetArraySize(notes) : 0;
   if (count == 0)
   {
      char *out = safe_strdup(empty_msg);
      cJSON_Delete(resp);
      return out;
   }
   char buf[8192];
   int pos = include_content ? snprintf(buf, sizeof(buf), "Found %d note(s):\n\n", count)
                             : snprintf(buf, sizeof(buf), "Investigation notes (%d):\n\n", count);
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
         pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos,
                         "### %s\nTags: %s | Updated: %s\n\n%s\n\n---\n\n", title, tags, updated,
                         content);
      }
      else
         pos += snprintf(buf + pos, sizeof(buf) - (size_t)pos, "- %s [%s] (updated: %s)\n", title,
                         tags, updated);
   }
   cJSON_Delete(resp);
   return safe_strdup(buf);
}

char *tool_create_note(const char *title, const char *content, const char *tags)
{
   if (!title || !title[0])
      return safe_strdup("error: missing 'title'");
   if (!content || !content[0])
      return safe_strdup("error: missing 'content'");

   char *json = kb_client_note_create_json(title, content, tags, "delegate");
   if (!json)
      return safe_strdup("error: knowledge service unavailable for note create");
   cJSON *resp = cJSON_Parse(json);
   free(json);
   if (!resp)
      return safe_strdup("error: invalid response from knowledge service");
   cJSON *status = cJSON_GetObjectItemCaseSensitive(resp, "status");
   if (!cJSON_IsString(status) || strcmp(status->valuestring, "ok") != 0)
   {
      cJSON *msg = cJSON_GetObjectItemCaseSensitive(resp, "message");
      char err[256];
      snprintf(err, sizeof(err), "error: failed to create note: %s",
               cJSON_IsString(msg) ? msg->valuestring : "unknown");
      cJSON_Delete(resp);
      return safe_strdup(err);
   }
   cJSON *note = cJSON_GetObjectItemCaseSensitive(resp, "note");
   cJSON *nt = note ? cJSON_GetObjectItemCaseSensitive(note, "title") : NULL;
   cJSON *slug = note ? cJSON_GetObjectItemCaseSensitive(note, "slug") : NULL;
   cJSON *id = note ? cJSON_GetObjectItemCaseSensitive(note, "id") : NULL;
   char buf[512];
   snprintf(buf, sizeof(buf), "Note saved: %s (slug: %s, id: %lld)",
            cJSON_IsString(nt) ? nt->valuestring : "",
            cJSON_IsString(slug) ? slug->valuestring : "",
            cJSON_IsNumber(id) ? (long long)id->valuedouble : 0LL);
   cJSON_Delete(resp);
   return safe_strdup(buf);
}

char *tool_list_notes(const char *tag, int limit)
{
   if (limit <= 0 || limit > 20)
      limit = 20;
   char *json = kb_client_note_list_json((tag && tag[0]) ? tag : NULL, limit);
   char *out = render_notes_json_to_text(json, "No investigation notes found.", 0);
   free(json);
   return out;
}

char *tool_search_notes(const char *query)
{
   if (!query || !query[0])
      return safe_strdup("error: missing 'query'");
   char *json = kb_client_note_search_json(query, 10);
   char none[256];
   snprintf(none, sizeof(none), "No notes matching '%s'.", query);
   char *out = render_notes_json_to_text(json, none, 1);
   free(json);
   return out;
}
