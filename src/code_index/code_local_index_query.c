/* code_local_index_query.c: query, search, blast-radius, and span operations
 * split out of code_local_index.c. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "platform.h"
#include "code_local_index_internal.h"
#include "cJSON.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef AIMEE_POSIX

/* ---- queries ---- */

static cJSON *result(const code_local_index_t *x)
{
   cJSON *out = cJSON_CreateObject();
   cJSON_AddStringToObject(out, "mode", "local");
   cJSON_AddStringToObject(out, "project", x->project);
   cJSON_AddStringToObject(out, "root", x->root);
   return out;
}

cJSON *code_local_index_stats(const code_local_index_t *x)
{
   cJSON *out = result(x);
   long defs = 0, calls = 0;
   for (uint32_t i = 0; i < x->nfiles; i++)
   {
      defs += x->files[i].ndefs;
      calls += x->files[i].ncalls;
   }
   cJSON_AddStringToObject(out, "cache", x->cache);
   cJSON_AddNumberToObject(out, "files", x->nfiles);
   cJSON_AddNumberToObject(out, "parsed", x->parsed);
   cJSON_AddNumberToObject(out, "reused", x->reused);
   cJSON_AddNumberToObject(out, "removed", x->removed);
   cJSON_AddNumberToObject(out, "definitions", (double)defs);
   cJSON_AddNumberToObject(out, "calls", (double)calls);
   cJSON_AddNumberToObject(out, "terms", x->strings.count);
   return out;
}

static int ieq(const char *a, const char *b)
{
   for (; *a && *b; a++, b++)
      if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
         return 0;
   return *a == *b;
}

static int icontains(const char *hay, const char *needle)
{
   size_t n = strlen(needle);
   if (!n)
      return 0;
   for (; *hay; hay++)
   {
      size_t i = 0;
      while (i < n && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
         i++;
      if (i == n)
         return 1;
   }
   return 0;
}

/* A declaration-only file: a header or a stub, where a prototype is found. */
static int declaration_file(const char *path)
{
   const char *dot = strrchr(path, '.');
   if (!dot)
      return 0;
   static const char *const exts[] = {".h", ".hh", ".hpp", ".hxx", ".pyi", NULL};
   for (int i = 0; exts[i]; i++)
      if (strcmp(dot, exts[i]) == 0)
         return 1;
   size_t n = strlen(path);
   return n > 5 && strcmp(path + n - 5, ".d.ts") == 0;
}

typedef struct
{
   const lci_file_t *file;
   const lci_def_t *def;
   int rank;
   uint32_t order;
} find_hit_t;

static int cmp_find_hit(const void *a, const void *b)
{
   const find_hit_t *x = a, *y = b;
   if (x->rank != y->rank)
      return y->rank - x->rank;
   return x->order < y->order ? -1 : x->order > y->order;
}

cJSON *code_local_index_find(const code_local_index_t *x, const char *identifier, int max)
{
   cJSON *out = result(x);
   cJSON *hits = cJSON_AddArrayToObject(out, "hits");
   if (!identifier || !identifier[0] || max <= 0)
      return out;
   /* Exact (case-insensitive) names, else names containing it. Among them the
    * definition is wanted before its prototypes: the name as written, a body,
    * then a source file before a header. */
   enum
   {
      FIND_CAP = 4096
   };
   find_hit_t *found = malloc(FIND_CAP * sizeof(*found));
   if (!found)
      return out;
   uint32_t n = 0;
   for (int pass = 0; pass < 2 && n == 0; pass++)
      for (uint32_t i = 0; i < x->nfiles && n < FIND_CAP; i++)
      {
         const lci_file_t *f = &x->files[i];
         int header = declaration_file(lci_str_of(x, f->path));
         for (uint32_t k = 0; k < f->ndefs && n < FIND_CAP; k++)
         {
            const char *name = lci_str_of(x, f->defs[k].name);
            if (!(pass == 0 ? ieq(name, identifier) : icontains(name, identifier)))
               continue;
            int rank = (strcmp(name, identifier) == 0 ? 4 : 0) +
                       (f->defs[k].line_end > f->defs[k].line ? 2 : 0) + (header ? 0 : 1);
            found[n] = (find_hit_t){f, &f->defs[k], rank, n};
            n++;
         }
      }
   qsort(found, n, sizeof(*found), cmp_find_hit);
   for (uint32_t i = 0; i < n && (int)i < max; i++)
   {
      cJSON *h = cJSON_CreateObject();
      cJSON_AddStringToObject(h, "project", x->project);
      cJSON_AddStringToObject(h, "file_path", lci_str_of(x, found[i].file->path));
      cJSON_AddNumberToObject(h, "line", found[i].def->line);
      cJSON_AddNumberToObject(h, "line_end", found[i].def->line_end);
      cJSON_AddStringToObject(h, "kind", lci_str_of(x, found[i].def->kind));
      cJSON_AddStringToObject(h, "name", lci_str_of(x, found[i].def->name));
      cJSON_AddItemToArray(hits, h);
   }
   free(found);
   return out;
}

cJSON *code_local_index_calls(const code_local_index_t *x, const char *symbol, int callees, int max)
{
   cJSON *out = result(x);
   cJSON *hits = cJSON_AddArrayToObject(out, "hits");
   if (!symbol || !symbol[0])
      return out;
   int nhits = 0;
   for (uint32_t i = 0; i < x->nfiles && nhits < max; i++)
   {
      const lci_file_t *f = &x->files[i];
      for (uint32_t k = 0; k < f->ncalls && nhits < max; k++)
      {
         const char *caller = lci_str_of(x, f->calls[k].caller);
         const char *callee = lci_str_of(x, f->calls[k].callee);
         if (strcmp(callees ? caller : callee, symbol) != 0)
            continue;
         cJSON *h = cJSON_CreateObject();
         cJSON_AddStringToObject(h, "project", x->project);
         cJSON_AddStringToObject(h, "file_path", lci_str_of(x, f->path));
         cJSON_AddStringToObject(h, callees ? "callee" : "caller", callees ? callee : caller);
         cJSON_AddNumberToObject(h, "line", f->calls[k].line);
         cJSON_AddItemToArray(hits, h);
         nhits++;
      }
   }
   return out;
}

static const lci_file_t *file_at(const code_local_index_t *x, const char *rel)
{
   for (uint32_t i = 0; i < x->nfiles; i++)
      if (strcmp(lci_str_of(x, x->files[i].path), rel) == 0)
         return &x->files[i];
   return NULL;
}

cJSON *code_local_index_structure(const code_local_index_t *x, const char *file)
{
   char rel[PATH_MAX];
   code_local_index_relative(x, file, rel, sizeof(rel));
   const lci_file_t *f = file_at(x, rel);
   cJSON *out = result(x);
   cJSON_AddStringToObject(out, "file_path", rel);
   cJSON_AddBoolToObject(out, "found", f != NULL);
   cJSON *defs = cJSON_AddArrayToObject(out, "definitions");
   cJSON *imports = cJSON_AddArrayToObject(out, "imports");
   cJSON *calls = cJSON_AddArrayToObject(out, "calls");
   if (!f)
      return out;
   for (uint32_t k = 0; k < f->ndefs; k++)
   {
      cJSON *d = cJSON_CreateObject();
      cJSON_AddStringToObject(d, "name", lci_str_of(x, f->defs[k].name));
      cJSON_AddStringToObject(d, "kind", lci_str_of(x, f->defs[k].kind));
      cJSON_AddNumberToObject(d, "line", f->defs[k].line);
      cJSON_AddNumberToObject(d, "line_end", f->defs[k].line_end);
      cJSON_AddItemToArray(defs, d);
   }
   for (uint32_t k = 0; k < f->nimports; k++)
      cJSON_AddItemToArray(imports, cJSON_CreateString(lci_str_of(x, f->imports[k])));
   for (uint32_t k = 0; k < f->ncalls; k++)
   {
      cJSON *c = cJSON_CreateObject();
      cJSON_AddStringToObject(c, "caller", lci_str_of(x, f->calls[k].caller));
      cJSON_AddStringToObject(c, "callee", lci_str_of(x, f->calls[k].callee));
      cJSON_AddNumberToObject(c, "line", f->calls[k].line);
      cJSON_AddItemToArray(calls, c);
   }
   return out;
}

static int defines(const lci_file_t *f, uint32_t name)
{
   for (uint32_t k = 0; k < f->ndefs; k++)
      if (f->defs[k].name == name)
         return 1;
   return 0;
}

/* `src` uses `tgt`: imports its module identity or calls a symbol it defines. */
static int references(const code_local_index_t *x, const lci_file_t *src, const lci_file_t *tgt)
{
   if (lci_str_of(x, tgt->module)[0])
      for (uint32_t k = 0; k < src->nimports; k++)
         if (src->imports[k] == tgt->module)
            return 1;
   for (uint32_t k = 0; k < src->ncalls; k++)
      if (lci_str_of(x, src->calls[k].callee)[0] && defines(tgt, src->calls[k].callee))
         return 1;
   return 0;
}

cJSON *code_local_index_blast_radius(const code_local_index_t *x, const char *file, int max)
{
   char rel[PATH_MAX];
   code_local_index_relative(x, file, rel, sizeof(rel));
   const lci_file_t *target = file_at(x, rel);
   cJSON *out = result(x);
   cJSON_AddStringToObject(out, "file", rel);
   cJSON_AddBoolToObject(out, "found", target != NULL);
   cJSON *deps = cJSON_AddArrayToObject(out, "dependencies");
   cJSON *dependents = cJSON_AddArrayToObject(out, "dependents");
   if (!target)
      return out;
   for (uint32_t i = 0; i < x->nfiles; i++)
   {
      const lci_file_t *f = &x->files[i];
      if (f == target)
         continue;
      if (cJSON_GetArraySize(deps) < max && references(x, target, f))
         cJSON_AddItemToArray(deps, cJSON_CreateString(lci_str_of(x, f->path)));
      if (cJSON_GetArraySize(dependents) < max && references(x, f, target))
         cJSON_AddItemToArray(dependents, cJSON_CreateString(lci_str_of(x, f->path)));
   }
   return out;
}

/* ---- search ---- */

typedef struct
{
   const code_local_index_t *x;
   uint32_t terms[64];
   int n;
} query_terms_t;

static void query_token(const char *t, size_t n, int line, void *vctx)
{
   (void)line;
   query_terms_t *q = vctx;
   uint32_t id = lci_strings_find(&q->x->strings, t, n);
   if (id == UINT32_MAX || q->n >= 64)
      return;
   for (int i = 0; i < q->n; i++)
      if (q->terms[i] == id)
         return;
   q->terms[q->n++] = id;
}

static const lci_post_t *posting(const lci_file_t *f, uint32_t term)
{
   uint32_t lo = 0, hi = f->nposts;
   while (lo < hi)
   {
      uint32_t mid = lo + (hi - lo) / 2;
      if (f->posts[mid].term < term)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo < f->nposts && f->posts[lo].term == term ? &f->posts[lo] : NULL;
}

typedef struct
{
   const lci_file_t *f;
   double score;
   int line;
   uint32_t symbol;
   int has_symbol;
} search_hit_t;

static int cmp_hit(const void *a, const void *b)
{
   const search_hit_t *x = a, *y = b;
   return x->score < y->score ? 1 : x->score > y->score ? -1 : 0;
}

static void snippet(const char *root, const char *rel, int line, char *out, size_t cap)
{
   out[0] = '\0';
   char full[PATH_MAX];
   int n = snprintf(full, sizeof(full), "%s/%s", root, rel);
   FILE *fp = (n > 0 && (size_t)n < sizeof(full)) ? fopen(full, "r") : NULL;
   if (!fp)
      return;
   char buf[1024];
   int at = 0;
   while (fgets(buf, sizeof(buf), fp))
   {
      size_t len = strlen(buf);
      int whole = len && buf[len - 1] == '\n';
      if (++at == line)
      {
         buf[strcspn(buf, "\r\n")] = '\0';
         const char *s = buf;
         while (*s == ' ' || *s == '\t')
            s++;
         snprintf(out, cap, "%s", s);
         break;
      }
      while (!whole && fgets(buf, sizeof(buf), fp))
      {
         len = strlen(buf);
         whole = len && buf[len - 1] == '\n';
      }
   }
   fclose(fp);
}

cJSON *code_local_index_search(const code_local_index_t *x, const char *query, int max)
{
   cJSON *out = result(x);
   cJSON_AddStringToObject(out, "query", query ? query : "");
   cJSON *hits = cJSON_AddArrayToObject(out, "hits");
   if (!query || !query[0] || !x->nfiles)
      return out;
   query_terms_t q = {x, {0}, 0};
   lci_tokenize(query, query_token, &q);

   double idf[64];
   for (int t = 0; t < q.n; t++)
   {
      uint32_t df = 0;
      for (uint32_t i = 0; i < x->nfiles; i++)
         if (posting(&x->files[i], q.terms[t]))
            df++;
      idf[t] = log(1.0 + ((double)x->nfiles - df + 0.5) / (df + 0.5));
   }
   char trimmed[512];
   snprintf(trimmed, sizeof(trimmed), "%s", query);
   for (char *e = trimmed + strlen(trimmed); e > trimmed && isspace((unsigned char)e[-1]);)
      *--e = '\0';

   search_hit_t *found = calloc(x->nfiles, sizeof(*found));
   if (!found)
      return out;
   uint32_t nfound = 0;
   const double k1 = 1.2, b = 0.75;
   for (uint32_t i = 0; i < x->nfiles; i++)
   {
      const lci_file_t *f = &x->files[i];
      search_hit_t h = {f, 0.0, 1, 0, 0};
      double best_idf = -1;
      int matched = 0;
      for (int t = 0; t < q.n; t++)
      {
         const lci_post_t *p = posting(f, q.terms[t]);
         if (!p)
            continue;
         matched++;
         double tf = p->tf;
         h.score +=
             idf[t] * tf * (k1 + 1) / (tf + k1 * (1 - b + b * (double)f->length / x->avg_length));
         if (idf[t] > best_idf)
         {
            best_idf = idf[t];
            h.line = p->first_line;
         }
      }
      if (!matched)
         continue;
      if (q.n > 1 && matched == q.n)
         h.score *= 1.5; /* every term present */
      /* Definitions: the query naming a symbol outranks prose mentioning it. */
      for (uint32_t k = 0; k < f->ndefs; k++)
      {
         const char *name = lci_str_of(x, f->defs[k].name);
         double bonus = ieq(name, trimmed) ? 8.0 : icontains(name, trimmed) ? 3.0 : 0.0;
         if (bonus > 0 && (!h.has_symbol || bonus > 3.0))
         {
            h.score += bonus;
            h.line = f->defs[k].line;
            h.symbol = f->defs[k].name;
            h.has_symbol = 1;
            if (bonus > 3.0)
               break;
         }
      }
      if (icontains(lci_str_of(x, f->path), trimmed))
         h.score += 2.0;
      found[nfound++] = h;
   }
   qsort(found, nfound, sizeof(*found), cmp_hit);
   for (uint32_t i = 0; i < nfound && (int)i < max; i++)
   {
      const char *rel = lci_str_of(x, found[i].f->path);
      cJSON *h = cJSON_CreateObject();
      cJSON_AddStringToObject(h, "project", x->project);
      cJSON_AddStringToObject(h, "file_path", rel);
      cJSON_AddNumberToObject(h, "line", found[i].line);
      cJSON_AddNumberToObject(h, "score", floor(found[i].score * 1000 + 0.5) / 1000);
      cJSON_AddStringToObject(h, "source", "local");
      if (found[i].has_symbol)
         cJSON_AddStringToObject(h, "symbol", lci_str_of(x, found[i].symbol));
      char line[512];
      snippet(x->root, rel, found[i].line, line, sizeof(line));
      cJSON_AddStringToObject(h, "snippet", line);
      cJSON_AddItemToArray(hits, h);
   }
   free(found);
   return out;
}

cJSON *code_local_index_span(const code_local_index_t *x, const char *file, int start, int end,
                             int max_lines)
{
   char rel[PATH_MAX];
   code_local_index_relative(x, file, rel, sizeof(rel));
   cJSON *out = result(x);
   cJSON_AddStringToObject(out, "file_path", rel);
   if (strstr(rel, "..") == rel || strstr(rel, "/../"))
   {
      cJSON_AddStringToObject(out, "error", "path leaves the checkout");
      return out;
   }
   if (start < 1)
      start = 1;
   if (max_lines < 1 || max_lines > 2000)
      max_lines = 120;
   if (end < start || end - start + 1 > max_lines)
      end = start + max_lines - 1;
   char full[PATH_MAX];
   int n = snprintf(full, sizeof(full), "%s/%s", x->root, rel);
   FILE *fp = (n > 0 && (size_t)n < sizeof(full)) ? fopen(full, "r") : NULL;
   if (!fp)
   {
      cJSON_AddStringToObject(out, "error", "cannot open file");
      return out;
   }
   size_t cap = 4096, len = 0;
   char *buf = malloc(cap);
   if (!buf)
   {
      fclose(fp);
      cJSON_AddStringToObject(out, "error", "out of memory");
      return out;
   }
   char line[4096];
   int at = 0, last = start - 1;
   while (fgets(line, sizeof(line), fp))
   {
      size_t ll = strlen(line);
      int lineno = at + 1; /* a long line arrives in several chunks */
      if (ll && line[ll - 1] == '\n')
         at++;
      if (lineno < start)
         continue;
      if (lineno > end)
         break;
      if (len + ll + 1 > cap)
      {
         while (len + ll + 1 > cap)
            cap *= 2;
         char *grown = realloc(buf, cap);
         if (!grown)
            break;
         buf = grown;
      }
      memcpy(buf + len, line, ll);
      len += ll;
      last = lineno;
   }
   fclose(fp);
   buf[len] = '\0';
   cJSON_AddNumberToObject(out, "line_start", start);
   cJSON_AddNumberToObject(out, "line_end", last);
   cJSON_AddStringToObject(out, "content", buf);
   free(buf);
   return out;
}

#else /* !AIMEE_POSIX */

cJSON *code_local_index_stats(const code_local_index_t *index)
{
   (void)index;
   return NULL;
}

cJSON *code_local_index_find(const code_local_index_t *index, const char *identifier, int max)
{
   (void)index;
   (void)identifier;
   (void)max;
   return NULL;
}

cJSON *code_local_index_calls(const code_local_index_t *index, const char *symbol, int callees,
                              int max)
{
   (void)index;
   (void)symbol;
   (void)callees;
   (void)max;
   return NULL;
}

cJSON *code_local_index_structure(const code_local_index_t *index, const char *file)
{
   (void)index;
   (void)file;
   return NULL;
}

cJSON *code_local_index_blast_radius(const code_local_index_t *index, const char *file, int max)
{
   (void)index;
   (void)file;
   (void)max;
   return NULL;
}

cJSON *code_local_index_search(const code_local_index_t *index, const char *query, int max)
{
   (void)index;
   (void)query;
   (void)max;
   return NULL;
}

cJSON *code_local_index_span(const code_local_index_t *index, const char *file, int start, int end,
                             int max_lines)
{
   (void)index;
   (void)file;
   (void)start;
   (void)end;
   (void)max_lines;
   return NULL;
}

#endif /* AIMEE_POSIX */
