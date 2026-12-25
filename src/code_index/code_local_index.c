/* code_local_index.c: the local code index of a working tree. See
 * code_local_index.h for what it is for and what it holds. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "platform.h"
#include "code_local_index.h"
#include "cJSON.h"
#include "code_collect.h"
#include "code_extractors.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef AIMEE_POSIX
#include <aimee/workspace/identity.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define LCI_MAGIC   "AIMEELCI"
#define LCI_VERSION 2u
#define LCI_ENDIAN  0x01020304u
/* Files larger than this are listed but not indexed (generated or data). */
#define LCI_MAX_FILE    (1024 * 1024)
#define LCI_MAX_DEFS    2048
#define LCI_MAX_CALLS   8192
#define LCI_MAX_IMPORTS 512
#define LCI_MIN_TOKEN   2
#define LCI_MAX_TOKEN   64

/* ---- string table ---- */

typedef struct
{
   char **strings;
   uint32_t count, cap;
   uint32_t *slots; /* open addressing: id + 1, 0 = empty */
   uint32_t slot_cap;
} lci_strings_t;

static uint64_t lci_hash(const char *s, size_t n)
{
   uint64_t h = 1469598103934665603ULL;
   for (size_t i = 0; i < n; i++)
   {
      h ^= (unsigned char)s[i];
      h *= 1099511628211ULL;
   }
   return h;
}

static void strings_free(lci_strings_t *t)
{
   for (uint32_t i = 0; i < t->count; i++)
      free(t->strings[i]);
   free(t->strings);
   free(t->slots);
   memset(t, 0, sizeof(*t));
}

static int strings_rehash(lci_strings_t *t, uint32_t slot_cap)
{
   uint32_t *slots = calloc(slot_cap, sizeof(*slots));
   if (!slots)
      return -1;
   for (uint32_t id = 0; id < t->count; id++)
   {
      uint64_t h = lci_hash(t->strings[id], strlen(t->strings[id]));
      uint32_t i = (uint32_t)(h & (slot_cap - 1));
      while (slots[i])
         i = (i + 1) & (slot_cap - 1);
      slots[i] = id + 1;
   }
   free(t->slots);
   t->slots = slots;
   t->slot_cap = slot_cap;
   return 0;
}

/* The id of s[0..n), or UINT32_MAX when absent. */
static uint32_t strings_find(const lci_strings_t *t, const char *s, size_t n)
{
   if (!t->slot_cap)
      return UINT32_MAX;
   uint32_t i = (uint32_t)(lci_hash(s, n) & (t->slot_cap - 1));
   while (t->slots[i])
   {
      uint32_t id = t->slots[i] - 1;
      if (strncmp(t->strings[id], s, n) == 0 && t->strings[id][n] == '\0')
         return id;
      i = (i + 1) & (t->slot_cap - 1);
   }
   return UINT32_MAX;
}

static uint32_t strings_intern(lci_strings_t *t, const char *s, size_t n)
{
   uint32_t id = strings_find(t, s, n);
   if (id != UINT32_MAX)
      return id;
   if ((t->count + 1) * 2 > t->slot_cap &&
       strings_rehash(t, t->slot_cap ? t->slot_cap * 2 : 1024) != 0)
      return UINT32_MAX;
   if (t->count == t->cap)
   {
      uint32_t cap = t->cap ? t->cap * 2 : 1024;
      char **grown = realloc(t->strings, cap * sizeof(*grown));
      if (!grown)
         return UINT32_MAX;
      t->strings = grown;
      t->cap = cap;
   }
   char *copy = malloc(n + 1);
   if (!copy)
      return UINT32_MAX;
   memcpy(copy, s, n);
   copy[n] = '\0';
   id = t->count++;
   t->strings[id] = copy;
   uint32_t i = (uint32_t)(lci_hash(s, n) & (t->slot_cap - 1));
   while (t->slots[i])
      i = (i + 1) & (t->slot_cap - 1);
   t->slots[i] = id + 1;
   return id;
}

static uint32_t strings_intern_z(lci_strings_t *t, const char *s)
{
   return strings_intern(t, s ? s : "", s ? strlen(s) : 0);
}

/* ---- records ---- */

typedef struct
{
   uint32_t name, kind;
   int32_t line, line_end;
} lci_def_t;

typedef struct
{
   uint32_t caller, callee;
   int32_t line;
} lci_call_t;

typedef struct
{
   uint32_t term, tf;
   int32_t first_line;
} lci_post_t;

typedef struct
{
   uint32_t path, module;
   int64_t mtime_ns, size;
   uint64_t inode;
   uint32_t length; /* tokens, for BM25 */
   uint32_t ndefs, ncalls, nimports, nposts;
   lci_def_t *defs;
   lci_call_t *calls;
   uint32_t *imports;
   lci_post_t *posts; /* sorted by term */
} lci_file_t;

struct code_local_index
{
   char root[PATH_MAX];
   char project[256];
   char cache[PATH_MAX];
   lci_strings_t strings;
   lci_file_t *files;
   uint32_t nfiles, cap;
   double avg_length;
   int parsed, reused, removed;
};

static void file_free(lci_file_t *f)
{
   free(f->defs);
   free(f->calls);
   free(f->imports);
   free(f->posts);
   memset(f, 0, sizeof(*f));
}

void code_local_index_close(code_local_index_t *index)
{
   if (!index)
      return;
   for (uint32_t i = 0; i < index->nfiles; i++)
      file_free(&index->files[i]);
   free(index->files);
   strings_free(&index->strings);
   free(index);
}

static const char *str_of(const code_local_index_t *x, uint32_t id)
{
   return id < x->strings.count ? x->strings.strings[id] : "";
}

static int files_push(code_local_index_t *x, lci_file_t *f)
{
   if (x->nfiles == x->cap)
   {
      uint32_t cap = x->cap ? x->cap * 2 : 256;
      lci_file_t *grown = realloc(x->files, cap * sizeof(*grown));
      if (!grown)
         return -1;
      x->files = grown;
      x->cap = cap;
   }
   x->files[x->nfiles++] = *f;
   memset(f, 0, sizeof(*f));
   return 0;
}

/* ---- paths ---- */

int code_local_index_root(const char *hint, char *out, size_t cap)
{
   char start[PATH_MAX];
   if (hint && hint[0])
   {
      if (!realpath(hint, start))
         return -1;
   }
   else if (!getcwd(start, sizeof(start)))
      return -1;
   struct stat st;
   if (stat(start, &st) == 0 && !S_ISDIR(st.st_mode))
   {
      char *slash = strrchr(start, '/');
      if (slash && slash != start)
         *slash = '\0';
   }
   char cur[PATH_MAX];
   snprintf(cur, sizeof(cur), "%s", start);
   for (;;)
   {
      char git[PATH_MAX + 8];
      int n = snprintf(git, sizeof(git), "%s/.git", cur);
      if (n > 0 && (size_t)n < sizeof(git) && lstat(git, &st) == 0)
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

const char *code_local_index_project(const code_local_index_t *index)
{
   return index ? index->project : "";
}

const char *code_local_index_root_path(const code_local_index_t *index)
{
   return index ? index->root : "";
}

void code_local_index_relative(const code_local_index_t *index, const char *file, char *out,
                               size_t cap)
{
   if (!out || !cap)
      return;
   out[0] = '\0';
   if (!index || !file)
      return;
   size_t rl = strlen(index->root);
   char abs[PATH_MAX];
   if (file[0] == '/')
      snprintf(abs, sizeof(abs), "%s", file);
   else
   {
      /* Relative to the current directory when that names a file under the
       * root; otherwise already relative to the root. */
      char cwd[PATH_MAX];
      struct stat st;
      int n = getcwd(cwd, sizeof(cwd)) ? snprintf(abs, sizeof(abs), "%s/%s", cwd, file) : -1;
      if (n <= 0 || (size_t)n >= sizeof(abs) || stat(abs, &st) != 0 ||
          strncmp(abs, index->root, rl) != 0)
      {
         snprintf(out, cap, "%s", file[0] == '.' && file[1] == '/' ? file + 2 : file);
         return;
      }
   }
   char resolved[PATH_MAX];
   const char *p = realpath(abs, resolved) ? resolved : abs;
   if (strncmp(p, index->root, rl) == 0 && p[rl] == '/')
      snprintf(out, cap, "%s", p + rl + 1);
   else
      snprintf(out, cap, "%s", file);
}

static int lci_mkdir_p(const char *path)
{
   char buf[PATH_MAX];
   snprintf(buf, sizeof(buf), "%s", path);
   for (char *p = buf + 1; *p; p++)
   {
      if (*p != '/')
         continue;
      *p = '\0';
      if (mkdir(buf, 0700) != 0 && errno != EEXIST)
         return -1;
      *p = '/';
   }
   return (mkdir(buf, 0700) == 0 || errno == EEXIST) ? 0 : -1;
}

static int cache_path(const char *root, char *out, size_t cap)
{
   uint64_t h1 = lci_hash(root, strlen(root));
   uint64_t h2 = 0x6c62272e07bb0142ULL;
   for (const unsigned char *p = (const unsigned char *)root; *p; p++)
   {
      h2 ^= (uint64_t)(*p ^ 0x5aU);
      h2 *= 1099511628211ULL;
   }
   const char *xdg = getenv("XDG_CACHE_HOME");
   const char *home = getenv("HOME");
   char dir[PATH_MAX - 64];
   int n;
   if (xdg && xdg[0] == '/')
      n = snprintf(dir, sizeof(dir), "%s/aimee/code-index", xdg);
   else if (home && home[0] == '/')
      n = snprintf(dir, sizeof(dir), "%s/.cache/aimee/code-index", home);
   else
      n = snprintf(dir, sizeof(dir), "/tmp/aimee-code-index-%ld", (long)getuid());
   if (n <= 0 || (size_t)n >= sizeof(dir) || lci_mkdir_p(dir) != 0)
      return -1;
   int m = snprintf(out, cap, "%s/%016llx%016llx.lci", dir, (unsigned long long)h1,
                    (unsigned long long)h2);
   return (m > 0 && (size_t)m < cap) ? 0 : -1;
}

/* ---- tokenizer ---- */

typedef struct
{
   uint32_t term, tf;
   int32_t first_line;
} tok_count_t;

typedef struct
{
   tok_count_t *items;
   uint32_t count, cap;
   uint32_t *slots; /* index + 1 keyed by term */
   uint32_t slot_cap;
   uint32_t length;
} tok_bag_t;

static void bag_free(tok_bag_t *b)
{
   free(b->items);
   free(b->slots);
   memset(b, 0, sizeof(*b));
}

static int bag_add(tok_bag_t *b, uint32_t term, int line)
{
   if ((b->count + 1) * 2 > b->slot_cap)
   {
      uint32_t slot_cap = b->slot_cap ? b->slot_cap * 2 : 256;
      uint32_t *slots = calloc(slot_cap, sizeof(*slots));
      if (!slots)
         return -1;
      for (uint32_t k = 0; k < b->count; k++)
      {
         uint32_t i = (b->items[k].term * 2654435761u) & (slot_cap - 1);
         while (slots[i])
            i = (i + 1) & (slot_cap - 1);
         slots[i] = k + 1;
      }
      free(b->slots);
      b->slots = slots;
      b->slot_cap = slot_cap;
   }
   uint32_t i = (term * 2654435761u) & (b->slot_cap - 1);
   while (b->slots[i])
   {
      tok_count_t *it = &b->items[b->slots[i] - 1];
      if (it->term == term)
      {
         it->tf++;
         b->length++;
         return 0;
      }
      i = (i + 1) & (b->slot_cap - 1);
   }
   if (b->count == b->cap)
   {
      uint32_t cap = b->cap ? b->cap * 2 : 256;
      tok_count_t *grown = realloc(b->items, cap * sizeof(*grown));
      if (!grown)
         return -1;
      b->items = grown;
      b->cap = cap;
   }
   b->items[b->count] = (tok_count_t){term, 1, line};
   b->slots[i] = ++b->count;
   b->length++;
   return 0;
}

typedef void (*token_fn)(const char *token, size_t n, int line, void *ctx);

/* Emit one word, lowercased, and, when it is camelCase or snake_case, its
 * parts: "getUserName" yields getusername, get, user, name. */
static void emit_word(const char *w, size_t n, int line, token_fn fn, void *ctx)
{
   if (n < LCI_MIN_TOKEN || n > LCI_MAX_TOKEN)
      return;
   char lower[LCI_MAX_TOKEN + 1];
   for (size_t i = 0; i < n; i++)
      lower[i] = (char)tolower((unsigned char)w[i]);
   fn(lower, n, line, ctx);
   size_t start = 0;
   for (size_t i = 1; i <= n; i++)
   {
      int boundary = i == n || w[i] == '_' ||
                     (isupper((unsigned char)w[i]) && islower((unsigned char)w[i - 1])) ||
                     (isupper((unsigned char)w[i]) && i + 1 < n &&
                      islower((unsigned char)w[i + 1]) && isupper((unsigned char)w[i - 1]));
      if (!boundary)
         continue;
      size_t len = i - start;
      if (len >= LCI_MIN_TOKEN && len < n)
         fn(lower + start, len, line, ctx);
      start = (i < n && w[i] == '_') ? i + 1 : i;
   }
}

static void tokenize(const char *text, token_fn fn, void *ctx)
{
   int line = 1;
   const char *p = text;
   while (*p)
   {
      if (*p == '\n')
      {
         line++;
         p++;
         continue;
      }
      if (isalnum((unsigned char)*p) || *p == '_')
      {
         const char *start = p;
         while (isalnum((unsigned char)*p) || *p == '_')
            p++;
         emit_word(start, (size_t)(p - start), line, fn, ctx);
         continue;
      }
      p++;
   }
}

typedef struct
{
   lci_strings_t *strings;
   tok_bag_t *bag;
} file_tok_ctx_t;

static void file_token(const char *t, size_t n, int line, void *vctx)
{
   file_tok_ctx_t *ctx = vctx;
   uint32_t id = strings_intern(ctx->strings, t, n);
   if (id != UINT32_MAX)
      (void)bag_add(ctx->bag, id, line);
}

static int cmp_post(const void *a, const void *b)
{
   uint32_t x = ((const lci_post_t *)a)->term, y = ((const lci_post_t *)b)->term;
   return x < y ? -1 : x > y;
}

/* ---- parsing one file ---- */

static char *read_text(const char *path, int64_t size)
{
   if (size <= 0 || size > LCI_MAX_FILE)
      return NULL;
   FILE *fp = fopen(path, "rb");
   if (!fp)
      return NULL;
   char *buf = malloc((size_t)size + 1);
   size_t got = buf ? fread(buf, 1, (size_t)size, fp) : 0;
   fclose(fp);
   if (!buf || got != (size_t)size || memchr(buf, '\0', got))
   {
      free(buf);
      return NULL;
   }
   buf[got] = '\0';
   return buf;
}

/* Parse one file, interning its strings into `t` (a worker's own table). */
static int parse_file(lci_strings_t *t, const char *rel, const char *content, lci_file_t *f)
{
   const char *ext = strrchr(rel, '.');
   const char *slash = strrchr(rel, '/');
   if (!ext || (slash && ext < slash))
      ext = "";
   char identity[1024] = "";
   (void)code_path_import_identity(rel, identity, sizeof(identity));
   f->module = strings_intern_z(t, identity);

   if (code_treesitter_available(ext) || index_has_extractor(ext))
   {
      definition_t *defs = calloc(LCI_MAX_DEFS, sizeof(*defs));
      call_ref_t *calls = calloc(LCI_MAX_CALLS, sizeof(*calls));
      if (!defs || !calls)
      {
         free(defs);
         free(calls);
         return -1;
      }
      int nd = extract_definitions(ext, content, defs, LCI_MAX_DEFS);
      if (nd > 0 && (f->defs = calloc((size_t)nd, sizeof(*f->defs))))
      {
         for (int i = 0; i < nd; i++)
            f->defs[i] =
                (lci_def_t){strings_intern_z(t, defs[i].name), strings_intern_z(t, defs[i].kind),
                            defs[i].line, defs[i].line_end};
         f->ndefs = (uint32_t)nd;
      }
      int nc = extract_calls(ext, content, calls, LCI_MAX_CALLS);
      if (nc > 0 && (f->calls = calloc((size_t)nc, sizeof(*f->calls))))
      {
         for (int i = 0; i < nc; i++)
            f->calls[i] = (lci_call_t){strings_intern_z(t, calls[i].caller),
                                       strings_intern_z(t, calls[i].callee), calls[i].line};
         f->ncalls = (uint32_t)nc;
      }
      free(defs);
      free(calls);

      char *imports[LCI_MAX_IMPORTS];
      int sys[LCI_MAX_IMPORTS] = {0};
      int ni = extract_imports_sys(ext, content, imports, sys, LCI_MAX_IMPORTS);
      if (ni > 0)
         f->imports = calloc((size_t)ni, sizeof(*f->imports));
      for (int i = 0; i < ni; i++)
      {
         if (f->imports && !sys[i] &&
             code_import_identity(rel, imports[i], identity, sizeof(identity)) == 0)
            f->imports[f->nimports++] = strings_intern_z(t, identity);
         free(imports[i]);
      }
   }

   tok_bag_t bag = {0};
   file_tok_ctx_t ctx = {t, &bag};
   tokenize(rel, file_token, &ctx); /* the path is searchable too */
   tokenize(content, file_token, &ctx);
   if (bag.count && (f->posts = malloc(bag.count * sizeof(*f->posts))))
   {
      for (uint32_t i = 0; i < bag.count; i++)
         f->posts[i] = (lci_post_t){bag.items[i].term, bag.items[i].tf, bag.items[i].first_line};
      f->nposts = bag.count;
      qsort(f->posts, f->nposts, sizeof(*f->posts), cmp_post);
   }
   f->length = bag.length;
   bag_free(&bag);
   return 0;
}

/* ---- listing the working tree ---- */

typedef struct
{
   char **paths;
   size_t count, cap;
} path_list_t;

static void paths_free(path_list_t *l)
{
   for (size_t i = 0; i < l->count; i++)
      free(l->paths[i]);
   free(l->paths);
   memset(l, 0, sizeof(*l));
}

static int paths_add(path_list_t *l, const char *p, size_t n)
{
   if (l->count == l->cap)
   {
      size_t cap = l->cap ? l->cap * 2 : 1024;
      char **grown = realloc(l->paths, cap * sizeof(*grown));
      if (!grown)
         return -1;
      l->paths = grown;
      l->cap = cap;
   }
   char *copy = malloc(n + 1);
   if (!copy)
      return -1;
   memcpy(copy, p, n);
   copy[n] = '\0';
   l->paths[l->count++] = copy;
   return 0;
}

/* Wanted: anything a parser understands, plus the text the collector sends
 * (markdown, yaml, json, toml, build manifests), outside skipped directories. */
static int path_wanted(const char *rel)
{
   if (code_collect_path_skipped(rel))
      return 0;
   if (code_collect_path_wanted(rel))
      return 1;
   const char *slash = strrchr(rel, '/');
   const char *base = slash ? slash + 1 : rel;
   const char *ext = strrchr(base, '.');
   if (!ext || ext == base)
      return 0;
   return code_treesitter_available(ext) || index_has_extractor(ext);
}

#define LCI_GIT_TIMEOUT_MS 30000L

static long lci_monotonic_ms(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* True if `root` (or any ancestor) contains a `.git` entry or GIT_DIR is set.
 * Avoids spawning `git ls-files` on plain temporary or non-repository trees. */
static int lci_has_git_ancestor(const char *root)
{
   const char *git_dir = getenv("GIT_DIR");
   if (git_dir && git_dir[0])
      return 1;
   if (!root || root[0] != '/')
      return 1;
   char cur[PATH_MAX];
   int n = snprintf(cur, sizeof(cur), "%s", root);
   if (n <= 0 || (size_t)n >= sizeof(cur))
      return 1;
   for (;;)
   {
      char marker[PATH_MAX + 8];
      struct stat st;
      int m = snprintf(marker, sizeof(marker), "%s/.git", cur);
      if (m > 0 && (size_t)m < sizeof(marker) && lstat(marker, &st) == 0)
         return 1;
      char *slash = strrchr(cur, '/');
      if (!slash || slash == cur)
         break;
      *slash = '\0';
   }
   return 0;
}

static int lci_pipe_cloexec(int pipefd[2])
{
#ifdef __linux__
   return pipe2(pipefd, O_CLOEXEC);
#else
   if (pipe(pipefd) != 0)
      return -1;
   if (fcntl(pipefd[0], F_SETFD, FD_CLOEXEC) != 0 || fcntl(pipefd[1], F_SETFD, FD_CLOEXEC) != 0)
   {
      close(pipefd[0]);
      close(pipefd[1]);
      return -1;
   }
   return 0;
#endif
}

/* Build a child environ vector BEFORE fork() with GIT_TERMINAL_PROMPT=0 so the
 * post-fork child never calls setenv() (not async-signal-safe under ASan /
 * multithreaded callers). Caller frees only the returned pointer array. */
static char **lci_build_git_envp(void)
{
   size_t count = 0;
   if (environ)
   {
      while (environ[count])
         count++;
   }
   char **envp = malloc((count + 2) * sizeof(*envp));
   if (!envp)
      return NULL;
   size_t out = 0;
   for (size_t i = 0; i < count; i++)
   {
      if (strncmp(environ[i], "GIT_TERMINAL_PROMPT=", 20) == 0)
         continue;
      envp[out++] = environ[i];
   }
   envp[out++] = (char *)"GIT_TERMINAL_PROMPT=0";
   envp[out] = NULL;
   return envp;
}

/* git ls-files: tracked and untracked, honouring .gitignore. Returns -1 when
 * `root` is not a git checkout or git is unavailable. */
static int list_git(const char *root, path_list_t *out)
{
   if (!lci_has_git_ancestor(root))
      return -1;
   int pipefd[2];
   if (lci_pipe_cloexec(pipefd) != 0)
      return -1;
   char **envp = lci_build_git_envp();
   if (!envp)
   {
      close(pipefd[0]);
      close(pipefd[1]);
      return -1;
   }
   pid_t pid = fork();
   if (pid < 0)
   {
      free(envp);
      close(pipefd[0]);
      close(pipefd[1]);
      return -1;
   }
   if (pid == 0)
   {
      dup2(pipefd[1], STDOUT_FILENO);
      close(pipefd[0]);
      close(pipefd[1]);
      int devnull = open("/dev/null", O_WRONLY);
      if (devnull >= 0)
      {
         dup2(devnull, STDERR_FILENO);
         if (devnull > STDERR_FILENO)
            close(devnull);
      }
      environ = envp;
      const char *argv[] = {
          "git", "-C", root, "ls-files", "-z", "--cached", "--others", "--exclude-standard", NULL};
      execvp("git", (char *const *)argv);
      _exit(127);
   }
   free(envp);
   close(pipefd[1]);

   long deadline = lci_monotonic_ms() + LCI_GIT_TIMEOUT_MS;
   int rc = 0;
   int timed_out = 0;
   size_t cap = 4096;
   size_t len = 0;
   char *buf = malloc(cap);
   if (!buf)
      rc = -1;
   while (buf)
   {
      long remain = deadline - lci_monotonic_ms();
      if (remain <= 0)
      {
         timed_out = 1;
         rc = -1;
         break;
      }
      struct pollfd pfd = {.fd = pipefd[0], .events = POLLIN};
      int pr = poll(&pfd, 1, (int)(remain > INT_MAX ? INT_MAX : remain));
      if (pr < 0)
      {
         if (errno == EINTR)
            continue;
         rc = -1;
         break;
      }
      if (pr == 0)
      {
         timed_out = 1;
         rc = -1;
         break;
      }
      if (len + 4096 + 1 > cap)
      {
         if (cap >= (1u << 20))
         {
            rc = -1;
            break;
         }
         size_t ncap = cap * 2;
         char *grown = realloc(buf, ncap);
         if (!grown)
         {
            rc = -1;
            break;
         }
         buf = grown;
         cap = ncap;
      }
      ssize_t n = read(pipefd[0], buf + len, cap - len - 1);
      if (n < 0)
      {
         if (errno == EINTR)
            continue;
         rc = -1;
         break;
      }
      if (n == 0)
         break;
      len += (size_t)n;
      size_t start = 0;
      for (;;)
      {
         char *nul = memchr(buf + start, '\0', len - start);
         if (!nul)
            break;
         size_t elen = (size_t)(nul - (buf + start));
         if (elen > 0 && path_wanted(buf + start) && paths_add(out, buf + start, elen) != 0)
            rc = -1;
         start = (size_t)(nul - buf) + 1;
      }
      if (start > 0)
      {
         len -= start;
         if (len > 0)
            memmove(buf, buf + start, len);
      }
   }
   if (buf && len > 0 && rc == 0)
   {
      buf[len] = '\0';
      if (path_wanted(buf) && paths_add(out, buf, len) != 0)
         rc = -1;
   }
   free(buf);
   close(pipefd[0]);

   int status = 0;
   if (timed_out)
   {
      kill(pid, SIGKILL);
      while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
      {
      }
      return -1;
   }
   int reaped = 0;
   long reap_deadline = lci_monotonic_ms() + 2000L;
   for (;;)
   {
      pid_t w = waitpid(pid, &status, WNOHANG);
      if (w == pid)
      {
         reaped = 1;
         break;
      }
      if (w < 0)
      {
         if (errno == EINTR)
            continue;
         break;
      }
      if (lci_monotonic_ms() >= reap_deadline)
         break;
      struct timespec nap = {.tv_sec = 0, .tv_nsec = 10 * 1000000L};
      nanosleep(&nap, NULL);
   }
   if (!reaped)
   {
      kill(pid, SIGKILL);
      while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
      {
      }
      return -1;
   }
   if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
      return -1;
   return rc;
}

static void list_walk(const char *root, const char *rel, path_list_t *out, int depth)
{
   if (depth > 64)
      return;
   char dir[PATH_MAX];
   int n = rel[0] ? snprintf(dir, sizeof(dir), "%s/%s", root, rel)
                  : snprintf(dir, sizeof(dir), "%s", root);
   if (n <= 0 || (size_t)n >= sizeof(dir))
      return;
   DIR *d = opendir(dir);
   if (!d)
      return;
   struct dirent *e;
   while ((e = readdir(d)))
   {
      if (e->d_name[0] == '.')
         continue;
      char child[PATH_MAX];
      n = rel[0] ? snprintf(child, sizeof(child), "%s/%s", rel, e->d_name)
                 : snprintf(child, sizeof(child), "%s", e->d_name);
      if (n <= 0 || (size_t)n >= sizeof(child))
         continue;
      char full[PATH_MAX];
      n = snprintf(full, sizeof(full), "%s/%s", root, child);
      struct stat st;
      if (n <= 0 || (size_t)n >= sizeof(full) || lstat(full, &st) != 0)
         continue;
      if (S_ISDIR(st.st_mode))
      {
         char probe[PATH_MAX];
         snprintf(probe, sizeof(probe), "%s/x", child);
         if (!code_collect_path_skipped(probe))
            list_walk(root, child, out, depth + 1);
      }
      else if (S_ISREG(st.st_mode) && path_wanted(child))
         (void)paths_add(out, child, strlen(child));
   }
   closedir(d);
}

static int cmp_str(const void *a, const void *b)
{
   return strcmp(*(char *const *)a, *(char *const *)b);
}

/* ---- persistence ---- */

typedef struct
{
   FILE *fp;
   int ok;
} lci_reader_t;

static void rd(lci_reader_t *r, void *dst, size_t n)
{
   if (r->ok && n && fread(dst, 1, n, r->fp) != n)
      r->ok = 0;
}

static uint32_t rd_u32(lci_reader_t *r)
{
   uint32_t v = 0;
   rd(r, &v, sizeof(v));
   return v;
}

static void *rd_array(lci_reader_t *r, uint32_t n, size_t size)
{
   if (!r->ok || !n)
      return NULL;
   if (n > (1u << 26))
   {
      r->ok = 0;
      return NULL;
   }
   void *p = malloc((size_t)n * size);
   if (!p)
   {
      r->ok = 0;
      return NULL;
   }
   rd(r, p, (size_t)n * size);
   return p;
}

/* Load a saved index into `x`. Any mismatch (version, root, corruption) leaves
 * `x` empty, which only costs a full parse. */
static void load(code_local_index_t *x)
{
   FILE *fp = fopen(x->cache, "rb");
   if (!fp)
      return;
   lci_reader_t r = {fp, 1};
   char magic[8];
   rd(&r, magic, sizeof(magic));
   if (!r.ok || memcmp(magic, LCI_MAGIC, 8) != 0 || rd_u32(&r) != LCI_VERSION ||
       rd_u32(&r) != LCI_ENDIAN)
   {
      fclose(fp);
      return;
   }
   uint32_t root_len = rd_u32(&r);
   char root[PATH_MAX];
   if (!r.ok || root_len >= sizeof(root))
   {
      fclose(fp);
      return;
   }
   rd(&r, root, root_len);
   root[root_len] = '\0';
   if (!r.ok || strcmp(root, x->root) != 0)
   {
      fclose(fp);
      return;
   }
   uint32_t nstrings = rd_u32(&r);
   for (uint32_t i = 0; r.ok && i < nstrings; i++)
   {
      uint32_t len = rd_u32(&r);
      if (len > (1u << 20))
      {
         r.ok = 0;
         break;
      }
      char *s = malloc(len + 1);
      if (!s)
      {
         r.ok = 0;
         break;
      }
      rd(&r, s, len);
      s[len] = '\0';
      if (!r.ok || strings_intern(&x->strings, s, len) != i)
         r.ok = 0;
      free(s);
   }
   uint32_t nfiles = rd_u32(&r);
   for (uint32_t i = 0; r.ok && i < nfiles; i++)
   {
      lci_file_t f = {0};
      rd(&r, &f.path, sizeof(f.path));
      rd(&r, &f.module, sizeof(f.module));
      rd(&r, &f.mtime_ns, sizeof(f.mtime_ns));
      rd(&r, &f.size, sizeof(f.size));
      rd(&r, &f.inode, sizeof(f.inode));
      rd(&r, &f.length, sizeof(f.length));
      f.ndefs = rd_u32(&r);
      f.defs = rd_array(&r, f.ndefs, sizeof(*f.defs));
      f.ncalls = rd_u32(&r);
      f.calls = rd_array(&r, f.ncalls, sizeof(*f.calls));
      f.nimports = rd_u32(&r);
      f.imports = rd_array(&r, f.nimports, sizeof(*f.imports));
      f.nposts = rd_u32(&r);
      f.posts = rd_array(&r, f.nposts, sizeof(*f.posts));
      if (!r.ok || f.path >= nstrings || files_push(x, &f) != 0)
      {
         file_free(&f);
         r.ok = 0;
      }
   }
   fclose(fp);
   if (!r.ok)
   {
      for (uint32_t i = 0; i < x->nfiles; i++)
         file_free(&x->files[i]);
      x->nfiles = 0;
      strings_free(&x->strings);
   }
}

/* Write the index with a compacted string table: only strings still referenced
 * survive, so removed files and edited contents do not accumulate. */
static int save(code_local_index_t *x)
{
   uint32_t *remap = malloc((x->strings.count ? x->strings.count : 1) * sizeof(*remap));
   if (!remap)
      return -1;
   for (uint32_t i = 0; i < x->strings.count; i++)
      remap[i] = UINT32_MAX;
   lci_strings_t fresh = {0};
#define LCI_REMAP(id)                                                                              \
   do                                                                                              \
   {                                                                                               \
      if (remap[(id)] == UINT32_MAX)                                                               \
         remap[(id)] = strings_intern_z(&fresh, x->strings.strings[(id)]);                         \
      (id) = remap[(id)];                                                                          \
   } while (0)
   for (uint32_t i = 0; i < x->nfiles; i++)
   {
      lci_file_t *f = &x->files[i];
      LCI_REMAP(f->path);
      LCI_REMAP(f->module);
      for (uint32_t k = 0; k < f->ndefs; k++)
      {
         LCI_REMAP(f->defs[k].name);
         LCI_REMAP(f->defs[k].kind);
      }
      for (uint32_t k = 0; k < f->ncalls; k++)
      {
         LCI_REMAP(f->calls[k].caller);
         LCI_REMAP(f->calls[k].callee);
      }
      for (uint32_t k = 0; k < f->nimports; k++)
         LCI_REMAP(f->imports[k]);
      for (uint32_t k = 0; k < f->nposts; k++)
         LCI_REMAP(f->posts[k].term);
      qsort(f->posts, f->nposts, sizeof(*f->posts), cmp_post);
   }
#undef LCI_REMAP
   free(remap);
   strings_free(&x->strings);
   x->strings = fresh;

   char tmp[PATH_MAX + 32];
   static unsigned long seq;
   snprintf(tmp, sizeof(tmp), "%s.%ld.%lu.tmp", x->cache, (long)getpid(),
            __atomic_fetch_add(&seq, 1, __ATOMIC_RELAXED));
   FILE *fp = fopen(tmp, "wb");
   if (!fp)
      return -1;
   int ok = 1;
#define W(ptr, n) (ok = ok && ((n) == 0 || fwrite((ptr), 1, (n), fp) == (n)))
   uint32_t version = LCI_VERSION, endian = LCI_ENDIAN;
   uint32_t root_len = (uint32_t)strlen(x->root);
   W(LCI_MAGIC, 8);
   W(&version, sizeof(version));
   W(&endian, sizeof(endian));
   W(&root_len, sizeof(root_len));
   W(x->root, root_len);
   W(&x->strings.count, sizeof(uint32_t));
   for (uint32_t i = 0; i < x->strings.count; i++)
   {
      uint32_t len = (uint32_t)strlen(x->strings.strings[i]);
      W(&len, sizeof(len));
      W(x->strings.strings[i], len);
   }
   W(&x->nfiles, sizeof(uint32_t));
   for (uint32_t i = 0; i < x->nfiles; i++)
   {
      const lci_file_t *f = &x->files[i];
      W(&f->path, sizeof(f->path));
      W(&f->module, sizeof(f->module));
      W(&f->mtime_ns, sizeof(f->mtime_ns));
      W(&f->size, sizeof(f->size));
      W(&f->inode, sizeof(f->inode));
      W(&f->length, sizeof(f->length));
      W(&f->ndefs, sizeof(uint32_t));
      W(f->defs, f->ndefs * sizeof(*f->defs));
      W(&f->ncalls, sizeof(uint32_t));
      W(f->calls, f->ncalls * sizeof(*f->calls));
      W(&f->nimports, sizeof(uint32_t));
      W(f->imports, f->nimports * sizeof(*f->imports));
      W(&f->nposts, sizeof(uint32_t));
      W(f->posts, f->nposts * sizeof(*f->posts));
   }
#undef W
   if (fclose(fp) != 0)
      ok = 0;
   if (!ok || rename(tmp, x->cache) != 0)
   {
      unlink(tmp);
      return -1;
   }
   return 0;
}

/* ---- refresh ---- */

static int64_t mtime_ns(const struct stat *st)
{
#if defined(__APPLE__)
   return (int64_t)st->st_mtimespec.tv_sec * 1000000000LL + st->st_mtimespec.tv_nsec;
#else
   return (int64_t)st->st_mtim.tv_sec * 1000000000LL + st->st_mtim.tv_nsec;
#endif
}

/* ---- parallel parsing ----
 *
 * Changed files are parsed on several threads: each worker interns into its own
 * string table, and the results are folded into the index's table afterwards on
 * one thread. The extractors and tree-sitter keep no shared state. */

typedef struct
{
   uint32_t file; /* index in x->files */
   char *rel;
   int worker;
   lci_file_t parsed;
   int ok;
} work_item_t;

typedef struct
{
   work_item_t *items;
   size_t count, cap;
} work_t;

static int work_add(work_t *w, uint32_t file, const char *rel)
{
   if (w->count == w->cap)
   {
      size_t cap = w->cap ? w->cap * 2 : 256;
      work_item_t *grown = realloc(w->items, cap * sizeof(*grown));
      if (!grown)
         return -1;
      w->items = grown;
      w->cap = cap;
   }
   char *copy = strdup(rel);
   if (!copy)
      return -1;
   memset(&w->items[w->count], 0, sizeof(w->items[w->count]));
   w->items[w->count].file = file;
   w->items[w->count].rel = copy;
   w->count++;
   return 0;
}

static void work_free(work_t *w)
{
   for (size_t i = 0; i < w->count; i++)
   {
      free(w->items[i].rel);
      file_free(&w->items[i].parsed);
   }
   free(w->items);
   memset(w, 0, sizeof(*w));
}

typedef struct
{
   const char *root;
   work_t *work;
   size_t *next;
   pthread_mutex_t *lock;
   lci_strings_t strings;
   int id;
} worker_t;

static void *parse_worker(void *arg)
{
   worker_t *wk = arg;
   for (;;)
   {
      pthread_mutex_lock(wk->lock);
      size_t i = (*wk->next)++;
      pthread_mutex_unlock(wk->lock);
      if (i >= wk->work->count)
         break;
      work_item_t *item = &wk->work->items[i];
      char full[PATH_MAX];
      int n = snprintf(full, sizeof(full), "%s/%s", wk->root, item->rel);
      struct stat st;
      if (n <= 0 || (size_t)n >= sizeof(full) || stat(full, &st) != 0)
         continue;
      char *content = read_text(full, (int64_t)st.st_size);
      if (!content)
         continue;
      item->worker = wk->id;
      item->ok = parse_file(&wk->strings, item->rel, content, &item->parsed) == 0;
      free(content);
   }
   return NULL;
}

static long cpu_count(void)
{
   long n = sysconf(_SC_NPROCESSORS_ONLN);
   return n > 0 ? n : 1;
}

/* Parse every queued file and fold the results into x. Returns how many were
 * parsed. */
static int parse_all(code_local_index_t *x, work_t *work)
{
   if (!work->count)
      return 0;
   long threads = cpu_count();
   if (threads > 16)
      threads = 16;
   if ((size_t)threads > work->count / 4 + 1)
      threads = (long)(work->count / 4 + 1);
   worker_t *workers = calloc((size_t)threads, sizeof(*workers));
   pthread_t *tids = calloc((size_t)threads, sizeof(*tids));
   if (!workers || !tids)
   {
      free(workers);
      free(tids);
      return 0;
   }
   pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
   size_t next = 0;
   long started = 0;
   for (long i = 0; i < threads; i++)
   {
      workers[i] = (worker_t){x->root, work, &next, &lock, {0}, (int)i};
      if (i == 0 || pthread_create(&tids[i], NULL, parse_worker, &workers[i]) == 0)
         started = i + 1;
      else
         break;
   }
   parse_worker(&workers[0]); /* this thread works too */
   for (long i = 1; i < started; i++)
      pthread_join(tids[i], NULL);

   int parsed = 0;
   for (size_t i = 0; i < work->count; i++)
   {
      work_item_t *item = &work->items[i];
      if (!item->ok)
         continue;
      lci_strings_t *local = &workers[item->worker].strings;
      lci_file_t *f = &item->parsed;
#define LCI_GLOBAL(id) ((id) = strings_intern_z(&x->strings, local->strings[(id)]))
      LCI_GLOBAL(f->module);
      for (uint32_t k = 0; k < f->ndefs; k++)
      {
         LCI_GLOBAL(f->defs[k].name);
         LCI_GLOBAL(f->defs[k].kind);
      }
      for (uint32_t k = 0; k < f->ncalls; k++)
      {
         LCI_GLOBAL(f->calls[k].caller);
         LCI_GLOBAL(f->calls[k].callee);
      }
      for (uint32_t k = 0; k < f->nimports; k++)
         LCI_GLOBAL(f->imports[k]);
      for (uint32_t k = 0; k < f->nposts; k++)
         LCI_GLOBAL(f->posts[k].term);
#undef LCI_GLOBAL
      qsort(f->posts, f->nposts, sizeof(*f->posts), cmp_post);
      lci_file_t *slot = &x->files[item->file];
      f->path = slot->path;
      f->mtime_ns = slot->mtime_ns;
      f->size = slot->size;
      f->inode = slot->inode;
      file_free(slot);
      *slot = *f;
      memset(f, 0, sizeof(*f));
      parsed++;
   }
   for (long i = 0; i < threads; i++)
      strings_free(&workers[i].strings);
   free(workers);
   free(tids);
   return parsed;
}

code_local_index_t *code_local_index_open(const char *root, int force, char *err, size_t err_cap)
{
   if (err && err_cap)
      err[0] = '\0';
   code_local_index_t *x = calloc(1, sizeof(*x));
   if (!x)
      return NULL;
   snprintf(x->root, sizeof(x->root), "%s", root);
   if (workspace_repo_identity(root, x->project, sizeof(x->project), NULL, 0) != 0 ||
       !x->project[0])
   {
      const char *slash = strrchr(root, '/');
      snprintf(x->project, sizeof(x->project), "%s", slash && slash[1] ? slash + 1 : root);
   }
   if (cache_path(root, x->cache, sizeof(x->cache)) != 0)
   {
      if (err && err_cap)
         snprintf(err, err_cap, "no writable cache directory for the local code index");
      free(x);
      return NULL;
   }
   if (!force)
      load(x);

   path_list_t listed = {0};
   if (list_git(root, &listed) != 0)
   {
      paths_free(&listed);
      list_walk(root, "", &listed, 0);
   }
   qsort(listed.paths, listed.count, sizeof(*listed.paths), cmp_str);

   /* Saved files are in path order (they are written in listing order); a
   cache that is not is discarded, which only costs a full parse. */
   for (uint32_t i = 1; i < x->nfiles; i++)
      if (strcmp(str_of(x, x->files[i - 1].path), str_of(x, x->files[i].path)) >= 0)
      {
         for (uint32_t k = 0; k < x->nfiles; k++)
            file_free(&x->files[k]);
         x->nfiles = 0;
         break;
      }
   uint32_t old_count = x->nfiles;
   lci_file_t *old = x->files;
   x->files = NULL;
   x->nfiles = x->cap = 0;
   uint32_t oi = 0;
   int changed = force || old_count == 0;
   work_t work = {0};

   for (size_t i = 0; i < listed.count; i++)
   {
      const char *rel = listed.paths[i];
      while (oi < old_count && strcmp(str_of(x, old[oi].path), rel) < 0)
      {
         file_free(&old[oi++]);
         x->removed++;
         changed = 1;
      }
      char full[PATH_MAX];
      int n = snprintf(full, sizeof(full), "%s/%s", root, rel);
      struct stat st;
      if (n <= 0 || (size_t)n >= sizeof(full) || stat(full, &st) != 0 || !S_ISREG(st.st_mode))
         continue;
      int64_t mt = mtime_ns(&st);
      if (oi < old_count && strcmp(str_of(x, old[oi].path), rel) == 0)
      {
         lci_file_t *prev = &old[oi++];
         if (prev->mtime_ns == mt && prev->size == (int64_t)st.st_size &&
             prev->inode == (uint64_t)st.st_ino)
         {
            x->reused++;
            (void)files_push(x, prev);
            continue;
         }
         file_free(prev);
      }
      changed = 1;
      lci_file_t f = {0};
      f.path = strings_intern_z(&x->strings, rel);
      f.mtime_ns = mt;
      f.size = (int64_t)st.st_size;
      f.inode = (uint64_t)st.st_ino;
      if (files_push(x, &f) != 0)
         continue;
      if (work_add(&work, x->nfiles - 1, rel) != 0)
         x->files[x->nfiles - 1].length = 0; /* listed, unindexed */
   }
   for (; oi < old_count; oi++)
   {
      file_free(&old[oi]);
      x->removed++;
      changed = 1;
   }
   free(old);
   x->parsed = parse_all(x, &work);
   work_free(&work);
   paths_free(&listed);

   double total = 0;
   for (uint32_t i = 0; i < x->nfiles; i++)
      total += x->files[i].length;
   x->avg_length = x->nfiles ? total / x->nfiles : 1.0;
   if (changed && save(x) != 0 && err && err_cap)
      snprintf(err, err_cap, "the local code index could not be saved to %s", x->cache);
   return x;
}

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
         int header = declaration_file(str_of(x, f->path));
         for (uint32_t k = 0; k < f->ndefs && n < FIND_CAP; k++)
         {
            const char *name = str_of(x, f->defs[k].name);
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
      cJSON_AddStringToObject(h, "file_path", str_of(x, found[i].file->path));
      cJSON_AddNumberToObject(h, "line", found[i].def->line);
      cJSON_AddNumberToObject(h, "line_end", found[i].def->line_end);
      cJSON_AddStringToObject(h, "kind", str_of(x, found[i].def->kind));
      cJSON_AddStringToObject(h, "name", str_of(x, found[i].def->name));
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
   for (uint32_t i = 0; i < x->nfiles && cJSON_GetArraySize(hits) < max; i++)
   {
      const lci_file_t *f = &x->files[i];
      for (uint32_t k = 0; k < f->ncalls && cJSON_GetArraySize(hits) < max; k++)
      {
         const char *caller = str_of(x, f->calls[k].caller);
         const char *callee = str_of(x, f->calls[k].callee);
         if (strcmp(callees ? caller : callee, symbol) != 0)
            continue;
         cJSON *h = cJSON_CreateObject();
         cJSON_AddStringToObject(h, "project", x->project);
         cJSON_AddStringToObject(h, "file_path", str_of(x, f->path));
         cJSON_AddStringToObject(h, callees ? "callee" : "caller", callees ? callee : caller);
         cJSON_AddNumberToObject(h, "line", f->calls[k].line);
         cJSON_AddItemToArray(hits, h);
      }
   }
   return out;
}

static const lci_file_t *file_at(const code_local_index_t *x, const char *rel)
{
   for (uint32_t i = 0; i < x->nfiles; i++)
      if (strcmp(str_of(x, x->files[i].path), rel) == 0)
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
      cJSON_AddStringToObject(d, "name", str_of(x, f->defs[k].name));
      cJSON_AddStringToObject(d, "kind", str_of(x, f->defs[k].kind));
      cJSON_AddNumberToObject(d, "line", f->defs[k].line);
      cJSON_AddNumberToObject(d, "line_end", f->defs[k].line_end);
      cJSON_AddItemToArray(defs, d);
   }
   for (uint32_t k = 0; k < f->nimports; k++)
      cJSON_AddItemToArray(imports, cJSON_CreateString(str_of(x, f->imports[k])));
   for (uint32_t k = 0; k < f->ncalls; k++)
   {
      cJSON *c = cJSON_CreateObject();
      cJSON_AddStringToObject(c, "caller", str_of(x, f->calls[k].caller));
      cJSON_AddStringToObject(c, "callee", str_of(x, f->calls[k].callee));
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
   if (str_of(x, tgt->module)[0])
      for (uint32_t k = 0; k < src->nimports; k++)
         if (src->imports[k] == tgt->module)
            return 1;
   for (uint32_t k = 0; k < src->ncalls; k++)
      if (str_of(x, src->calls[k].callee)[0] && defines(tgt, src->calls[k].callee))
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
         cJSON_AddItemToArray(deps, cJSON_CreateString(str_of(x, f->path)));
      if (cJSON_GetArraySize(dependents) < max && references(x, f, target))
         cJSON_AddItemToArray(dependents, cJSON_CreateString(str_of(x, f->path)));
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
   uint32_t id = strings_find(&q->x->strings, t, n);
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
   tokenize(query, query_token, &q);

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
         const char *name = str_of(x, f->defs[k].name);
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
      if (icontains(str_of(x, f->path), trimmed))
         h.score += 2.0;
      found[nfound++] = h;
   }
   qsort(found, nfound, sizeof(*found), cmp_hit);
   for (uint32_t i = 0; i < nfound && (int)i < max; i++)
   {
      const char *rel = str_of(x, found[i].f->path);
      cJSON *h = cJSON_CreateObject();
      cJSON_AddStringToObject(h, "project", x->project);
      cJSON_AddStringToObject(h, "file_path", rel);
      cJSON_AddNumberToObject(h, "line", found[i].line);
      cJSON_AddNumberToObject(h, "score", floor(found[i].score * 1000 + 0.5) / 1000);
      cJSON_AddStringToObject(h, "source", "local");
      if (found[i].has_symbol)
         cJSON_AddStringToObject(h, "symbol", str_of(x, found[i].symbol));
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

int code_local_index_root(const char *hint, char *out, size_t cap)
{
   (void)hint;
   (void)out;
   (void)cap;
   return -1;
}

code_local_index_t *code_local_index_open(const char *root, int force, char *err, size_t err_cap)
{
   (void)root;
   (void)force;
   if (err && err_cap)
      snprintf(err, err_cap, "the local code index is not available on this platform");
   return NULL;
}

void code_local_index_close(code_local_index_t *index)
{
   (void)index;
}

const char *code_local_index_project(const code_local_index_t *index)
{
   (void)index;
   return "";
}

const char *code_local_index_root_path(const code_local_index_t *index)
{
   (void)index;
   return "";
}

void code_local_index_relative(const code_local_index_t *index, const char *file, char *out,
                               size_t cap)
{
   (void)index;
   if (out && cap)
      snprintf(out, cap, "%s", file ? file : "");
}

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
