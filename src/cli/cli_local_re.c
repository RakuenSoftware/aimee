/* cli_local_re.c: local thin-client reverse-engineering execution (CLI + MCP).
 * Runs `aimee-module-reverse-engineering --re-local <verb>` directly against
 * the local filesystem with persisted local Evidence/Unknowns/Settings state,
 * mirroring how `cli_local_index.c` runs code-tree commands locally. */
#include "platform.h"
#include "cli_local_re.h"
#include "cJSON.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef AIMEE_POSIX
#include <limits.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#ifndef MAX_PATH_LEN
#define MAX_PATH_LEN 4096
#endif

#define LOCAL_RE_MAX_OUTPUT (16u * 1024u * 1024u)

static int re_verb_known(const char *verb)
{
   if (!verb || !verb[0])
      return 0;
   static const char *const verbs[] = {
       "inspect",  "binary",    "hardening", "imports",        "exports",
       "strings",  "go_binary", "archive",   "model_artifact", "compare",
       "evidence", "unknowns",  "settings",  "disassemble",    NULL,
   };
   for (int i = 0; verbs[i]; i++)
      if (strcmp(verb, verbs[i]) == 0)
         return 1;
   return 0;
}

static int try_exec_candidate(const char *candidate, char *out, size_t cap)
{
   if (!candidate || !candidate[0])
      return 0;
   struct stat st;
   if (stat(candidate, &st) != 0 || !S_ISREG(st.st_mode) || access(candidate, X_OK) != 0)
      return 0;
   int n = snprintf(out, cap, "%s", candidate);
   return n > 0 && (size_t)n < cap;
}

static int self_exe_dir(char *dir, size_t cap)
{
   char exe[MAX_PATH_LEN] = "";
#if defined(__linux__)
   ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
   if (len <= 0)
      return 0;
   exe[len] = '\0';
#elif defined(__APPLE__)
   uint32_t sz = (uint32_t)sizeof(exe);
   if (_NSGetExecutablePath(exe, &sz) != 0)
      return 0;
#else
   return 0;
#endif
   char *slash = strrchr(exe, '/');
   if (!slash)
      return 0;
   if (slash == exe)
      exe[1] = '\0';
   else
      *slash = '\0';
   int n = snprintf(dir, cap, "%s", exe);
   return n > 0 && (size_t)n < cap;
}

int cli_local_re_find_binary(char *out, size_t cap)
{
   if (!out || cap == 0)
      return 0;
   out[0] = '\0';
   const char *override = getenv("AIMEE_RE_LOCAL_BIN");
   if (override && override[0])
      return try_exec_candidate(override, out, cap);

   char dir[MAX_PATH_LEN];
   if (self_exe_dir(dir, sizeof(dir)))
   {
      char cand[MAX_PATH_LEN];
      snprintf(cand, sizeof(cand), "%s/aimee-module-reverse-engineering", dir);
      if (try_exec_candidate(cand, out, cap))
         return 1;
      snprintf(cand, sizeof(cand), "%s/aimee-re", dir);
      if (try_exec_candidate(cand, out, cap))
         return 1;
      snprintf(cand, sizeof(cand), "%s/../libexec/aimee-modules/aimee-module-reverse-engineering",
               dir);
      if (try_exec_candidate(cand, out, cap))
         return 1;
   }
   if (try_exec_candidate("/usr/libexec/aimee-modules/aimee-module-reverse-engineering", out, cap))
      return 1;
   if (try_exec_candidate("/usr/local/libexec/aimee-modules/aimee-module-reverse-engineering", out,
                          cap))
      return 1;
   return 0;
}

static int write_all_fd(int fd, const char *buf, size_t len)
{
   size_t off = 0;
   while (off < len)
   {
      ssize_t w = write(fd, buf + off, len - off);
      if (w < 0)
      {
         if (errno == EINTR)
            continue;
         return -1;
      }
      off += (size_t)w;
   }
   return 0;
}

static int re_exec_local(const char *bin, const char *verb, const cJSON *args, const char *cwd,
                         cJSON **out_json)
{
   if (out_json)
      *out_json = NULL;
   cJSON *payload = cJSON_IsObject(args) ? cJSON_Duplicate(args, 1) : cJSON_CreateObject();
   if (!payload)
      return -1;
   cJSON_DeleteItemFromObjectCaseSensitive(payload, "remote");
   cJSON_DeleteItemFromObjectCaseSensitive(payload, "command");
   cJSON_DeleteItemFromObjectCaseSensitive(payload, "verb");

   /* Resolve a relative target path against cwd so local execution works even
    * when invoked from a different directory context (e.g. MCP cwd). */
   cJSON *jpath = cJSON_GetObjectItemCaseSensitive(payload, "path");
   if (cJSON_IsString(jpath) && jpath->valuestring[0] && jpath->valuestring[0] != '/' && cwd &&
       cwd[0])
   {
      char joined[MAX_PATH_LEN];
      int n = snprintf(joined, sizeof(joined), "%s/%s", cwd, jpath->valuestring);
      if (n > 0 && (size_t)n < sizeof(joined))
         cJSON_ReplaceItemInObjectCaseSensitive(payload, "path", cJSON_CreateString(joined));
   }

   char *wire = cJSON_PrintUnformatted(payload);
   cJSON_Delete(payload);
   if (!wire)
      return -1;

   int in_pipe[2] = {-1, -1};
   int out_pipe[2] = {-1, -1};
   if (pipe(in_pipe) != 0)
   {
      free(wire);
      return -1;
   }
   if (pipe(out_pipe) != 0)
   {
      close(in_pipe[0]);
      close(in_pipe[1]);
      free(wire);
      return -1;
   }

   pid_t pid = fork();
   if (pid < 0)
   {
      close(in_pipe[0]);
      close(in_pipe[1]);
      close(out_pipe[0]);
      close(out_pipe[1]);
      free(wire);
      return -1;
   }
   if (pid == 0)
   {
      close(in_pipe[1]);
      close(out_pipe[0]);
      if (dup2(in_pipe[0], STDIN_FILENO) < 0 || dup2(out_pipe[1], STDOUT_FILENO) < 0)
         _exit(127);
      close(in_pipe[0]);
      close(out_pipe[1]);
      char *argv[] = {(char *)bin, (char *)"--re-local", (char *)verb, NULL};
      execv(bin, argv);
      _exit(127);
   }

   close(in_pipe[0]);
   close(out_pipe[1]);
   (void)write_all_fd(in_pipe[1], wire, strlen(wire));
   close(in_pipe[1]);
   free(wire);

   size_t cap = 8192, used = 0;
   char *buf = malloc(cap);
   if (buf)
   {
      for (;;)
      {
         if (used + 1 >= cap)
         {
            if (cap >= LOCAL_RE_MAX_OUTPUT)
               break;
            size_t next = cap * 2;
            if (next > LOCAL_RE_MAX_OUTPUT)
               next = LOCAL_RE_MAX_OUTPUT;
            char *grown = realloc(buf, next);
            if (!grown)
            {
               free(buf);
               buf = NULL;
               break;
            }
            buf = grown;
            cap = next;
         }
         ssize_t r = read(out_pipe[0], buf + used, cap - used - 1);
         if (r < 0)
         {
            if (errno == EINTR)
               continue;
            break;
         }
         if (r == 0)
            break;
         used += (size_t)r;
      }
      if (buf)
         buf[used] = '\0';
   }
   close(out_pipe[0]);

   int status = 0;
   while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
      ;
   if (!buf || !buf[0])
   {
      free(buf);
      return -1;
   }
   cJSON *parsed = cJSON_Parse(buf);
   free(buf);
   if (!parsed)
      return -1;
   if (out_json)
      *out_json = parsed;
   else
      cJSON_Delete(parsed);
   return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

static void add_cli_kv(cJSON *args, const char *raw_key, const char *val)
{
   if (!raw_key || !raw_key[0] || !val)
      return;
   char key[128];
   size_t n = 0;
   for (const char *p = raw_key; *p && n + 1 < sizeof(key); p++)
      key[n++] = (*p == '-') ? '_' : *p;
   key[n] = '\0';

   if (strcmp(val, "true") == 0)
   {
      cJSON_AddBoolToObject(args, key, 1);
      return;
   }
   if (strcmp(val, "false") == 0)
   {
      cJSON_AddBoolToObject(args, key, 0);
      return;
   }
   if (val[0] == '[' || val[0] == '{')
   {
      cJSON *nested = cJSON_Parse(val);
      if (nested)
      {
         cJSON_AddItemToObject(args, key, nested);
         return;
      }
   }
   static const char *const int_keys[] = {
       "offset",
       "limit",
       "min_len",
       "bits",
       "file_offset",
       "length",
       "max_instructions",
       "max_file_bytes",
       "max_entries",
       "max_strings",
       "max_archive_entries",
       "max_inflate_bytes",
       "max_inflate_ratio",
       "timeout_ms",
       "max_output_bytes",
       "expected_revision",
       NULL,
   };
   for (int i = 0; int_keys[i]; i++)
   {
      if (strcmp(key, int_keys[i]) == 0)
      {
         char *end = NULL;
         long long parsed = strtoll(val, &end, 0);
         if (end && end != val && *end == '\0')
         {
            cJSON_AddNumberToObject(args, key, (double)parsed);
            return;
         }
         break;
      }
   }
   cJSON_AddStringToObject(args, key, val);
}

int cli_local_re_dispatch(int sub_argc, char **sub_argv, int json_output)
{
   const char *native_cli = getenv("AIMEE_NATIVE_CLI");
   if (native_cli && strcmp(native_cli, "1") == 0)
      return -1;
   if (sub_argc < 1 || !sub_argv[0] || !re_verb_known(sub_argv[0]))
      return -1;
   for (int i = 1; i < sub_argc; i++)
      if (sub_argv[i] && strcmp(sub_argv[i], "--remote") == 0)
         return -1;

   char bin[MAX_PATH_LEN];
   if (!cli_local_re_find_binary(bin, sizeof(bin)))
      return -1;

   const char *verb = sub_argv[0];
   cJSON *args = cJSON_CreateObject();
   if (!args)
      return 1;
   for (int i = 1; i < sub_argc; i++)
   {
      const char *a = sub_argv[i];
      if (!a || !a[0])
         continue;
      if (strcmp(a, "--json") == 0)
      {
         json_output = 1;
         continue;
      }
      if (strncmp(a, "--", 2) == 0 && a[2])
      {
         const char *eq = strchr(a + 2, '=');
         if (eq)
         {
            char k[128];
            size_t kl = (size_t)(eq - (a + 2));
            if (kl >= sizeof(k))
               kl = sizeof(k) - 1;
            memcpy(k, a + 2, kl);
            k[kl] = '\0';
            add_cli_kv(args, k, eq + 1);
         }
         else if (i + 1 < sub_argc && sub_argv[i + 1])
         {
            add_cli_kv(args, a + 2, sub_argv[++i]);
         }
         else
         {
            add_cli_kv(args, a + 2, "true");
         }
         continue;
      }
      const char *eq = strchr(a, '=');
      if (eq && eq > a)
      {
         char k[128];
         size_t kl = (size_t)(eq - a);
         if (kl >= sizeof(k))
            kl = sizeof(k) - 1;
         memcpy(k, a, kl);
         k[kl] = '\0';
         int valid_key = 1;
         for (size_t j = 0; j < kl; j++)
            if (!isalnum((unsigned char)k[j]) && k[j] != '_' && k[j] != '-')
               valid_key = 0;
         if (valid_key)
         {
            add_cli_kv(args, k, eq + 1);
            continue;
         }
      }
      if (!cJSON_GetObjectItemCaseSensitive(args, "path"))
         cJSON_AddStringToObject(args, "path", a);
   }

   char cwd[MAX_PATH_LEN] = "";
   if (!getcwd(cwd, sizeof(cwd)))
      cwd[0] = '\0';
   cJSON *resp = NULL;
   int rc = re_exec_local(bin, verb, args, cwd, &resp);
   cJSON_Delete(args);
   if (rc != 0 || !resp)
   {
      cJSON_Delete(resp);
      return -1;
   }
   char *printed = json_output ? cJSON_PrintUnformatted(resp) : cJSON_Print(resp);
   const char *st = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp, "status"));
   int ok = st && strcmp(st, "ok") == 0;
   if (printed)
   {
      puts(printed);
      free(printed);
   }
   cJSON_Delete(resp);
   return ok ? 0 : 1;
}

cJSON *cli_local_re_mcp_call(const char *tool, const cJSON *args, const char *cwd)
{
   if (!tool || !cJSON_IsObject(args))
      return NULL;
   const cJSON *re_args = NULL;
   if (strcmp(tool, "re") == 0)
      re_args = args;
   else if (strcmp(tool, "call_tool") == 0)
   {
      const char *inner = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "name"));
      if (!inner || !inner[0])
         inner = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, "tool"));
      if (inner && strcmp(inner, "re") == 0)
         re_args = cJSON_GetObjectItemCaseSensitive(args, "arguments");
   }
   if (!cJSON_IsObject(re_args))
      return NULL;
   if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(re_args, "remote")))
      return NULL;

   const char *verb = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(re_args, "command"));
   if (!verb || !verb[0])
      verb = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(re_args, "verb"));
   if (!re_verb_known(verb))
      return NULL;

   char bin[MAX_PATH_LEN];
   if (!cli_local_re_find_binary(bin, sizeof(bin)))
      return NULL;

   cJSON *resp = NULL;
   if (re_exec_local(bin, verb, re_args, cwd, &resp) != 0 || !resp)
   {
      cJSON_Delete(resp);
      return NULL;
   }
   const char *st = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(resp, "status"));
   int is_err = !(st && strcmp(st, "ok") == 0);
   char *text = cJSON_PrintUnformatted(resp);
   cJSON_Delete(resp);
   if (!text)
      return NULL;

   cJSON *result = cJSON_CreateObject();
   cJSON *content = cJSON_AddArrayToObject(result, "content");
   cJSON *block = cJSON_CreateObject();
   cJSON_AddStringToObject(block, "type", "text");
   cJSON_AddStringToObject(block, "text", text);
   cJSON_AddItemToArray(content, block);
   if (is_err)
      cJSON_AddBoolToObject(result, "isError", 1);
   free(text);
   return result;
}

#else

int cli_local_re_find_binary(char *out, size_t cap)
{
   if (out && cap)
      out[0] = '\0';
   return 0;
}

int cli_local_re_dispatch(int sub_argc, char **sub_argv, int json_output)
{
   (void)sub_argc;
   (void)sub_argv;
   (void)json_output;
   return -1;
}

cJSON *cli_local_re_mcp_call(const char *tool, const cJSON *args, const char *cwd)
{
   (void)tool;
   (void)args;
   (void)cwd;
   return NULL;
}

#endif /* AIMEE_POSIX */
