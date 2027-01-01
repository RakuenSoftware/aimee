/* cli_local_index.c: `aimee index <subcommand>` against the local code index
 * of the checkout the command runs in (code_local_index.h). This is how code is
 * explored while working: the current branch, with uncommitted and untracked
 * edits. The server's index holds only default branches, for memory, and is
 * reached only through `--scope all` or `--remote`. */
#include "platform.h"
#include "cli_local_index.h"
#include "cJSON.h"
#include "code_local_index.h"
#include "code_local_tools.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef AIMEE_POSIX
#include <limits.h>
#include <unistd.h>

static void print_json(cJSON *obj)
{
   char *s = obj ? cJSON_PrintUnformatted(obj) : NULL;
   if (s)
   {
      puts(s);
      free(s);
   }
}

static const char *str(const cJSON *obj, const char *key)
{
   const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, key));
   return v ? v : "";
}

static int num(const cJSON *obj, const char *key)
{
   const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
   return cJSON_IsNumber(v) ? (int)v->valuedouble : 0;
}

static void print_scan(const cJSON *out)
{
   printf("local index: %s (%s)\n  files: %d (%d parsed, %d cached, %d removed)\n"
          "  definitions: %d  calls: %d\n  cache: %s\n",
          str(out, "project"), str(out, "root"), num(out, "files"), num(out, "parsed"),
          num(out, "reused"), num(out, "removed"), num(out, "definitions"), num(out, "calls"),
          str(out, "cache"));
}

static void print_hits(const cJSON *out, const char *sub, const char *arg)
{
   const cJSON *hits = cJSON_GetObjectItemCaseSensitive(out, "hits");
   if (cJSON_GetArraySize(hits) == 0)
      printf("(no %s for '%s' in the local tree)\n",
             strcmp(sub, "find") == 0      ? "definitions"
             : strcmp(sub, "callers") == 0 ? "callers"
             : strcmp(sub, "callees") == 0 ? "callees"
                                           : "matches",
             arg);
   const cJSON *h = NULL;
   cJSON_ArrayForEach(h, hits)
   {
      if (strcmp(sub, "find") == 0)
         printf("  %s:%d-%d  %-12s %s\n", str(h, "file_path"), num(h, "line"), num(h, "line_end"),
                str(h, "kind"), str(h, "name"));
      else if (strcmp(sub, "callers") == 0)
         printf("  %s:%d  %s\n", str(h, "file_path"), num(h, "line"), str(h, "caller"));
      else if (strcmp(sub, "callees") == 0)
         printf("  %s:%d  %s\n", str(h, "file_path"), num(h, "line"), str(h, "callee"));
      else
      {
         const cJSON *score = cJSON_GetObjectItemCaseSensitive(h, "score");
         const char *symbol = str(h, "symbol");
         printf("  %s:%d  score=%.2f%s%s\n      %s\n", str(h, "file_path"), num(h, "line"),
                cJSON_IsNumber(score) ? score->valuedouble : 0.0, symbol[0] ? "  " : "", symbol,
                str(h, "snippet"));
      }
   }
}

static void print_structure(const cJSON *out)
{
   if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(out, "found")))
   {
      printf("(file '%s' is not in the local index)\n", str(out, "file_path"));
      return;
   }
   printf("Structure: %s\n", str(out, "file_path"));
   const cJSON *d = NULL;
   cJSON_ArrayForEach(d, cJSON_GetObjectItemCaseSensitive(out, "definitions"))
       printf("  L%-5d %-12s %s\n", num(d, "line"), str(d, "kind"), str(d, "name"));
}

static void print_blast(const cJSON *out)
{
   if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(out, "found")))
   {
      printf("(file '%s' is not in the local index)\n", str(out, "file"));
      return;
   }
   printf("Blast radius (local): %s\n", str(out, "file"));
   const char *names[2] = {"dependencies", "dependents"};
   for (int i = 0; i < 2; i++)
   {
      const cJSON *list = cJSON_GetObjectItemCaseSensitive(out, names[i]);
      printf("  %s (%d):\n", names[i], cJSON_GetArraySize(list));
      const cJSON *it = NULL;
      cJSON_ArrayForEach(it, list) printf("    %s\n", cJSON_GetStringValue(it));
   }
}

static int usage(const char *text)
{
   fprintf(stderr, "usage: aimee index %s\n", text);
   return 1;
}

int cli_local_index_dispatch(int sub_argc, char **sub_argv, int json_output)
{
   const char *native_cli = getenv("AIMEE_NATIVE_CLI");
   if (native_cli && strcmp(native_cli, "1") == 0)
      return -1;
   if (sub_argc < 1 || !sub_argv[0])
      return -1;
   const char *sub = sub_argv[0];
   if (strcmp(sub, "ast-grep") == 0)
   {
      const char *lang = NULL;
      const char *path = NULL;
      const char *pattern = NULL;
      for (int i = 1; i < sub_argc; i++)
      {
         const char *a = sub_argv[i];
         if (!a)
            continue;
         if (strcmp(a, "--remote") == 0)
            return -1;
         if (strcmp(a, "--json") == 0)
            json_output = 1;
         else if ((strcmp(a, "--lang") == 0 || strcmp(a, "-l") == 0) && i + 1 < sub_argc)
            lang = sub_argv[++i];
         else if (strncmp(a, "--lang=", 7) == 0)
            lang = a + 7;
         else if (strncmp(a, "lang=", 5) == 0)
            lang = a + 5;
         else if ((strcmp(a, "--path") == 0 || strcmp(a, "-p") == 0) && i + 1 < sub_argc)
            path = sub_argv[++i];
         else if (strncmp(a, "--path=", 7) == 0)
            path = a + 7;
         else if (strncmp(a, "path=", 5) == 0)
            path = a + 5;
         else if (strcmp(a, "--pattern") == 0 && i + 1 < sub_argc)
            pattern = sub_argv[++i];
         else if (strncmp(a, "--pattern=", 10) == 0)
            pattern = a + 10;
         else if (strncmp(a, "pattern=", 8) == 0)
            pattern = a + 8;
         else if (a[0] != '-' && !pattern)
            pattern = a;
      }
      if (!lang || !lang[0] || !pattern || !pattern[0])
         return -1; /* let marshal_index_ast_grep print canonical usage */
      char cwd[PATH_MAX] = "";
      if (!getcwd(cwd, sizeof(cwd)))
         cwd[0] = '\0';
      char *text = NULL;
      int is_err = 0;
      if (!code_local_ast_grep_exec(pattern, lang, path, cwd, &text, &is_err))
         return -1; /* fall through to server when local ast-grep or path is absent */
      if (json_output)
      {
         cJSON *j = cJSON_CreateObject();
         cJSON_AddStringToObject(j, "status", is_err ? "error" : "ok");
         cJSON_AddStringToObject(j, "mode", "local");
         cJSON_AddStringToObject(j, "output", text ? text : "");
         print_json(j);
         cJSON_Delete(j);
      }
      else if (text)
      {
         fputs(text, is_err ? stderr : stdout);
         size_t tlen = strlen(text);
         if (tlen == 0 || text[tlen - 1] != '\n')
            fputc('\n', is_err ? stderr : stdout);
      }
      free(text);
      return is_err ? 1 : 0;
   }
   /* Which projects are indexed (overview, list) is a question about memory's
    * index of default branches, so the server answers it; `index scan` gives
    * this checkout's local index. */
   static const char *const local[] = {"scan",      "find",        "callers", "callees",
                                       "structure", "span",        "deps",    "blast-radius",
                                       "hybrid",    "investigate", "search",  NULL};
   int known = 0;
   for (int i = 0; local[i]; i++)
      if (strcmp(sub, local[i]) == 0)
         known = 1;
   if (!known)
      return -1;

   int force = 0, max_results = 20;
   int line_start = 1, line_end = 0, max_lines = 120;
   const char *pos[4] = {NULL, NULL, NULL, NULL};
   int npos = 0;
   for (int i = 1; i < sub_argc; i++)
   {
      const char *a = sub_argv[i];
      if (!a)
         continue;
      /* The server's index (default branches, for memory) is asked for. */
      if (strcmp(a, "--remote") == 0)
         return -1;
      if (strcmp(a, "--scope") == 0 && i + 1 < sub_argc)
      {
         if (strcmp(sub_argv[i + 1], "all") == 0)
            return -1;
         i++;
         continue;
      }
      if (strcmp(a, "--force") == 0)
         force = 1;
      else if (strcmp(a, "--json") == 0)
         json_output = 1;
      else if ((strcmp(a, "--max-results") == 0 || strcmp(a, "--limit") == 0) && i + 1 < sub_argc)
      {
         int v = atoi(sub_argv[++i]);
         if (v > 0 && v <= 500)
            max_results = v;
      }
      else if ((strcmp(a, "--start") == 0 || strcmp(a, "--line-start") == 0) && i + 1 < sub_argc)
         line_start = atoi(sub_argv[++i]);
      else if ((strcmp(a, "--end") == 0 || strcmp(a, "--line-end") == 0) && i + 1 < sub_argc)
         line_end = atoi(sub_argv[++i]);
      else if (strcmp(a, "--max-lines") == 0 && i + 1 < sub_argc)
         max_lines = atoi(sub_argv[++i]);
      else if (strcmp(a, "--project") == 0 && i + 1 < sub_argc)
         i++; /* the local index is the checkout the command runs in */
      else if (a[0] != '-' && npos < 4)
         pos[npos++] = a;
   }
   /* span <file> <start> <end> as positionals, as the server form accepts. */
   if (strcmp(sub, "span") == 0 && npos >= 2)
   {
      line_start = atoi(pos[1]);
      if (npos >= 3)
         line_end = atoi(pos[2]);
   }

   int is_scan = strcmp(sub, "scan") == 0;
   if (!is_scan && npos < 1)
   {
      if (strcmp(sub, "span") == 0)
         return usage("span <file> [start] [end]");
      if (strcmp(sub, "structure") == 0 || strcmp(sub, "blast-radius") == 0 ||
          strcmp(sub, "deps") == 0)
         return usage("<structure|blast-radius|deps> <file>");
      return usage("<find|callers|callees|hybrid|investigate|search> <query>");
   }

   char root[PATH_MAX];
   const char *hint = is_scan && npos >= 1 ? pos[npos - 1] : NULL;
   if (code_local_index_root(hint, root, sizeof(root)) != 0)
   {
      fprintf(stderr, "aimee: index: cannot resolve the checkout%s%s\n", hint ? " at " : "",
              hint ? hint : "");
      return 1;
   }
   char err[512];
   code_local_index_t *index =
       code_local_index_open(root, strcmp(sub, "scan") == 0 && force, err, sizeof(err));
   if (!index)
   {
      fprintf(stderr, "aimee: index: %s\n", err[0] ? err : "local code index unavailable");
      return 1;
   }
   if (err[0])
      fprintf(stderr, "aimee: index: %s\n", err);

   cJSON *out = NULL;
   if (is_scan)
      out = code_local_index_stats(index);
   else if (strcmp(sub, "find") == 0)
      out = code_local_index_find(index, pos[0], max_results);
   else if (strcmp(sub, "callers") == 0 || strcmp(sub, "callees") == 0)
      out = code_local_index_calls(index, pos[0], strcmp(sub, "callees") == 0, max_results);
   else if (strcmp(sub, "structure") == 0)
      out = code_local_index_structure(index, pos[0]);
   else if (strcmp(sub, "blast-radius") == 0 || strcmp(sub, "deps") == 0)
      out = code_local_index_blast_radius(index, pos[0], 200);
   else if (strcmp(sub, "span") == 0)
      out = code_local_index_span(index, pos[0], line_start, line_end, max_lines);
   else
   {
      /* A multi-word query may arrive unquoted. */
      char query[1024] = "";
      for (int i = 0; i < npos; i++)
      {
         size_t used = strlen(query);
         snprintf(query + used, sizeof(query) - used, "%s%s", i ? " " : "", pos[i]);
      }
      out = code_local_index_search(index, query, max_results);
      if (out)
         cJSON_AddItemToObject(out, "results",
                               cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(out, "hits"), 1));
   }
   code_local_index_close(index);
   if (!out)
      return 1;

   int rc = 0;
   if (json_output)
      print_json(out);
   else if (is_scan)
      print_scan(out);
   else if (strcmp(sub, "structure") == 0)
      print_structure(out);
   else if (strcmp(sub, "blast-radius") == 0 || strcmp(sub, "deps") == 0)
      print_blast(out);
   else if (strcmp(sub, "span") == 0)
   {
      const char *error = str(out, "error");
      if (error[0])
      {
         fprintf(stderr, "aimee: index span: %s: %s\n", str(out, "file_path"), error);
         rc = 1;
      }
      else
         printf("%s:%d-%d\n%s", str(out, "file_path"), num(out, "line_start"), num(out, "line_end"),
                str(out, "content"));
   }
   else
      print_hits(out, sub, pos[0]);
   cJSON_Delete(out);
   return rc;
}

#else /* !AIMEE_POSIX */

int cli_local_index_dispatch(int sub_argc, char **sub_argv, int json_output)
{
   (void)sub_argc;
   (void)sub_argv;
   (void)json_output;
   return -1;
}

#endif
