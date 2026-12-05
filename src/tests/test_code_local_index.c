/* The local code index of a working tree (code_local_index.h) and the MCP code
 * tools answered from it (code_local_tools.h): what a checkout holds, including
 * untracked files, is found; ignored files are not; an edit re-parses only the
 * file edited; and questions about memory are left to the server. */
#include "code_local_index.h"
#include "code_local_tools.h"
#include "cJSON.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[512];
static char cache[512];

static void put(const char *rel, const char *text)
{
   char path[1024];
   snprintf(path, sizeof(path), "%s/%s", root, rel);
   FILE *f = fopen(path, "w");
   assert(f);
   fputs(text, f);
   fclose(f);
}

static void sh(const char *cmd)
{
   char line[2048];
   snprintf(line, sizeof(line), "cd '%s' && %s >/dev/null 2>&1", root, cmd);
   assert(system(line) == 0);
}

static code_local_index_t *open_index(void)
{
   char err[256];
   code_local_index_t *x = code_local_index_open(root, 0, err, sizeof(err));
   if (!x)
      fprintf(stderr, "open: %s\n", err);
   assert(x);
   return x;
}

static int stat_of(code_local_index_t *x, const char *key)
{
   cJSON *s = code_local_index_stats(x);
   int v = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(s, key));
   cJSON_Delete(s);
   return v;
}

static int count_hits(cJSON *r)
{
   int n = cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(r, "hits"));
   cJSON_Delete(r);
   return n;
}

static const char *hit_str(const cJSON *r, int i, const char *key)
{
   const cJSON *h = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(r, "hits"), i);
   return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, key));
}

static void setup(void)
{
   snprintf(root, sizeof(root), "%s/aimee-lci-tree-XXXXXX",
            getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
   snprintf(cache, sizeof(cache), "%s/aimee-lci-cache-XXXXXX",
            getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
   assert(mkdtemp(root) && mkdtemp(cache));
   assert(setenv("XDG_CACHE_HOME", cache, 1) == 0);
   sh("git init -q");
   put("util.c", "int util_square(int v)\n{\n   return v * v;\n}\n");
   put("main.c", "int util_square(int v);\n\nint main(void)\n{\n   return util_square(3);\n}\n");
   put("tool.py", "def render_report(rows):\n    return helper_format(rows)\n");
   put(".gitignore", "generated.c\n");
   put("generated.c", "int generated_only(void) { return 0; }\n");
   sh("git add util.c main.c tool.py .gitignore && git -c user.email=t@t -c user.name=t commit -qm "
      "init");
   put("draft.c", "int draft_untracked(void) { return util_square(2); }\n"); /* untracked */
}

static void test_first_open_and_queries(void)
{
   code_local_index_t *x = open_index();
   assert(stat_of(x, "files") == 4); /* util.c, main.c, tool.py, draft.c */
   assert(stat_of(x, "reused") == 0);

   cJSON *r = code_local_index_find(x, "util_square", 10);
   assert(count_hits(cJSON_Duplicate(r, 1)) >= 1);
   assert(strcmp(hit_str(r, 0, "file_path"), "util.c") == 0);
   cJSON_Delete(r);

   assert(count_hits(code_local_index_find(x, "render_report", 10)) == 1);
   assert(count_hits(code_local_index_find(x, "draft_untracked", 10)) == 1); /* untracked */
   assert(count_hits(code_local_index_find(x, "generated_only", 10)) == 0);  /* ignored */

   /* Callers come from both the committed and the untracked file. */
   assert(count_hits(code_local_index_calls(x, "util_square", 0, 10)) == 2);
   r = code_local_index_calls(x, "render_report", 1, 10);
   assert(strcmp(hit_str(r, 0, "callee"), "helper_format") == 0);
   cJSON_Delete(r);

   /* The definition ranks first for its own name. */
   r = code_local_index_search(x, "util square", 5);
   assert(strcmp(hit_str(r, 0, "file_path"), "util.c") == 0);
   cJSON_Delete(r);

   r = code_local_index_structure(x, "util.c");
   assert(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "found")));
   cJSON_Delete(r);

   r = code_local_index_blast_radius(x, "util.c", 50);
   const cJSON *dependents = cJSON_GetObjectItemCaseSensitive(r, "dependents");
   int has_main = 0;
   const cJSON *d = NULL;
   cJSON_ArrayForEach(d, dependents) if (strcmp(d->valuestring, "main.c") == 0) has_main = 1;
   assert(has_main);
   cJSON_Delete(r);

   r = code_local_index_span(x, "util.c", 1, 2, 10);
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "content")),
                 "int util_square(int v)\n{\n") == 0);
   cJSON_Delete(r);
   code_local_index_close(x);
}

static void test_reopen_reuses_and_edits_reparse_one(void)
{
   code_local_index_t *x = open_index();
   assert(stat_of(x, "parsed") == 0);
   assert(stat_of(x, "reused") == 4);
   code_local_index_close(x);

   /* A different size, so the change shows whatever the mtime resolution. */
   put("tool.py", "def render_summary(rows):\n    return 1\n\n\n");
   sh("rm draft.c");
   x = open_index();
   assert(stat_of(x, "parsed") == 1);
   assert(stat_of(x, "removed") == 1);
   assert(stat_of(x, "files") == 3);
   assert(count_hits(code_local_index_find(x, "render_report", 10)) == 0);
   assert(count_hits(code_local_index_find(x, "render_summary", 10)) == 1);
   assert(count_hits(code_local_index_calls(x, "util_square", 0, 10)) == 1);
   code_local_index_close(x);
}

static cJSON *tool_payload(cJSON *result)
{
   assert(result);
   const cJSON *block = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(result, "content"), 0);
   cJSON *payload =
       cJSON_Parse(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(block, "text")));
   cJSON_Delete(result);
   assert(payload);
   return payload;
}

static void test_mcp_tools_answer_locally(void)
{
   char sub[1024];
   snprintf(sub, sizeof(sub), "%s/nested", root);
   mkdir(sub, 0755);

   cJSON *args = cJSON_Parse("{\"identifier\":\"util_square\"}");
   cJSON *p = tool_payload(code_local_tool_call("find_symbol", args, sub));
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "mode")), "local") == 0);
   assert(strcmp(hit_str(p, 0, "file_path"), "util.c") == 0);
   cJSON_Delete(p);
   cJSON_Delete(args);

   args =
       cJSON_Parse("{\"command\":\"find_callers\",\"symbols\":[\"util_square\",\"nothing_here\"]}");
   p = tool_payload(code_local_tool_call("index", args, root));
   assert(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(p, "results")) == 2);
   cJSON_Delete(p);
   cJSON_Delete(args);

   args = cJSON_Parse("{\"command\":\"investigate\",\"query\":\"util square\"}");
   p = tool_payload(code_local_tool_call("index", args, root));
   assert(strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "verdict")),
                 "answerable") == 0);
   cJSON_Delete(p);
   cJSON_Delete(args);

   args = cJSON_Parse("{\"paths\":[\"util.c\"]}");
   p = tool_payload(code_local_tool_call("preview_blast_radius", args, root));
   assert(cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(p, "affected_count")) >= 1);
   cJSON_Delete(p);
   cJSON_Delete(args);

   /* Memory's questions stay with the server. */
   const char *server_calls[][2] = {
       {"find_symbol", "{\"identifier\":\"util_square\",\"scope\":\"all\"}"},
       {"find_symbol", "{\"identifier\":\"util_square\",\"project\":\"some-other-repo\"}"},
       {"index", "{\"command\":\"hubs\"}"},
       {"search_memory", "{\"query\":\"x\"}"},
   };
   for (size_t i = 0; i < sizeof(server_calls) / sizeof(server_calls[0]); i++)
   {
      args = cJSON_Parse(server_calls[i][1]);
      assert(code_local_tool_call(server_calls[i][0], args, root) == NULL);
      cJSON_Delete(args);
   }

   /* Outside a checkout nothing is indexed implicitly. The filesystem root
    * is outside every checkout, wherever the test's temporary directory is. */
   args = cJSON_Parse("{\"identifier\":\"util_square\"}");
   assert(code_local_tool_call("find_symbol", args, "/") == NULL);
   cJSON_Delete(args);
}

int main(void)
{
   setup();
   test_first_open_and_queries();
   test_reopen_reuses_and_edits_reparse_one();
   test_mcp_tools_answer_locally();

   char cmd[1200];
   snprintf(cmd, sizeof(cmd), "rm -rf '%s' '%s'", root, cache);
   (void)system(cmd);
   printf("code_local_index: ALL PASS\n");
   return 0;
}
