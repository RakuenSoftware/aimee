/* cli_local_index.c: DB-free local per-repo code index against the current
 * working tree. Cache lives in $XDG_CACHE_HOME/aimee/code-index/<hash>.json
 * (or $HOME/.cache/aimee/code-index/<hash>.json). */
#include "platform.h"
#include "cli_local_index.h"
#include "cJSON.h"
#include "client_constants.h"
#include "code_collect.h"
#include "code_extractors.h"
#include <aimee/workspace/identity.h>

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef AIMEE_POSIX
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

#define LOCAL_INDEX_VERSION 1

static int mkdir_p(const char *path)
{
   char buf[PATH_MAX];
   size_t n = strlen(path);
   if (n == 0 || n >= sizeof(buf))
      return -1;
   memcpy(buf, path, n + 1);
   for (char *p = buf + 1; *p; p++)
   {
      if (*p == '/')
      {
         *p = '\0';
         if (mkdir(buf, 0700) != 0 && errno != EEXIST)
            return -1;
         *p = '/';
      }
   }
   if (mkdir(buf, 0700) != 0 && errno != EEXIST)
      return -1;
   return 0;
}

static int find_repo_root(const char *hint, char *out, size_t cap)
{
   char start[PATH_MAX];
   if (hint && hint[0])
   {
      if (!realpath(hint, start))
         return -1;
   }
   else
   {
      if (!getcwd(start, sizeof(start)))
         return -1;
   }
   char cur[PATH_MAX];
   snprintf(cur, sizeof(cur), "%s", start);
   for (;;)
   {
      char gitp[PATH_MAX];
      int n = snprintf(gitp, sizeof(gitp), "%s/.git", cur);
      struct stat st;
      if (n > 0 && (size_t)n < sizeof(gitp) && stat(gitp, &st) == 0)
      {
         snprintf(out, cap, "%s", cur);
         return 0;
      }
      char *slash = strrchr(cur, '/');
      if (!slash || slash == cur)
         break;
      *slash = '\0';
   }
   snprintf(out, cap, "%s", start);
   return 0;
}

static void hash_root_hex(const char *s, char out[33])
{
   uint64_t h1 = 14695981039346656037ULL;
   uint64_t h2 = 0x6c62272e07bb0142ULL;
   for (const unsigned char *p = (const unsigned char *)s; *p; p++)
   {
      h1 ^= (uint64_t)*p;
      h1 *= 1099511628211ULL;
      h2 ^= (uint64_t)(*p ^ 0x5aU);
      h2 *= 1099511628211ULL;
   }
   snprintf(out, 33, "%016llx%016llx", (unsigned long long)h1, (unsigned long long)h2);
}

static int cache_path_for_root(const char *abs_root, char *out, size_t cap)
{
   char hash[33];
   hash_root_hex(abs_root, hash);
   const char *xdg = getenv("XDG_CACHE_HOME");
   const char *home = getenv("HOME");
   char dir[PATH_MAX];
   int n;
   if (xdg && xdg[0])
      n = snprintf(dir, sizeof(dir), "%s/aimee/code-index", xdg);
   else if (home && home[0])
      n = snprintf(dir, sizeof(dir), "%s/.cache/aimee/code-index", home);
   else
      n = snprintf(dir, sizeof(dir), "/tmp/aimee-code-index");
   if (n <= 0 || (size_t)n >= sizeof(dir))
      return -1;
   if (mkdir_p(dir) != 0)
      return -1;
   int m = snprintf(out, cap, "%s/%.32s.json", dir, hash);
   return (m > 0 && (size_t)m < cap) ? 0 : -1;
}

static char *read_file_all(const char *path, size_t max_bytes, size_t *len_out)
{
   FILE *fp = fopen(path, "rb");
   if (!fp)
      return NULL;
   struct stat st;
   if (fstat(fileno(fp), &st) != 0 || st.st_size < 0 || (size_t)st.st_size > max_bytes)
   {
      fclose(fp);
      return NULL;
   }
   size_t sz = (size_t)st.st_size;
   char *buf = malloc(sz + 1);
   if (!buf)
   {
      fclose(fp);
      return NULL;
   }
   size_t got = fread(buf, 1, sz, fp);
   fclose(fp);
   buf[got] = '\0';
   if (len_out)
      *len_out = got;
   return buf;
}

static int write_file_atomic(const char *path, const char *data, size_t len)
{
   char tmp[PATH_MAX];
   int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
   if (n <= 0 || (size_t)n >= sizeof(tmp))
      return -1;
   FILE *fp = fopen(tmp, "wb");
   if (!fp)
      return -1;
   size_t wrote = fwrite(data, 1, len, fp);
   int close_rc = fclose(fp);
   if (wrote != len || close_rc != 0)
   {
      unlink(tmp);
      return -1;
   }
   if (rename(tmp, path) != 0)
   {
      unlink(tmp);
      return -1;
   }
   return 0;
}

static unsigned long fnv1a(const char *s)
{
   unsigned long h = 1469598103934665603ULL;
   for (const unsigned char *p = (const unsigned char *)s; *p; p++)
   {
      h ^= (unsigned long)*p;
      h *= 1099511628211ULL;
   }
   return h;
}

typedef struct
{
   const char **keys;
   cJSON **vals;
   size_t cap;
} path_map_t;

static int path_map_init(path_map_t *m, size_t expected)
{
   size_t cap = 64;
   while (cap < expected * 2 + 16)
      cap *= 2;
   m->keys = calloc(cap, sizeof(*m->keys));
   m->vals = calloc(cap, sizeof(*m->vals));
   if (!m->keys || !m->vals)
   {
      free(m->keys);
      free(m->vals);
      m->keys = NULL;
      m->vals = NULL;
      m->cap = 0;
      return -1;
   }
   m->cap = cap;
   return 0;
}

static void path_map_free(path_map_t *m)
{
   free(m->keys);
   free(m->vals);
   m->keys = NULL;
   m->vals = NULL;
   m->cap = 0;
}

static void path_map_put(path_map_t *m, const char *k, cJSON *v)
{
   if (!m->cap || !k)
      return;
   size_t idx = (size_t)(fnv1a(k) & (m->cap - 1));
   while (m->keys[idx])
   {
      if (strcmp(m->keys[idx], k) == 0)
      {
         m->vals[idx] = v;
         return;
      }
      idx = (idx + 1) & (m->cap - 1);
   }
   m->keys[idx] = k;
   m->vals[idx] = v;
}

static cJSON *path_map_get(const path_map_t *m, const char *k)
{
   if (!m->cap || !k)
      return NULL;
   size_t idx = (size_t)(fnv1a(k) & (m->cap - 1));
   while (m->keys[idx])
   {
      if (strcmp(m->keys[idx], k) == 0)
         return m->vals[idx];
      idx = (idx + 1) & (m->cap - 1);
   }
   return NULL;
}

static cJSON *extract_local_file_entry(const char *rel_path, const char *content, long long mtime,
                                       long long size)
{
   const char *ext = strrchr(rel_path, '.');
   if (!ext)
      ext = "";
   cJSON *entry = cJSON_CreateObject();
   if (!entry)
      return NULL;
   cJSON_AddStringToObject(entry, "path", rel_path);
   cJSON_AddNumberToObject(entry, "mtime", (double)mtime);
   cJSON_AddNumberToObject(entry, "size", (double)size);
   char identity[MAX_PATH_LEN] = "";
   (void)code_path_import_identity(rel_path, identity, sizeof(identity));
   cJSON_AddStringToObject(entry, "module_identity", identity);

   definition_t defs[256];
   int nd = extract_definitions(ext, content, defs, 256);
   cJSON *darr = cJSON_AddArrayToObject(entry, "definitions");
   for (int i = 0; i < nd; i++)
   {
      cJSON *d = cJSON_CreateObject();
      cJSON_AddStringToObject(d, "name", defs[i].name);
      cJSON_AddStringToObject(d, "kind", defs[i].kind);
      cJSON_AddNumberToObject(d, "line", defs[i].line);
      cJSON_AddNumberToObject(d, "line_end", defs[i].line_end);
      cJSON_AddItemToArray(darr, d);
   }

   call_ref_t calls[512];
   int nc = extract_calls(ext, content, calls, 512);
   cJSON *carr = cJSON_AddArrayToObject(entry, "calls");
   for (int i = 0; i < nc; i++)
   {
      cJSON *c = cJSON_CreateObject();
      cJSON_AddStringToObject(c, "caller", calls[i].caller);
      cJSON_AddStringToObject(c, "callee", calls[i].callee);
      cJSON_AddNumberToObject(c, "line", calls[i].line);
      cJSON_AddItemToArray(carr, c);
   }

   char *imports[128];
   int sys_imp[128] = {0};
   int ni = extract_imports_sys(ext, content, imports, sys_imp, 128);
   cJSON *iarr = cJSON_AddArrayToObject(entry, "imports");
   for (int i = 0; i < ni; i++)
   {
      if (!sys_imp[i] &&
          code_import_identity(rel_path, imports[i], identity, sizeof(identity)) == 0)
         cJSON_AddItemToArray(iarr, cJSON_CreateString(identity));
      free(imports[i]);
   }
   return entry;
}

typedef struct
{
   const char *abs_root;
   const path_map_t *old_map;
   cJSON *new_files;
   int reused;
   int parsed;
   int force;
} scan_ctx_t;

static int local_scan_cb(const char *rel_path, const char *content, void *vctx)
{
   scan_ctx_t *ctx = (scan_ctx_t *)vctx;
   char full[PATH_MAX];
   int n = snprintf(full, sizeof(full), "%s/%s", ctx->abs_root, rel_path);
   if (n <= 0 || (size_t)n >= sizeof(full))
      return 0;
   struct stat st;
   long long mtime = 0, sz = (long long)strlen(content);
   if (stat(full, &st) == 0)
   {
      mtime = (long long)st.st_mtime;
      sz = (long long)st.st_size;
   }
   if (!ctx->force && ctx->old_map)
   {
      cJSON *prev = path_map_get(ctx->old_map, rel_path);
      if (prev)
      {
         cJSON *pm = cJSON_GetObjectItemCaseSensitive(prev, "mtime");
         cJSON *ps = cJSON_GetObjectItemCaseSensitive(prev, "size");
         if (cJSON_IsNumber(pm) && cJSON_IsNumber(ps) && (long long)pm->valuedouble == mtime &&
             (long long)ps->valuedouble == sz)
         {
            cJSON *dup = cJSON_Duplicate(prev, 1);
            if (dup)
            {
               cJSON_AddItemToArray(ctx->new_files, dup);
               ctx->reused++;
               return 0;
            }
         }
      }
   }
   cJSON *entry = extract_local_file_entry(rel_path, content, mtime, sz);
   if (entry)
   {
      cJSON_AddItemToArray(ctx->new_files, entry);
      ctx->parsed++;
   }
   return 0;
}

static int load_or_refresh_index(const char *abs_root, int force, cJSON **out_doc,
                                 char *cache_path_out, size_t cache_cap, int *parsed_out,
                                 int *reused_out)
{
   char cache_path[PATH_MAX];
   if (cache_path_for_root(abs_root, cache_path, sizeof(cache_path)) != 0)
      return -1;
   if (cache_path_out && cache_cap)
      snprintf(cache_path_out, cache_cap, "%s", cache_path);

   cJSON *old_doc = NULL;
   path_map_t old_map = {0};
   int old_count = 0;
   if (!force)
   {
      char *raw = read_file_all(cache_path, 128 * 1024 * 1024, NULL);
      if (raw)
      {
         old_doc = cJSON_Parse(raw);
         free(raw);
         cJSON *ver = old_doc ? cJSON_GetObjectItemCaseSensitive(old_doc, "version") : NULL;
         cJSON *ofiles = old_doc ? cJSON_GetObjectItemCaseSensitive(old_doc, "files") : NULL;
         if (!cJSON_IsNumber(ver) || (int)ver->valuedouble != LOCAL_INDEX_VERSION ||
             !cJSON_IsArray(ofiles))
         {
            cJSON_Delete(old_doc);
            old_doc = NULL;
         }
         else
         {
            old_count = cJSON_GetArraySize(ofiles);
            if (path_map_init(&old_map, (size_t)old_count) == 0)
            {
               cJSON *it = NULL;
               cJSON_ArrayForEach(it, ofiles)
               {
                  const char *p =
                      cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "path"));
                  if (p)
                     path_map_put(&old_map, p, it);
               }
            }
         }
      }
   }

   cJSON *new_files = cJSON_CreateArray();
   if (!new_files)
   {
      path_map_free(&old_map);
      cJSON_Delete(old_doc);
      return -1;
   }

   scan_ctx_t ctx = {
       .abs_root = abs_root,
       .old_map = old_doc ? &old_map : NULL,
       .new_files = new_files,
       .reused = 0,
       .parsed = 0,
       .force = force,
   };
   code_collect_files_working_tree_cb(abs_root, local_scan_cb, &ctx);

   int new_count = cJSON_GetArraySize(new_files);
   int dirty = (old_doc == NULL) || force || ctx.parsed > 0 || new_count != old_count;

   char project[128] = "";
   if (workspace_repo_identity(abs_root, project, sizeof(project), NULL, 0) != 0 || !project[0])
   {
      const char *slash = strrchr(abs_root, '/');
      snprintf(project, sizeof(project), "%s", (slash && slash[1]) ? slash + 1 : abs_root);
   }

   cJSON *doc = cJSON_CreateObject();
   cJSON_AddNumberToObject(doc, "version", LOCAL_INDEX_VERSION);
   cJSON_AddStringToObject(doc, "project", project);
   cJSON_AddStringToObject(doc, "root", abs_root);
   char ts[32];
   time_t now = time(NULL);
   struct tm gmt;
   gmtime_r(&now, &gmt);
   strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%SZ", &gmt);
   cJSON_AddStringToObject(doc, "scanned_at", ts);
   cJSON_AddItemToObject(doc, "files", new_files);

   if (dirty)
   {
      char *encoded = cJSON_PrintUnformatted(doc);
      if (encoded)
      {
         (void)write_file_atomic(cache_path, encoded, strlen(encoded));
         free(encoded);
      }
   }

   path_map_free(&old_map);
   cJSON_Delete(old_doc);
   if (parsed_out)
      *parsed_out = ctx.parsed;
   if (reused_out)
      *reused_out = ctx.reused;
   *out_doc = doc;
   return 0;
}

static int str_icontains(const char *hay, const char *needle)
{
   if (!hay || !needle || !needle[0])
      return 0;
   size_t nlen = strlen(needle);
   for (const char *p = hay; *p; p++)
   {
      size_t i = 0;
      while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i]))
         i++;
      if (i == nlen)
         return 1;
   }
   return 0;
}

static int str_ieq(const char *a, const char *b)
{
   if (!a || !b)
      return 0;
   while (*a && *b)
   {
      if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
         return 0;
      a++;
      b++;
   }
   return *a == '\0' && *b == '\0';
}

static const char *normalize_rel_path(const char *abs_root, const char *arg, char *buf, size_t cap)
{
   if (!arg || !arg[0])
      return "";
   size_t rlen = strlen(abs_root);
   if (strncmp(arg, abs_root, rlen) == 0 && arg[rlen] == '/')
      arg += rlen + 1;
   while (arg[0] == '.' && arg[1] == '/')
      arg += 2;
   snprintf(buf, cap, "%s", arg);
   return buf;
}

static void print_json_and_free(cJSON *obj)
{
   char *s = cJSON_PrintUnformatted(obj);
   if (s)
   {
      puts(s);
      free(s);
   }
   cJSON_Delete(obj);
}

static int cmd_local_scan(const char *abs_root, int force, int json_output)
{
   cJSON *doc = NULL;
   char cache_path[PATH_MAX] = "";
   int parsed = 0, reused = 0;
   if (load_or_refresh_index(abs_root, force, &doc, cache_path, sizeof(cache_path), &parsed,
                             &reused) != 0)
   {
      fprintf(stderr, "aimee: local index scan failed for '%s'\n", abs_root);
      return 1;
   }
   const char *project = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "project"));
   cJSON *files = cJSON_GetObjectItemCaseSensitive(doc, "files");
   int nfiles = cJSON_GetArraySize(files);
   int ndefs = 0, ncalls = 0;
   cJSON *f = NULL;
   cJSON_ArrayForEach(f, files)
   {
      ndefs += cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(f, "definitions"));
      ncalls += cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(f, "calls"));
   }
   if (json_output)
   {
      cJSON *out = cJSON_CreateObject();
      cJSON_AddStringToObject(out, "mode", "local");
      cJSON_AddStringToObject(out, "project", project ? project : "");
      cJSON_AddStringToObject(out, "root", abs_root);
      cJSON_AddStringToObject(out, "cache", cache_path);
      cJSON_AddNumberToObject(out, "files", nfiles);
      cJSON_AddNumberToObject(out, "parsed", parsed);
      cJSON_AddNumberToObject(out, "reused", reused);
      cJSON_AddNumberToObject(out, "definitions", ndefs);
      cJSON_AddNumberToObject(out, "calls", ncalls);
      print_json_and_free(out);
   }
   else
   {
      printf("local index: %s (%s)\n  files: %d (%d parsed, %d cached)\n  definitions: %d  calls: "
             "%d\n  cache: %s\n",
             project ? project : "?", abs_root, nfiles, parsed, reused, ndefs, ncalls, cache_path);
   }
   cJSON_Delete(doc);
   return 0;
}

static int cmd_local_find(const char *abs_root, const char *ident, int max_results, int json_output)
{
   cJSON *doc = NULL;
   if (load_or_refresh_index(abs_root, 0, &doc, NULL, 0, NULL, NULL) != 0)
      return 1;
   const char *project = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "project"));
   cJSON *files = cJSON_GetObjectItemCaseSensitive(doc, "files");
   cJSON *hits = cJSON_CreateArray();
   for (int pass = 0; pass < 2 && cJSON_GetArraySize(hits) == 0; pass++)
   {
      cJSON *f = NULL;
      cJSON_ArrayForEach(f, files)
      {
         const char *fpath = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "path"));
         cJSON *defs = cJSON_GetObjectItemCaseSensitive(f, "definitions");
         cJSON *d = NULL;
         cJSON_ArrayForEach(d, defs)
         {
            const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "name"));
            if (!name)
               continue;
            int match = (pass == 0) ? str_ieq(name, ident) : str_icontains(name, ident);
            if (!match)
               continue;
            cJSON *h = cJSON_CreateObject();
            cJSON_AddStringToObject(h, "project", project ? project : "");
            cJSON_AddStringToObject(h, "file_path", fpath ? fpath : "");
            cJSON_AddNumberToObject(h, "line",
                                    cJSON_GetObjectItemCaseSensitive(d, "line")->valuedouble);
            cJSON_AddNumberToObject(h, "line_end",
                                    cJSON_GetObjectItemCaseSensitive(d, "line_end")->valuedouble);
            cJSON_AddStringToObject(
                h, "kind", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "kind")));
            cJSON_AddStringToObject(h, "name", name);
            cJSON_AddItemToArray(hits, h);
            if (cJSON_GetArraySize(hits) >= max_results)
               break;
         }
         if (cJSON_GetArraySize(hits) >= max_results)
            break;
      }
   }
   if (json_output)
   {
      cJSON *out = cJSON_CreateObject();
      cJSON_AddStringToObject(out, "mode", "local");
      cJSON_AddItemToObject(out, "hits", hits);
      print_json_and_free(out);
   }
   else
   {
      if (cJSON_GetArraySize(hits) == 0)
         printf("(no definitions matching '%s' in local tree)\n", ident);
      cJSON *h = NULL;
      cJSON_ArrayForEach(h, hits)
      {
         printf("  %s:%d  %-12s [%s]\n",
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "file_path")),
                (int)cJSON_GetObjectItemCaseSensitive(h, "line")->valuedouble,
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "kind")),
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "project")));
      }
      cJSON_Delete(hits);
   }
   cJSON_Delete(doc);
   return 0;
}

static int cmd_local_callers(const char *abs_root, const char *symbol, int max_results,
                             int json_output)
{
   cJSON *doc = NULL;
   if (load_or_refresh_index(abs_root, 0, &doc, NULL, 0, NULL, NULL) != 0)
      return 1;
   const char *project = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "project"));
   cJSON *files = cJSON_GetObjectItemCaseSensitive(doc, "files");
   cJSON *hits = cJSON_CreateArray();
   cJSON *f = NULL;
   cJSON_ArrayForEach(f, files)
   {
      const char *fpath = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "path"));
      cJSON *calls = cJSON_GetObjectItemCaseSensitive(f, "calls");
      cJSON *c = NULL;
      cJSON_ArrayForEach(c, calls)
      {
         const char *callee = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "callee"));
         if (!callee || strcmp(callee, symbol) != 0)
            continue;
         const char *caller = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "caller"));
         cJSON *h = cJSON_CreateObject();
         cJSON_AddStringToObject(h, "project", project ? project : "");
         cJSON_AddStringToObject(h, "file_path", fpath ? fpath : "");
         cJSON_AddStringToObject(h, "caller", caller ? caller : "");
         cJSON_AddNumberToObject(h, "line",
                                 cJSON_GetObjectItemCaseSensitive(c, "line")->valuedouble);
         cJSON_AddItemToArray(hits, h);
         if (cJSON_GetArraySize(hits) >= max_results)
            break;
      }
      if (cJSON_GetArraySize(hits) >= max_results)
         break;
   }
   if (json_output)
   {
      cJSON *out = cJSON_CreateObject();
      cJSON_AddStringToObject(out, "mode", "local");
      cJSON_AddItemToObject(out, "hits", hits);
      print_json_and_free(out);
   }
   else
   {
      if (cJSON_GetArraySize(hits) == 0)
         printf("(no callers of '%s' in local tree)\n", symbol);
      cJSON *h = NULL;
      cJSON_ArrayForEach(h, hits)
      {
         printf("  %s:%d  %s  [%s]\n",
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "file_path")),
                (int)cJSON_GetObjectItemCaseSensitive(h, "line")->valuedouble,
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "caller")),
                cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(h, "project")));
      }
      cJSON_Delete(hits);
   }
   cJSON_Delete(doc);
   return 0;
}

static int cmd_local_structure(const char *abs_root, const char *file_arg, int json_output)
{
   cJSON *doc = NULL;
   if (load_or_refresh_index(abs_root, 0, &doc, NULL, 0, NULL, NULL) != 0)
      return 1;
   char rel[PATH_MAX];
   normalize_rel_path(abs_root, file_arg, rel, sizeof(rel));
   cJSON *files = cJSON_GetObjectItemCaseSensitive(doc, "files");
   cJSON *found = NULL;
   cJSON *f = NULL;
   cJSON_ArrayForEach(f, files)
   {
      const char *p = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "path"));
      if (p && strcmp(p, rel) == 0)
      {
         found = f;
         break;
      }
   }
   if (json_output)
   {
      cJSON *out = cJSON_CreateObject();
      cJSON_AddStringToObject(out, "mode", "local");
      cJSON_AddStringToObject(out, "file_path", rel);
      cJSON_AddItemToObject(
          out, "definitions",
          found ? cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(found, "definitions"), 1)
                : cJSON_CreateArray());
      cJSON_AddItemToObject(
          out, "imports",
          found ? cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(found, "imports"), 1)
                : cJSON_CreateArray());
      cJSON_AddItemToObject(
          out, "calls",
          found ? cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(found, "calls"), 1)
                : cJSON_CreateArray());
      print_json_and_free(out);
   }
   else
   {
      if (!found)
      {
         printf("(file '%s' not found in local index)\n", rel);
      }
      else
      {
         printf("Structure: %s\n", rel);
         cJSON *defs = cJSON_GetObjectItemCaseSensitive(found, "definitions");
         cJSON *d = NULL;
         cJSON_ArrayForEach(d, defs)
         {
            printf("  L%-5d %-12s %s\n",
                   (int)cJSON_GetObjectItemCaseSensitive(d, "line")->valuedouble,
                   cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "kind")),
                   cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "name")));
         }
      }
   }
   cJSON_Delete(doc);
   return 0;
}

static int cmd_local_span(const char *abs_root, const char *file_arg, int line_start, int line_end,
                          int max_lines, int json_output)
{
   char rel[PATH_MAX];
   normalize_rel_path(abs_root, file_arg, rel, sizeof(rel));
   char full[PATH_MAX];
   int n = snprintf(full, sizeof(full), "%s/%s", abs_root, rel);
   if (n <= 0 || (size_t)n >= sizeof(full))
      return 1;
   FILE *fp = fopen(full, "r");
   if (!fp)
   {
      fprintf(stderr, "aimee: index span: cannot open '%s'\n", full);
      return 1;
   }
   if (line_start < 1)
      line_start = 1;
   if (max_lines < 1 || max_lines > 500)
      max_lines = 120;
   if (line_end < line_start)
      line_end = line_start + max_lines - 1;
   if (line_end - line_start + 1 > max_lines)
      line_end = line_start + max_lines - 1;

   char line[4096];
   int lineno = 0;
   size_t cap = 4096, len = 0;
   char *buf = malloc(cap);
   if (!buf)
   {
      fclose(fp);
      return 1;
   }
   buf[0] = '\0';
   while (fgets(line, sizeof(line), fp))
   {
      lineno++;
      if (lineno < line_start)
         continue;
      if (lineno > line_end)
         break;
      size_t ll = strlen(line);
      if (len + ll + 1 > cap)
      {
         size_t ncap = cap * 2;
         while (ncap < len + ll + 1)
            ncap *= 2;
         char *nb = realloc(buf, ncap);
         if (!nb)
            break;
         buf = nb;
         cap = ncap;
      }
      memcpy(buf + len, line, ll + 1);
      len += ll;
   }
   fclose(fp);

   if (json_output)
   {
      cJSON *out = cJSON_CreateObject();
      cJSON_AddStringToObject(out, "mode", "local");
      cJSON_AddStringToObject(out, "file_path", rel);
      cJSON_AddNumberToObject(out, "line_start", line_start);
      cJSON_AddNumberToObject(out, "line_end", lineno < line_end ? lineno : line_end);
      cJSON_AddStringToObject(out, "content", buf);
      print_json_and_free(out);
   }
   else
   {
      printf("%s:%d-%d\n%s", rel, line_start, lineno < line_end ? lineno : line_end, buf);
   }
   free(buf);
   return 0;
}

static int file_defines_symbol(const cJSON *file, const char *sym)
{
   const cJSON *defs = cJSON_GetObjectItemCaseSensitive(file, "definitions");
   const cJSON *d = NULL;
   cJSON_ArrayForEach(d, defs)
   {
      const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "name"));
      if (name && strcmp(name, sym) == 0)
         return 1;
   }
   return 0;
}

static int file_references_target(const cJSON *src, const cJSON *tgt)
{
   const char *tgt_mod =
       cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tgt, "module_identity"));
   if (tgt_mod && tgt_mod[0])
   {
      const cJSON *imps = cJSON_GetObjectItemCaseSensitive(src, "imports");
      const cJSON *im = NULL;
      cJSON_ArrayForEach(im, imps)
      {
         const char *iv = cJSON_GetStringValue(im);
         if (iv && strcmp(iv, tgt_mod) == 0)
            return 1;
      }
   }
   const cJSON *calls = cJSON_GetObjectItemCaseSensitive(src, "calls");
   const cJSON *c = NULL;
   cJSON_ArrayForEach(c, calls)
   {
      const char *callee = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "callee"));
      if (callee && callee[0] && file_defines_symbol(tgt, callee))
         return 1;
   }
   return 0;
}

static int cmd_local_blast_radius(const char *abs_root, const char *file_arg, int json_output)
{
   cJSON *doc = NULL;
   if (load_or_refresh_index(abs_root, 0, &doc, NULL, 0, NULL, NULL) != 0)
      return 1;
   char rel[PATH_MAX];
   normalize_rel_path(abs_root, file_arg, rel, sizeof(rel));
   cJSON *files = cJSON_GetObjectItemCaseSensitive(doc, "files");
   cJSON *target = NULL;
   cJSON *f = NULL;
   cJSON_ArrayForEach(f, files)
   {
      const char *p = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "path"));
      if (p && strcmp(p, rel) == 0)
      {
         target = f;
         break;
      }
   }
   cJSON *deps = cJSON_CreateArray();
   cJSON *dependents = cJSON_CreateArray();
   if (target)
   {
      cJSON_ArrayForEach(f, files)
      {
         if (f == target)
            continue;
         const char *p = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "path"));
         if (!p)
            continue;
         if (cJSON_GetArraySize(deps) < 64 && file_references_target(target, f))
            cJSON_AddItemToArray(deps, cJSON_CreateString(p));
         if (cJSON_GetArraySize(dependents) < 64 && file_references_target(f, target))
            cJSON_AddItemToArray(dependents, cJSON_CreateString(p));
      }
   }
   if (json_output)
   {
      cJSON *out = cJSON_CreateObject();
      cJSON_AddStringToObject(out, "mode", "local");
      cJSON_AddStringToObject(out, "file", rel);
      cJSON_AddItemToObject(out, "dependencies", deps);
      cJSON_AddItemToObject(out, "dependents", dependents);
      print_json_and_free(out);
   }
   else
   {
      printf("Blast radius (local): %s\n", rel);
      printf("  dependencies (%d):\n", cJSON_GetArraySize(deps));
      cJSON *it = NULL;
      cJSON_ArrayForEach(it, deps) printf("    %s\n", cJSON_GetStringValue(it));
      printf("  dependents (%d):\n", cJSON_GetArraySize(dependents));
      cJSON_ArrayForEach(it, dependents) printf("    %s\n", cJSON_GetStringValue(it));
      cJSON_Delete(deps);
      cJSON_Delete(dependents);
   }
   cJSON_Delete(doc);
   return 0;
}

typedef struct
{
   const char *path;
   double score;
   int line;
   char matched_sym[128];
} local_hit_t;

static int cmp_local_hit(const void *a, const void *b)
{
   const local_hit_t *ha = (const local_hit_t *)a;
   const local_hit_t *hb = (const local_hit_t *)b;
   if (hb->score > ha->score)
      return 1;
   if (hb->score < ha->score)
      return -1;
   return strcmp(ha->path, hb->path);
}

static int cmd_local_hybrid(const char *abs_root, const char *query, int max_results,
                            int json_output)
{
   cJSON *doc = NULL;
   if (load_or_refresh_index(abs_root, 0, &doc, NULL, 0, NULL, NULL) != 0)
      return 1;
   const char *project = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "project"));
   cJSON *files = cJSON_GetObjectItemCaseSensitive(doc, "files");

   /* Split query into whitespace-separated tokens (up to 16). */
   char qcopy[512];
   snprintf(qcopy, sizeof(qcopy), "%s", query);
   char *tokens[16];
   int ntok = 0;
   char *save = NULL;
   for (char *tok = strtok_r(qcopy, " \t\r\n", &save); tok && ntok < 16;
        tok = strtok_r(NULL, " \t\r\n", &save))
      tokens[ntok++] = tok;

   int nfiles = cJSON_GetArraySize(files);
   local_hit_t *hits = calloc((size_t)(nfiles > 0 ? nfiles : 1), sizeof(*hits));
   int nhits = 0;
   cJSON *f = NULL;
   cJSON_ArrayForEach(f, files)
   {
      const char *fpath = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "path"));
      if (!fpath)
         continue;
      double score = 0.0;
      int best_line = 1;
      char best_sym[128] = "";
      int tok_hits[16] = {0};

      if (str_icontains(fpath, query))
         score += 8.0;
      for (int t = 0; t < ntok; t++)
      {
         if (str_icontains(fpath, tokens[t]))
         {
            score += 3.0;
            tok_hits[t] = 1;
         }
      }

      cJSON *defs = cJSON_GetObjectItemCaseSensitive(f, "definitions");
      cJSON *d = NULL;
      int def_tok_bonus[16] = {0};
      cJSON_ArrayForEach(d, defs)
      {
         const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "name"));
         if (!name)
            continue;
         if (str_ieq(name, query))
         {
            score += 12.0;
            best_line = (int)cJSON_GetObjectItemCaseSensitive(d, "line")->valuedouble;
            snprintf(best_sym, sizeof(best_sym), "%s", name);
         }
         else if (str_icontains(name, query))
         {
            score += 6.0;
            if (!best_sym[0])
            {
               best_line = (int)cJSON_GetObjectItemCaseSensitive(d, "line")->valuedouble;
               snprintf(best_sym, sizeof(best_sym), "%s", name);
            }
         }
         else
         {
            for (int t = 0; t < ntok; t++)
            {
               if (str_icontains(name, tokens[t]))
               {
                  tok_hits[t] = 1;
                  if (def_tok_bonus[t] < 3)
                  {
                     score += 2.0;
                     def_tok_bonus[t]++;
                  }
                  if (!best_sym[0])
                  {
                     best_line = (int)cJSON_GetObjectItemCaseSensitive(d, "line")->valuedouble;
                     snprintf(best_sym, sizeof(best_sym), "%s", name);
                  }
               }
            }
         }
      }

      cJSON *calls = cJSON_GetObjectItemCaseSensitive(f, "calls");
      cJSON *c = NULL;
      int call_tok_bonus[16] = {0};
      cJSON_ArrayForEach(c, calls)
      {
         const char *callee = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "callee"));
         if (!callee)
            continue;
         if (str_ieq(callee, query))
            score += 3.0;
         else
         {
            for (int t = 0; t < ntok; t++)
            {
               if (str_icontains(callee, tokens[t]))
               {
                  tok_hits[t] = 1;
                  if (call_tok_bonus[t] < 2)
                  {
                     score += 0.5;
                     call_tok_bonus[t]++;
                  }
               }
            }
         }
      }

      if (ntok > 1)
      {
         int covered = 0;
         for (int t = 0; t < ntok; t++)
            covered += tok_hits[t];
         if (covered == ntok)
            score += 10.0;
      }

      if (score > 0.0)
      {
         hits[nhits].path = fpath;
         hits[nhits].score = score;
         hits[nhits].line = best_line;
         snprintf(hits[nhits].matched_sym, sizeof(hits[nhits].matched_sym), "%s", best_sym);
         nhits++;
      }
   }

   /* Lexical on-disk fallback when symbol/path matching found nothing. */
   if (nhits == 0)
   {
      cJSON_ArrayForEach(f, files)
      {
         const char *fpath = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "path"));
         if (!fpath)
            continue;
         char full[PATH_MAX];
         int n = snprintf(full, sizeof(full), "%s/%s", abs_root, fpath);
         if (n <= 0 || (size_t)n >= sizeof(full))
            continue;
         char *body = read_file_all(full, CODE_COLLECT_MAX_FILE_BYTES, NULL);
         if (!body)
            continue;
         double score = 0.0;
         if (str_icontains(body, query))
            score += 3.0;
         else
         {
            int matched = 0;
            for (int t = 0; t < ntok; t++)
               if (str_icontains(body, tokens[t]))
                  matched++;
            if (matched == ntok && ntok > 0)
               score += 1.0 + 0.5 * (double)matched;
         }
         free(body);
         if (score > 0.0)
         {
            hits[nhits].path = fpath;
            hits[nhits].score = score;
            hits[nhits].line = 1;
            nhits++;
         }
      }
   }

   qsort(hits, (size_t)nhits, sizeof(*hits), cmp_local_hit);
   if (nhits > max_results)
      nhits = max_results;

   cJSON *arr = cJSON_CreateArray();
   for (int i = 0; i < nhits; i++)
   {
      cJSON *h = cJSON_CreateObject();
      cJSON_AddStringToObject(h, "project", project ? project : "");
      cJSON_AddStringToObject(h, "file_path", hits[i].path);
      cJSON_AddNumberToObject(h, "line", hits[i].line);
      cJSON_AddNumberToObject(h, "score", hits[i].score);
      cJSON_AddStringToObject(h, "source", "local");
      if (hits[i].matched_sym[0])
         cJSON_AddStringToObject(h, "symbol", hits[i].matched_sym);
      cJSON_AddItemToArray(arr, h);
   }

   if (json_output)
   {
      cJSON *out = cJSON_CreateObject();
      cJSON_AddStringToObject(out, "mode", "local");
      cJSON_AddItemToObject(out, "hits", arr);
      cJSON_AddItemToObject(out, "results", cJSON_Duplicate(arr, 1));
      print_json_and_free(out);
   }
   else
   {
      if (nhits == 0)
         printf("(no matches for '%s' in local tree)\n", query);
      for (int i = 0; i < nhits; i++)
      {
         printf("  %s:%d  score=%.1f%s%s  [%s]\n", hits[i].path, hits[i].line, hits[i].score,
                hits[i].matched_sym[0] ? "  " : "", hits[i].matched_sym, project ? project : "?");
      }
      cJSON_Delete(arr);
   }
   free(hits);
   cJSON_Delete(doc);
   return 0;
}

int cli_local_index_check_remote_eligible(const char *abs_root, char *ref_out, size_t ref_cap,
                                          char *branch_out, size_t branch_cap, int quiet)
{
   char reason[256];
   if (code_collect_remote_default_ref(abs_root, ref_out, ref_cap, branch_out, branch_cap, reason,
                                       sizeof(reason)) != 0)
   {
      if (!quiet)
         fprintf(stderr,
                 "aimee: skipping remote code index for '%s' (%s)\n"
                 "  Only the repository's default branch is indexed remotely; local 'aimee index' "
                 "indexes the current working tree.\n",
                 abs_root, reason[0] ? reason : "not eligible");
      return -1;
   }
   return 0;
}

int cli_local_index_dispatch(int sub_argc, char **sub_argv, int json_output)
{
   if (sub_argc < 1 || !sub_argv[0])
      return -1;
   const char *sub = sub_argv[0];

   /* Check escape hatches that explicitly request remote / cross-repo queries. */
   int force = 0;
   int max_results = 20;
   int line_start = 1, line_end = 0, max_lines = 120;
   const char *pos[4] = {NULL, NULL, NULL, NULL};
   int npos = 0;
   for (int i = 1; i < sub_argc; i++)
   {
      const char *a = sub_argv[i];
      if (!a)
         continue;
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
      {
         force = 1;
         continue;
      }
      if (strcmp(a, "--json") == 0)
      {
         json_output = 1;
         continue;
      }
      if ((strcmp(a, "--max-results") == 0 || strcmp(a, "--limit") == 0) && i + 1 < sub_argc)
      {
         int v = atoi(sub_argv[++i]);
         if (v > 0 && v <= 200)
            max_results = v;
         continue;
      }
      if ((strcmp(a, "--start") == 0 || strcmp(a, "--line-start") == 0) && i + 1 < sub_argc)
      {
         line_start = atoi(sub_argv[++i]);
         continue;
      }
      if ((strcmp(a, "--end") == 0 || strcmp(a, "--line-end") == 0) && i + 1 < sub_argc)
      {
         line_end = atoi(sub_argv[++i]);
         continue;
      }
      if (strcmp(a, "--max-lines") == 0 && i + 1 < sub_argc)
      {
         max_lines = atoi(sub_argv[++i]);
         continue;
      }
      if (strcmp(a, "--project") == 0 && i + 1 < sub_argc)
      {
         i++; /* local index scopes to current tree; ignore matching --project */
         continue;
      }
      if (a[0] == '-')
         continue;
      if (npos < 4)
         pos[npos++] = a;
   }

   /* Subcommands that require remote / MCP / server execution fall through. */
   if (strcmp(sub, "scan") != 0 && strcmp(sub, "overview") != 0 && strcmp(sub, "list") != 0 &&
       strcmp(sub, "find") != 0 && strcmp(sub, "callers") != 0 && strcmp(sub, "structure") != 0 &&
       strcmp(sub, "span") != 0 && strcmp(sub, "blast-radius") != 0 && strcmp(sub, "deps") != 0 &&
       strcmp(sub, "hybrid") != 0 && strcmp(sub, "investigate") != 0)
      return -1;

   char abs_root[PATH_MAX];
   const char *root_hint =
       (strcmp(sub, "scan") == 0 && npos >= 1) ? (npos >= 2 ? pos[1] : pos[0]) : NULL;
   if (find_repo_root(root_hint, abs_root, sizeof(abs_root)) != 0)
      return -1;

   if (strcmp(sub, "scan") == 0 || strcmp(sub, "overview") == 0 || strcmp(sub, "list") == 0)
      return cmd_local_scan(abs_root, strcmp(sub, "scan") == 0 ? force : 0, json_output);
   if (strcmp(sub, "find") == 0)
   {
      if (npos < 1)
      {
         fprintf(stderr, "usage: aimee index find <identifier>\n");
         return 1;
      }
      return cmd_local_find(abs_root, pos[0], max_results, json_output);
   }
   if (strcmp(sub, "callers") == 0)
   {
      if (npos < 1)
      {
         fprintf(stderr, "usage: aimee index callers <symbol>\n");
         return 1;
      }
      return cmd_local_callers(abs_root, pos[0], max_results, json_output);
   }
   if (strcmp(sub, "structure") == 0)
   {
      if (npos < 1)
      {
         fprintf(stderr, "usage: aimee index structure <file_path>\n");
         return 1;
      }
      return cmd_local_structure(abs_root, pos[0], json_output);
   }
   if (strcmp(sub, "span") == 0)
   {
      if (npos < 1)
      {
         fprintf(stderr, "usage: aimee index span <file_path> [--start N] [--end M]\n");
         return 1;
      }
      return cmd_local_span(abs_root, pos[0], line_start, line_end, max_lines, json_output);
   }
   if (strcmp(sub, "blast-radius") == 0 || strcmp(sub, "deps") == 0)
   {
      if (npos < 1)
      {
         fprintf(stderr, "usage: aimee index %s <file_path>\n", sub);
         return 1;
      }
      return cmd_local_blast_radius(abs_root, pos[0], json_output);
   }
   if (strcmp(sub, "hybrid") == 0 || strcmp(sub, "investigate") == 0)
   {
      if (npos < 1)
      {
         fprintf(stderr, "usage: aimee index %s <query>\n", sub);
         return 1;
      }
      return cmd_local_hybrid(abs_root, pos[0], max_results, json_output);
   }
   return -1;
}

#else /* !AIMEE_POSIX */

int cli_local_index_check_remote_eligible(const char *abs_root, char *ref_out, size_t ref_cap,
                                          char *branch_out, size_t branch_cap, int quiet)
{
   char reason[256];
   if (code_collect_remote_default_ref(abs_root, ref_out, ref_cap, branch_out, branch_cap, reason,
                                       sizeof(reason)) != 0)
   {
      if (!quiet)
         fprintf(stderr,
                 "aimee: skipping remote code index for '%s' (%s)\n"
                 "  Only the repository's default branch is indexed remotely; local 'aimee index' "
                 "indexes the current working tree.\n",
                 abs_root, reason[0] ? reason : "not eligible");
      return -1;
   }
   return 0;
}

int cli_local_index_dispatch(int sub_argc, char **sub_argv, int json_output)
{
   (void)sub_argc;
   (void)sub_argv;
   (void)json_output;
   return -1;
}

#endif
