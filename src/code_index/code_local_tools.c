/* code_local_tools.c: code-intelligence tools over the local code index. See
 * code_local_tools.h. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* strcasestr */
#endif
#include "platform.h"
#include "platform_path.h"
#include "util.h"
#include "code_local_tools.h"
#include "code_local_index.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef AIMEE_POSIX
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

static int local_is_ast_grep(const char *candidate)
{
   const char *argv[] = {candidate, "--version", NULL};
   char *out = NULL;
   int rc = safe_exec_capture(argv, &out, 4096);
   int ok = (rc == 0) && out && strstr(out, "ast-grep") != NULL;
   free(out);
   return ok;
}

static const char *local_ast_grep_binary(void)
{
   static char bin_path[PATH_MAX];
   static int resolved = 0;
   if (resolved)
      return bin_path[0] ? bin_path : NULL;
   resolved = 1;

   const char *home = platform_home_dir();
   char home_ast[PATH_MAX] = "";
   char home_sg[PATH_MAX] = "";
   if (home && home[0])
   {
      snprintf(home_ast, sizeof(home_ast), "%s/.local/bin/ast-grep", home);
      snprintf(home_sg, sizeof(home_sg), "%s/.local/bin/sg", home);
   }
   const char *candidates[] = {home_ast[0] ? home_ast : NULL, home_sg[0] ? home_sg : NULL,
                               "ast-grep", "sg", NULL};
   for (int i = 0; candidates[i]; i++)
   {
      if (strchr(candidates[i], '/') && access(candidates[i], X_OK) != 0)
         continue;
      if (!local_is_ast_grep(candidates[i]))
         continue;
      snprintf(bin_path, sizeof(bin_path), "%s", candidates[i]);
      return bin_path;
   }
   bin_path[0] = '\0';
   return NULL;
}

#define LOCAL_AST_GREP_MAX_OUTPUT (256 * 1024)

int code_local_ast_grep_exec(const char *pattern, const char *lang, const char *path,
                             const char *cwd, char **text_out, int *is_error_out)
{
   if (text_out)
      *text_out = NULL;
   if (is_error_out)
      *is_error_out = 0;
   if (!pattern || !pattern[0] || !lang || !lang[0])
      return 0;

   const char *sg = local_ast_grep_binary();
   if (!sg)
      return 0;

   char target[PATH_MAX];
   if (!path || !path[0] || strcmp(path, ".") == 0)
      snprintf(target, sizeof(target), "%s", (cwd && cwd[0]) ? cwd : ".");
   else if (path[0] == '/')
      snprintf(target, sizeof(target), "%s", path);
   else if (cwd && cwd[0])
      snprintf(target, sizeof(target), "%s/%s", cwd, path);
   else
      snprintf(target, sizeof(target), "%s", path);

   struct stat st;
   if (stat(target, &st) != 0)
      return 0;

   const char *argv[] = {sg, "--json=stream", "--pattern", pattern, "--lang", lang, target, NULL};
   char *output = NULL;
   int rc = safe_exec_capture(argv, &output, LOCAL_AST_GREP_MAX_OUTPUT);
   if (rc == 127 || (!output && rc != 0))
   {
      free(output);
      if (text_out)
         *text_out = strdup("error: local ast-grep failed to run");
      if (is_error_out)
         *is_error_out = 1;
      return 1;
   }
   if (!output || !output[0])
   {
      free(output);
      if (text_out)
         *text_out = strdup("No matches found.");
      return 1;
   }

   char *result = malloc(LOCAL_AST_GREP_MAX_OUTPUT);
   if (!result)
   {
      free(output);
      return 0;
   }
   char err_line[512] = "";
   int rpos = 0;
   int match_count = 0;
   char *line = output;
   while (*line)
   {
      char *end = strchr(line, '\n');
      if (end)
         *end = '\0';
      if (*line == '{')
      {
         cJSON *m = cJSON_Parse(line);
         if (m)
         {
            const char *file = cJSON_GetStringValue(cJSON_GetObjectItem(m, "file"));
            const char *lines = cJSON_GetStringValue(cJSON_GetObjectItem(m, "lines"));
            const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(m, "text"));
            const char *display = (lines && lines[0]) ? lines : (text ? text : "");
            int line_no = 0;
            cJSON *jrange = cJSON_GetObjectItem(m, "range");
            cJSON *jstart = jrange ? cJSON_GetObjectItem(jrange, "start") : NULL;
            cJSON *jln = jstart ? cJSON_GetObjectItem(jstart, "line") : NULL;
            if (cJSON_IsNumber(jln))
               line_no = (int)jln->valuedouble + 1;
            char display_buf[512];
            snprintf(display_buf, sizeof(display_buf), "%s", display);
            size_t dlen = strlen(display_buf);
            while (dlen > 0 && (display_buf[dlen - 1] == '\n' || display_buf[dlen - 1] == '\r'))
               display_buf[--dlen] = '\0';
            if (rpos < LOCAL_AST_GREP_MAX_OUTPUT - 1)
               rpos += snprintf(result + rpos, (size_t)(LOCAL_AST_GREP_MAX_OUTPUT - rpos),
                                "%s:%d: %s\n", file ? file : "?", line_no, display_buf);
            match_count++;
            cJSON_Delete(m);
         }
      }
      else if (!err_line[0] &&
               (strncasecmp(line, "ERROR:", 6) == 0 || strncasecmp(line, "error:", 6) == 0))
      {
         snprintf(err_line, sizeof(err_line), "%s", line);
      }
      if (!end)
         break;
      line = end + 1;
   }
   int had_output = output[0] != '\0';
   free(output);

   if (match_count == 0 && had_output && err_line[0])
   {
      free(result);
      char msg[600];
      snprintf(msg, sizeof(msg), "error: ast-grep failed: %s", err_line);
      if (text_out)
         *text_out = strdup(msg);
      if (is_error_out)
         *is_error_out = 1;
      return 1;
   }
   if (match_count == 0)
   {
      free(result);
      if (text_out)
         *text_out = strdup(had_output ? "error: ast-grep produced unparseable output"
                                       : "No matches found.");
      if (is_error_out)
         *is_error_out = had_output ? 1 : 0;
      return 1;
   }

   char header[64];
   snprintf(header, sizeof(header), "Found %d match(es):\n\n", match_count);
   size_t hlen = strlen(header);
   size_t rlen = (size_t)rpos;
   char *combined = malloc(hlen + rlen + 1);
   if (!combined)
   {
      if (text_out)
         *text_out = result;
      else
         free(result);
      return 1;
   }
   memcpy(combined, header, hlen);
   memcpy(combined + hlen, result, rlen);
   combined[hlen + rlen] = '\0';
   free(result);
   if (text_out)
      *text_out = combined;
   else
      free(combined);
   return 1;
}

static const char *arg_str(const cJSON *args, const char *key)
{
   return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(args, key));
}

static int arg_int(const cJSON *args, const char *key, int fallback)
{
   const cJSON *v = cJSON_GetObjectItemCaseSensitive(args, key);
   return cJSON_IsNumber(v) ? (int)v->valuedouble : fallback;
}

static cJSON *tool_result(cJSON *payload, int is_error)
{
   cJSON *result = cJSON_CreateObject();
   cJSON *content = cJSON_AddArrayToObject(result, "content");
   cJSON *block = cJSON_CreateObject();
   char *text = payload ? cJSON_PrintUnformatted(payload) : NULL;
   cJSON_AddStringToObject(block, "type", "text");
   cJSON_AddStringToObject(block, "text", text ? text : "{}");
   free(text);
   cJSON_AddItemToArray(content, block);
   if (is_error)
      cJSON_AddBoolToObject(result, "isError", 1);
   cJSON_Delete(payload);
   return result;
}

/* The call names a project other than this checkout: it is about another
 * repository, which only the server's (default-branch) index knows. */
static int other_project(const code_local_index_t *index, const cJSON *args)
{
   const char *project = arg_str(args, "project");
   if (!project || !project[0])
      return 0;
   const char *local = code_local_index_project(index);
   const char *root = code_local_index_root_path(index);
   const char *base = strrchr(root, '/');
   base = base ? base + 1 : root;
   const char *tail = strrchr(project, '/');
   if (strcmp(project, local) == 0 || strcmp(project, base) == 0 ||
       (tail && strcmp(tail + 1, base) == 0))
      return 0;
   const char *local_tail = strrchr(local, '/');
   return !(local_tail && strcmp(local_tail + 1, project) == 0);
}

/* One or many: `single` names a string argument, `many` an array of them. */
static cJSON *each(const cJSON *args, const char *single, const char *many)
{
   cJSON *list = cJSON_CreateArray();
   const cJSON *arr = cJSON_GetObjectItemCaseSensitive(args, many);
   const cJSON *it = NULL;
   if (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) > 0)
   {
      cJSON_ArrayForEach(it, arr) if (cJSON_IsString(it) && it->valuestring[0])
          cJSON_AddItemToArray(list, cJSON_CreateString(it->valuestring));
   }
   else if (arg_str(args, single) && arg_str(args, single)[0])
      cJSON_AddItemToArray(list, cJSON_CreateString(arg_str(args, single)));
   return list;
}

static cJSON *batch(cJSON *results, const char *key)
{
   if (cJSON_GetArraySize(results) == 1)
   {
      cJSON *one = cJSON_DetachItemFromArray(results, 0);
      cJSON_Delete(results);
      return one;
   }
   cJSON *out = cJSON_CreateObject();
   cJSON_AddStringToObject(out, "mode", "local");
   cJSON_AddItemToObject(out, key, results);
   return out;
}

static cJSON *missing(const char *what)
{
   cJSON *out = cJSON_CreateObject();
   char text[128];
   snprintf(text, sizeof(text), "missing '%s'", what);
   cJSON_AddStringToObject(out, "error", text);
   return out;
}

static cJSON *do_find(code_local_index_t *x, const cJSON *args)
{
   cJSON *names = each(args, "identifier", "identifiers");
   if (!cJSON_GetArraySize(names))
   {
      cJSON_Delete(names);
      return missing("identifier");
   }
   cJSON *results = cJSON_CreateArray();
   const cJSON *n = NULL;
   cJSON_ArrayForEach(n, names)
   {
      cJSON *r = code_local_index_find(x, n->valuestring, arg_int(args, "max_results", 20));
      cJSON_AddStringToObject(r, "identifier", n->valuestring);
      cJSON_AddItemToArray(results, r);
   }
   cJSON_Delete(names);
   return batch(results, "results");
}

static cJSON *do_callers(code_local_index_t *x, const cJSON *args)
{
   cJSON *names = each(args, "symbol", "symbols");
   if (!cJSON_GetArraySize(names))
   {
      cJSON_Delete(names);
      return missing("symbol");
   }
   cJSON *results = cJSON_CreateArray();
   const cJSON *n = NULL;
   cJSON_ArrayForEach(n, names)
   {
      cJSON *r = code_local_index_calls(x, n->valuestring, 0, arg_int(args, "max_results", 50));
      cJSON_AddStringToObject(r, "symbol", n->valuestring);
      cJSON_AddNumberToObject(r, "count",
                              cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(r, "hits")));
      cJSON_AddItemToArray(results, r);
   }
   cJSON_Delete(names);
   return batch(results, "results");
}

static cJSON *do_structure(code_local_index_t *x, const cJSON *args)
{
   cJSON *files = each(args, "file_path", "file_paths");
   if (!cJSON_GetArraySize(files))
   {
      cJSON_Delete(files);
      return missing("file_path");
   }
   cJSON *results = cJSON_CreateArray();
   const cJSON *f = NULL;
   cJSON_ArrayForEach(f, files)
       cJSON_AddItemToArray(results, code_local_index_structure(x, f->valuestring));
   cJSON_Delete(files);
   return batch(results, "results");
}

static cJSON *do_span(code_local_index_t *x, const cJSON *args)
{
   const cJSON *spans = cJSON_GetObjectItemCaseSensitive(args, "spans");
   cJSON *results = cJSON_CreateArray();
   if (cJSON_IsArray(spans) && cJSON_GetArraySize(spans) > 0)
   {
      const cJSON *s = NULL;
      cJSON_ArrayForEach(s, spans)
      {
         const char *path = arg_str(s, "file_path");
         if (!path)
            continue;
         int start = arg_int(s, "line_start", 1);
         cJSON_AddItemToArray(
             results, code_local_index_span(x, path, start, arg_int(s, "line_end", start), 400));
      }
   }
   else if (arg_str(args, "file_path"))
   {
      int start = arg_int(args, "line_start", 1);
      cJSON_AddItemToArray(results, code_local_index_span(x, arg_str(args, "file_path"), start,
                                                          arg_int(args, "line_end", start), 400));
   }
   if (!cJSON_GetArraySize(results))
   {
      cJSON_Delete(results);
      return missing("file_path");
   }
   return batch(results, "spans");
}

static cJSON *do_blast(code_local_index_t *x, const cJSON *args)
{
   if (!arg_str(args, "file_path"))
      return missing("file_path");
   return code_local_index_blast_radius(x, arg_str(args, "file_path"), 200);
}

/* Proposed changes to `paths`: every file that depends on one of them. */
static cJSON *do_preview(code_local_index_t *x, const cJSON *args)
{
   cJSON *paths = each(args, "path", "paths");
   if (!cJSON_GetArraySize(paths))
   {
      cJSON_Delete(paths);
      return missing("paths");
   }
   cJSON *out = cJSON_CreateObject();
   cJSON_AddStringToObject(out, "mode", "local");
   cJSON_AddStringToObject(out, "project", code_local_index_project(x));
   cJSON *affected = cJSON_AddArrayToObject(out, "affected_files");
   cJSON *warnings = cJSON_AddArrayToObject(out, "warnings");
   const cJSON *p = NULL;
   cJSON_ArrayForEach(p, paths)
   {
      cJSON *r = code_local_index_blast_radius(x, p->valuestring, 500);
      if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "found")))
      {
         char text[PATH_MAX + 64];
         snprintf(text, sizeof(text), "%s is not in the local index (new file?)", p->valuestring);
         cJSON_AddItemToArray(warnings, cJSON_CreateString(text));
      }
      const cJSON *d = NULL;
      cJSON_ArrayForEach(d, cJSON_GetObjectItemCaseSensitive(r, "dependents"))
      {
         int seen = 0;
         const cJSON *a = NULL;
         cJSON_ArrayForEach(a, affected) if (strcmp(a->valuestring, d->valuestring) == 0) seen = 1;
         if (!seen)
            cJSON_AddItemToArray(affected, cJSON_CreateString(d->valuestring));
      }
      cJSON_Delete(r);
   }
   int n = cJSON_GetArraySize(affected);
   cJSON_AddNumberToObject(out, "affected_count", n);
   cJSON_AddStringToObject(out, "severity", n >= 25 ? "high" : n >= 6 ? "medium" : "low");
   cJSON_AddItemToObject(out, "paths", paths);
   return out;
}

/* Ranked search, with the callers of a seed symbol fused in (reciprocal
 * rank), so files both textually relevant and structurally connected rise. */
static cJSON *search_one(code_local_index_t *x, const char *query, const char *symbol, int max)
{
   cJSON *r = code_local_index_search(x, query, max);
   if (!symbol || !symbol[0])
      return r;
   cJSON *callers = code_local_index_calls(x, symbol, 0, 100);
   cJSON *hits = cJSON_GetObjectItemCaseSensitive(r, "hits");
   int rank = 0;
   const cJSON *c = NULL;
   cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(callers, "hits"))
   {
      rank++;
      const char *path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "file_path"));
      cJSON *match = NULL, *h = NULL;
      cJSON_ArrayForEach(h, hits)
      {
         const char *hp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "file_path"));
         if (hp && path && strcmp(hp, path) == 0)
            match = h;
      }
      double bonus = 10.0 / (10.0 + rank);
      if (match)
      {
         cJSON *score = cJSON_GetObjectItemCaseSensitive(match, "score");
         if (cJSON_IsNumber(score))
            cJSON_SetNumberHelper(score, score->valuedouble + bonus);
         else
            cJSON_AddNumberToObject(match, "score", bonus);
         cJSON_AddBoolToObject(match, "calls_symbol", 1);
      }
      else if (cJSON_GetArraySize(hits) < max * 2)
      {
         cJSON *add = cJSON_Duplicate(c, 1);
         cJSON_AddNumberToObject(add, "score", bonus);
         cJSON_AddBoolToObject(add, "calls_symbol", 1);
         cJSON_AddItemToArray(hits, add);
      }
   }
   cJSON_Delete(callers);
   /* Re-rank by score. */
   int n = cJSON_GetArraySize(hits);
   cJSON **items = n ? calloc((size_t)n, sizeof(*items)) : NULL;
   for (int i = 0; items && i < n; i++)
      items[i] = cJSON_DetachItemFromArray(hits, 0);
   for (int i = 1; items && i < n; i++)
      for (int j = i; j > 0; j--)
      {
         double a = cJSON_GetObjectItemCaseSensitive(items[j - 1], "score")->valuedouble;
         double b = cJSON_GetObjectItemCaseSensitive(items[j], "score")->valuedouble;
         if (b <= a)
            break;
         cJSON *t = items[j - 1];
         items[j - 1] = items[j];
         items[j] = t;
      }
   for (int i = 0; items && i < n; i++)
   {
      if (i < max)
         cJSON_AddItemToArray(hits, items[i]);
      else
         cJSON_Delete(items[i]);
   }
   free(items);
   cJSON_AddStringToObject(r, "symbol", symbol);
   return r;
}

static cJSON *do_hybrid(code_local_index_t *x, const cJSON *args)
{
   cJSON *queries = each(args, "query", "queries");
   const char *symbol = arg_str(args, "symbol");
   if (!cJSON_GetArraySize(queries) && symbol)
      cJSON_AddItemToArray(queries, cJSON_CreateString(symbol));
   if (!cJSON_GetArraySize(queries))
   {
      cJSON_Delete(queries);
      return missing("query");
   }
   int max = arg_int(args, "max_results", 20);
   if (max < 1 || max > 100)
      max = 20;
   cJSON *results = cJSON_CreateArray();
   const cJSON *q = NULL;
   cJSON_ArrayForEach(q, queries)
   {
      cJSON *one = cJSON_CreateObject();
      cJSON_AddStringToObject(one, "query", q->valuestring);
      cJSON_AddItemToObject(one, "result", search_one(x, q->valuestring, symbol, max));
      cJSON_AddItemToArray(results, one);
   }
   cJSON_Delete(queries);
   if (cJSON_GetArraySize(results) == 1)
   {
      cJSON *one = cJSON_DetachItemFromArray(results, 0);
      cJSON_Delete(results);
      cJSON *r = cJSON_DetachItemFromObject(one, "result");
      cJSON_Delete(one);
      cJSON_AddStringToObject(r, "note",
                              "code from the local checkout; recorded reasoning is in memory "
                              "(search_memory)");
      return r;
   }
   return batch(results, "results");
}

/* Every word of `query` (three letters or more) appears in `text`, ignoring
 * case and the separators of snake_case and camelCase alike. */
static int has_all_terms(const char *text, const char *query)
{
   if (!text)
      return 0;
   char q[512];
   snprintf(q, sizeof(q), "%s", query);
   int terms = 0;
   char *save = NULL;
   for (char *tok = strtok_r(q, " \t\r\n,.;:!?()[]{}\"'_-/", &save); tok;
        tok = strtok_r(NULL, " \t\r\n,.;:!?()[]{}\"'_-/", &save))
   {
      if (strlen(tok) < 3)
         continue;
      terms++;
      if (!strcasestr(text, tok))
         return 0;
   }
   return terms > 0;
}

/* A bounded packet for orienting: at most four items, each with the span to
 * read next, and a verdict. */
static cJSON *investigate_one(code_local_index_t *x, const char *query, const char *symbol)
{
   cJSON *r = search_one(x, query, symbol, 4);
   cJSON *out = cJSON_CreateObject();
   cJSON_AddStringToObject(out, "mode", "local");
   cJSON_AddStringToObject(out, "project", code_local_index_project(x));
   cJSON_AddStringToObject(out, "query", query);
   cJSON *items = cJSON_AddArrayToObject(out, "items");
   int strong = 0;
   const cJSON *h = NULL;
   cJSON_ArrayForEach(h, cJSON_GetObjectItemCaseSensitive(r, "hits"))
   {
      const char *path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "file_path"));
      const cJSON *score = cJSON_GetObjectItemCaseSensitive(h, "score");
      const cJSON *line = cJSON_GetObjectItemCaseSensitive(h, "line");
      if (!path || !cJSON_IsNumber(score))
         continue;
      int start = cJSON_IsNumber(line) ? (int)line->valuedouble : 1;
      int end = start + 20;
      const char *sym = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "symbol"));
      const char *snip = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "snippet"));
      if (cJSON_GetArraySize(items) == 0 &&
          (sym || has_all_terms(snip, query) || has_all_terms(path, query)))
         strong = 1;
      if (sym)
      {
         /* Read the whole definition when the hit is one. */
         cJSON *defs = code_local_index_find(x, sym, 50);
         const cJSON *d = NULL;
         cJSON_ArrayForEach(d, cJSON_GetObjectItemCaseSensitive(defs, "hits"))
         {
            const char *dp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "file_path"));
            const cJSON *dl = cJSON_GetObjectItemCaseSensitive(d, "line");
            const cJSON *de = cJSON_GetObjectItemCaseSensitive(d, "line_end");
            if (dp && strcmp(dp, path) == 0 && cJSON_IsNumber(dl) &&
                (int)dl->valuedouble == start && cJSON_IsNumber(de) &&
                de->valuedouble >= dl->valuedouble)
               end = (int)de->valuedouble;
         }
         cJSON_Delete(defs);
      }
      if (start > 5 && !sym)
         start -= 5;
      if (end - start > 120)
         end = start + 120;
      cJSON *item = cJSON_CreateObject();
      cJSON_AddStringToObject(item, "file_path", path);
      cJSON_AddNumberToObject(item, "line_start", start);
      cJSON_AddNumberToObject(item, "line_end", end);
      if (sym)
         cJSON_AddStringToObject(item, "symbol", sym);
      const char *snippet = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "snippet"));
      if (snippet)
         cJSON_AddStringToObject(item, "evidence", snippet);
      cJSON_AddNumberToObject(item, "score", score->valuedouble);
      cJSON_AddItemToArray(items, item);
   }
   cJSON_Delete(r);
   /* Answerable when the best hit is a definition or holds every word asked
    * about: evidence, not a score, which depends on the size of the tree. */
   int answerable = strong;
   cJSON_AddStringToObject(out, "verdict", answerable ? "answerable" : "no_answer");
   cJSON_AddStringToObject(out, "next",
                           answerable ? "read the spans in order (index span)"
                                      : "no strong match in this checkout; try other words, "
                                        "find_symbol, or search_memory for recorded reasoning");
   return out;
}

static cJSON *do_investigate(code_local_index_t *x, const cJSON *args)
{
   cJSON *queries = each(args, "query", "queries");
   const char *symbol = arg_str(args, "symbol");
   if (!cJSON_GetArraySize(queries) && symbol)
      cJSON_AddItemToArray(queries, cJSON_CreateString(symbol));
   if (!cJSON_GetArraySize(queries))
   {
      cJSON_Delete(queries);
      return missing("query");
   }
   cJSON *results = cJSON_CreateArray();
   const cJSON *q = NULL;
   cJSON_ArrayForEach(q, queries)
       cJSON_AddItemToArray(results, investigate_one(x, q->valuestring, symbol));
   cJSON_Delete(queries);
   return batch(results, "results");
}

typedef cJSON *(*local_tool_fn)(code_local_index_t *x, const cJSON *args);

static local_tool_fn handler(const char *tool, const cJSON *args)
{
   const char *command = arg_str(args, "command");
   if (strcmp(tool, "index") == 0)
   {
      if (!command)
         return NULL;
      if (strcmp(command, "find_callers") == 0)
         return do_callers;
      if (strcmp(command, "structure") == 0)
         return do_structure;
      if (strcmp(command, "span") == 0)
         return do_span;
      if (strcmp(command, "blast_radius") == 0)
         return do_blast;
      if (strcmp(command, "preview") == 0)
         return do_preview;
      if (strcmp(command, "hybrid") == 0)
         return do_hybrid;
      if (strcmp(command, "investigate") == 0)
         return do_investigate;
      if (strcmp(command, "find") == 0)
         return do_find;
      return NULL; /* graph analytics: memory, on the server */
   }
   if (strcmp(tool, "find_symbol") == 0)
      return do_find;
   if (strcmp(tool, "index_find_callers") == 0)
      return do_callers;
   if (strcmp(tool, "index_structure") == 0)
      return do_structure;
   if (strcmp(tool, "code_span_get") == 0)
      return do_span;
   if (strcmp(tool, "index_blast_radius") == 0)
      return do_blast;
   if (strcmp(tool, "preview_blast_radius") == 0)
      return do_preview;
   if (strcmp(tool, "index_hybrid") == 0)
      return do_hybrid;
   if (strcmp(tool, "index_investigate") == 0)
      return do_investigate;
   return NULL;
}

cJSON *code_local_tool_call(const char *tool, const cJSON *args, const char *cwd)
{
   if (!tool || !cwd || !cwd[0])
      return NULL;

   /* Unwrap call_tool(name="ast_grep_search", arguments={...}) as well as direct
    * ast_grep_search so structural search runs against the caller's local tree
    * even when aimee-server is remote/containerized. */
   const char *eff_tool = tool;
   const cJSON *eff_args = args;
   if (strcmp(tool, "call_tool") == 0 && cJSON_IsObject(args))
   {
      const char *inner = arg_str(args, "name");
      if (!inner || !inner[0])
         inner = arg_str(args, "tool");
      const cJSON *inner_args = cJSON_GetObjectItemCaseSensitive(args, "arguments");
      if (inner && inner[0] && cJSON_IsObject(inner_args))
      {
         eff_tool = inner;
         eff_args = inner_args;
      }
   }
   if (strcmp(eff_tool, "ast_grep_search") == 0 && cJSON_IsObject(eff_args))
   {
      const char *pat = arg_str(eff_args, "pattern");
      const char *lang = arg_str(eff_args, "lang");
      const char *path = arg_str(eff_args, "path");
      char *text = NULL;
      int is_err = 0;
      if (code_local_ast_grep_exec(pat, lang, path, cwd, &text, &is_err))
      {
         cJSON *res = cJSON_CreateObject();
         cJSON *content = cJSON_AddArrayToObject(res, "content");
         cJSON *block = cJSON_CreateObject();
         cJSON_AddStringToObject(block, "type", "text");
         cJSON_AddStringToObject(block, "text", text ? text : "");
         cJSON_AddItemToArray(content, block);
         if (is_err)
            cJSON_AddBoolToObject(res, "isError", 1);
         free(text);
         return res;
      }
      return NULL;
   }

   local_tool_fn fn = handler(tool, args);
   if (!fn)
      return NULL;
   const char *scope = arg_str(args, "scope");
   if (scope && strcmp(scope, "all") == 0)
      return NULL;
   char root[PATH_MAX];
   if (code_local_index_root(cwd, root, sizeof(root)) != 0)
      return NULL;
   /* Only a checkout is indexed implicitly: an agent in a home directory must not
    * index the whole of it. */
   char git[PATH_MAX + 8];
   struct stat st;
   snprintf(git, sizeof(git), "%s/.git", root);
   if (lstat(git, &st) != 0)
      return NULL;
   char err[512];
   code_local_index_t *x = code_local_index_open(root, 0, err, sizeof(err));
   if (!x)
   {
      cJSON *e = cJSON_CreateObject();
      cJSON_AddStringToObject(e, "error", err[0] ? err : "local code index unavailable");
      return tool_result(e, 1);
   }
   if (other_project(x, args))
   {
      code_local_index_close(x);
      return NULL;
   }
   cJSON *payload = fn(x, args);
   code_local_index_close(x);
   int is_error = payload && cJSON_GetObjectItemCaseSensitive(payload, "error") &&
                  !cJSON_GetObjectItemCaseSensitive(payload, "hits");
   return tool_result(payload, is_error);
}

#else /* !AIMEE_POSIX */

cJSON *code_local_tool_call(const char *tool, const cJSON *args, const char *cwd)
{
   (void)tool;
   (void)args;
   (void)cwd;
   return NULL;
}

int code_local_ast_grep_exec(const char *pattern, const char *lang, const char *path,
                             const char *cwd, char **text_out, int *is_error_out)
{
   (void)pattern;
   (void)lang;
   (void)path;
   (void)cwd;
   if (text_out)
      *text_out = NULL;
   if (is_error_out)
      *is_error_out = 0;
   return 0;
}

#endif
