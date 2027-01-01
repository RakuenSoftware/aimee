/* extractors.c: source code parsing, definition extraction (functions, classes, structs) */
#include "aimee.h"
#include "extractors_extra.h"
#include "headers/code_treesitter.h"
#include "code_lang_table.h" /* §2 tree-sitter front-end (fallback to below) */
#include <ctype.h>

/* --- Extension mapping (derived from code_lang_table.h single source of truth) --- */

static code_lang_id_t resolve_code_lang(const char *ext)
{
   if (!ext || !*ext)
      return CODE_LANG_NONE;
   if (strcmp(ext, ".inc") == 0)
      return CODE_LANG_C; /* legacy direct-caller compatibility */
   if (strcmp(ext, ".dockerfile") == 0)
      return CODE_LANG_DOCKERFILE;
   const code_lang_ext_entry_t *e = code_lang_lookup_ext(ext);
   if (e)
      return e->lang;
   return code_lang_lookup_filename(ext);
}

int index_has_extractor(const char *ext)
{
   code_lang_id_t id = resolve_code_lang(ext);
   return id != CODE_LANG_NONE && id != CODE_LANG_MARKDOWN;
}

/* --- Utility: line iteration --- */

void for_each_line(const char *content, line_fn fn, void *ctx)
{
   const char *p = content;
   int lineno = 1;
   while (*p)
   {
      const char *eol = strchr(p, '\n');
      size_t len = eol ? (size_t)(eol - p) : strlen(p);

      /* Use a stack buffer for the line */
      char lbuf[4096];
      if (len >= sizeof(lbuf))
         len = sizeof(lbuf) - 1;
      memcpy(lbuf, p, len);
      lbuf[len] = '\0';

      fn(lbuf, lineno, ctx);
      lineno++;

      if (!eol)
         break;
      p = eol + 1;
   }
}

/* --- Utility: add a string to output array --- */

int add_str(char **out, int count, int max, const char *s)
{
   if (count >= max)
      return count;
   out[count] = strdup(s);
   return out[count] ? count + 1 : count;
}

int add_def(definition_t *out, int count, int max, const char *name, const char *kind, int line)
{
   if (count >= max)
      return count;
   size_t nlen = strlen(name);
   if (nlen >= sizeof(out[count].name))
      nlen = sizeof(out[count].name) - 1;
   memcpy(out[count].name, name, nlen);
   out[count].name[nlen] = '\0';
   size_t klen = strlen(kind);
   if (klen >= sizeof(out[count].kind))
      klen = sizeof(out[count].kind) - 1;
   memcpy(out[count].kind, kind, klen);
   out[count].kind[klen] = '\0';
   out[count].line = line;
   return count + 1;
}

int add_call(call_ref_t *out, int count, int max, const char *caller, const char *callee, int line)
{
   if (count >= max)
      return count;
   size_t clen = strlen(caller);
   if (clen >= sizeof(out[count].caller))
      clen = sizeof(out[count].caller) - 1;
   memcpy(out[count].caller, caller, clen);
   out[count].caller[clen] = '\0';
   size_t elen = strlen(callee);
   if (elen >= sizeof(out[count].callee))
      elen = sizeof(out[count].callee) - 1;
   memcpy(out[count].callee, callee, elen);
   out[count].callee[elen] = '\0';
   out[count].line = line;
   return count + 1;
}

/* --- Utility: extract quoted string after a position --- */

const char *extract_quoted(const char *p, char *buf, size_t len)
{
   char q = *p;
   if (q != '\'' && q != '"')
      return NULL;
   p++;
   const char *end = strchr(p, q);
   if (!end)
      return NULL;
   size_t slen = (size_t)(end - p);
   if (slen >= len)
      slen = len - 1;
   memcpy(buf, p, slen);
   buf[slen] = '\0';
   return buf;
}

/* Skip leading whitespace, return pointer */
const char *skip_ws(const char *s)
{
   while (*s && isspace((unsigned char)*s))
      s++;
   return s;
}

/* Extract identifier starting at p */
const char *extract_ident(const char *p, char *buf, size_t len)
{
   size_t i = 0;
   while (i < len - 1 && (isalnum((unsigned char)p[i]) || p[i] == '_'))
   {
      buf[i] = p[i];
      i++;
   }
   buf[i] = '\0';
   return i > 0 ? buf : NULL;
}

/* --- JavaScript / TypeScript imports --- */

static void js_import_line(const char *line, int lineno, void *ctx)
{
   import_ctx_t *ic = (import_ctx_t *)ctx;
   const char *p;

   (void)lineno;

   /* require('...') */
   p = strstr(line, "require(");
   if (p)
   {
      p += 8; /* skip require( */
      char buf[512];
      if (extract_quoted(p, buf, sizeof(buf)) && buf[0] == '.')
         ic->count = add_str(ic->out, ic->count, ic->max, buf);
      return;
   }

   /* import ... from '...' */
   p = strstr(line, "from ");
   if (p && strstr(line, "import"))
   {
      p += 5;
      p = skip_ws(p);
      char buf[512];
      if (extract_quoted(p, buf, sizeof(buf)) && buf[0] == '.')
         ic->count = add_str(ic->out, ic->count, ic->max, buf);
   }
}

/* --- JavaScript / TypeScript exports --- */

static void js_export_line(const char *line, int lineno, void *ctx)
{
   export_ctx_t *ec = (export_ctx_t *)ctx;
   const char *p;

   (void)lineno;

   if (strstr(line, "module.exports"))
   {
      ec->count = add_str(ec->out, ec->count, ec->max, "module.exports");
      return;
   }

   p = strstr(line, "export ");
   if (!p)
      return;
   p += 7;
   p = skip_ws(p);

   static const char *kw[] = {"function ", "class ",   "const ",          "let ",
                              "var ",      "default ", "async function ", NULL};

   for (int i = 0; kw[i]; i++)
   {
      if (strncmp(p, kw[i], strlen(kw[i])) == 0)
      {
         const char *np = p + strlen(kw[i]);
         np = skip_ws(np);
         char name[256];
         if (extract_ident(np, name, sizeof(name)))
            ec->count = add_str(ec->out, ec->count, ec->max, name);
         return;
      }
   }
}

/* --- TypeScript extras (interface, type, enum) --- */

static void ts_export_line(const char *line, int lineno, void *ctx)
{
   export_ctx_t *ec = (export_ctx_t *)ctx;
   const char *p;

   /* First check standard JS exports */
   js_export_line(line, lineno, ctx);

   p = strstr(line, "export ");
   if (!p)
      return;
   p += 7;
   p = skip_ws(p);

   static const char *ts_kw[] = {"interface ", "type ", "enum ", NULL};

   for (int i = 0; ts_kw[i]; i++)
   {
      if (strncmp(p, ts_kw[i], strlen(ts_kw[i])) == 0)
      {
         const char *np = p + strlen(ts_kw[i]);
         np = skip_ws(np);
         char name[256];
         if (extract_ident(np, name, sizeof(name)))
            ec->count = add_str(ec->out, ec->count, ec->max, name);
         return;
      }
   }
}

/* --- JavaScript routes --- */

static void js_route_line(const char *line, int lineno, void *ctx)
{
   export_ctx_t *rc = (export_ctx_t *)ctx;
   (void)lineno;

   static const char *methods[] = {"app.get(",    "app.post(",      "app.put(",
                                   "app.delete(", "router.get(",    "router.post(",
                                   "router.put(", "router.delete(", NULL};

   for (int i = 0; methods[i]; i++)
   {
      const char *p = strstr(line, methods[i]);
      if (p)
      {
         p += strlen(methods[i]);
         p = skip_ws(p);
         char buf[512];
         if (extract_quoted(p, buf, sizeof(buf)))
            rc->count = add_str(rc->out, rc->count, rc->max, buf);
         return;
      }
   }
}

/* --- JavaScript/TypeScript definitions --- */

static void js_def_line(const char *line, int lineno, void *ctx)
{
   def_ctx_t *dc = (def_ctx_t *)ctx;
   const char *p = skip_ws(line);

   /* function name( */
   if (strncmp(p, "function ", 9) == 0)
   {
      char name[256];
      if (extract_ident(p + 9, name, sizeof(name)))
         dc->count = add_def(dc->out, dc->count, dc->max, name, "definition", lineno);
      return;
   }

   /* async function name( */
   if (strncmp(p, "async function ", 15) == 0)
   {
      char name[256];
      if (extract_ident(p + 15, name, sizeof(name)))
         dc->count = add_def(dc->out, dc->count, dc->max, name, "definition", lineno);
      return;
   }

   /* class Name */
   if (strncmp(p, "class ", 6) == 0)
   {
      char name[256];
      if (extract_ident(p + 6, name, sizeof(name)))
         dc->count = add_def(dc->out, dc->count, dc->max, name, "definition", lineno);
      return;
   }

   /* TypeScript: interface, type, enum at top level */
   if (dc->is_ts)
   {
      if (strncmp(p, "interface ", 10) == 0)
      {
         char name[256];
         if (extract_ident(p + 10, name, sizeof(name)))
            dc->count = add_def(dc->out, dc->count, dc->max, name, "definition", lineno);
         return;
      }
      if (strncmp(p, "type ", 5) == 0)
      {
         char name[256];
         if (extract_ident(p + 5, name, sizeof(name)))
            dc->count = add_def(dc->out, dc->count, dc->max, name, "definition", lineno);
         return;
      }
      if (strncmp(p, "enum ", 5) == 0)
      {
         char name[256];
         if (extract_ident(p + 5, name, sizeof(name)))
            dc->count = add_def(dc->out, dc->count, dc->max, name, "definition", lineno);
         return;
      }
   }
}

/* --- Python --- */

static void py_import_line(const char *line, int lineno, void *ctx)
{
   import_ctx_t *ic = (import_ctx_t *)ctx;
   const char *p = skip_ws(line);

   (void)lineno;

   /* import app.dates [as dates], app.money */
   if (strncmp(p, "import ", 7) == 0)
   {
      p += 7;
      while (*p && *p != '#')
      {
         while (*p == ' ' || *p == '\t' || *p == ',')
            p++;
         const char *start = p;
         while (isalnum((unsigned char)*p) || *p == '_' || *p == '.')
            p++;
         size_t len = (size_t)(p - start);
         if (len > 0 && len < 512)
         {
            char buf[512];
            memcpy(buf, start, len);
            buf[len] = '\0';
            ic->count = add_str(ic->out, ic->count, ic->max, buf);
         }
         while (*p && *p != ',' && *p != '#')
            p++;
      }
      return;
   }

   /* Keep both the imported module and explicit module/member pair. The latter
    * is what lets `from app import dates` resolve exactly to app/dates.py while
    * the former keeps `from app.dates import symbol` attached to app.dates. */
   if (strncmp(p, "from ", 5) == 0)
   {
      p += 5;
      p = skip_ws(p);
      const char *module = p;
      while (isalnum((unsigned char)*p) || *p == '_' || *p == '.')
         p++;
      size_t module_len = (size_t)(p - module);
      p = skip_ws(p);
      if (module_len > 0 && strncmp(p, "import ", 7) == 0)
      {
         int module_has_name = 0;
         for (size_t i = 0; i < module_len; i++)
            if (isalnum((unsigned char)module[i]) || module[i] == '_')
               module_has_name = 1;
         if (module_has_name && module_len < 512)
         {
            char buf[512];
            memcpy(buf, module, module_len);
            buf[module_len] = '\0';
            ic->count = add_str(ic->out, ic->count, ic->max, buf);
         }

         p += 7;
         while (*p && *p != '#')
         {
            while (*p == ' ' || *p == '\t' || *p == ',' || *p == '(' || *p == ')')
               p++;
            const char *member = p;
            while (isalnum((unsigned char)*p) || *p == '_')
               p++;
            size_t member_len = (size_t)(p - member);
            if (member_len > 0 && !(member_len == 1 && member[0] == '*'))
            {
               char buf[512];
               int needs_dot = module_len > 0 && module[module_len - 1] != '.';
               if (module_len + (size_t)needs_dot + member_len < sizeof(buf))
               {
                  memcpy(buf, module, module_len);
                  size_t off = module_len;
                  if (needs_dot)
                     buf[off++] = '.';
                  memcpy(buf + off, member, member_len);
                  buf[off + member_len] = '\0';
                  ic->count = add_str(ic->out, ic->count, ic->max, buf);
               }
            }
            while (*p && *p != ',' && *p != '#')
               p++;
         }
      }
   }
}

static void slash_normalize(const char *in, char *out, size_t out_cap)
{
   if (!out || out_cap == 0)
      return;
   out[0] = '\0';
   if (!in)
      return;
   while (in[0] == '.' && (in[1] == '/' || in[1] == '\\'))
      in += 2;
   size_t n = 0;
   while (*in && n + 1 < out_cap)
   {
      char c = *in++;
      out[n++] = c == '\\' ? '/' : c;
   }
   out[n] = '\0';
}

int code_path_import_identity(const char *path, char *out, size_t out_cap)
{
   if (!path || !out || out_cap == 0)
      return -1;
   char normalized[MAX_PATH_LEN];
   slash_normalize(path, normalized, sizeof(normalized));
   size_t len = strlen(normalized);
   if (len > 3 && strcmp(normalized + len - 3, ".py") == 0)
   {
      normalized[len - 3] = '\0';
      len -= 3;
      if (len >= 9 && strcmp(normalized + len - 9, "/__init__") == 0)
         normalized[len - 9] = '\0';
      for (char *p = normalized; *p; p++)
         if (*p == '/')
            *p = '.';
   }
   snprintf(out, out_cap, "%s", normalized);
   return out[0] ? 0 : -1;
}

int code_import_identity(const char *importer_path, const char *raw_import, char *out,
                         size_t out_cap)
{
   if (!raw_import || !out || out_cap == 0)
      return -1;
   out[0] = '\0';
   size_t importer_len = importer_path ? strlen(importer_path) : 0;
   int python = importer_len > 3 && strcmp(importer_path + importer_len - 3, ".py") == 0;
   if (!python || raw_import[0] != '.')
   {
      slash_normalize(raw_import, out, out_cap);
      return out[0] ? 0 : -1;
   }

   char package[MAX_PATH_LEN];
   slash_normalize(importer_path, package, sizeof(package));
   char *slash = strrchr(package, '/');
   if (slash)
      *slash = '\0';
   else
      package[0] = '\0';
   for (char *p = package; *p; p++)
      if (*p == '/')
         *p = '.';

   size_t dots = 0;
   while (raw_import[dots] == '.')
      dots++;
   for (size_t level = 1; level < dots && package[0]; level++)
   {
      char *last = strrchr(package, '.');
      if (last)
         *last = '\0';
      else
         package[0] = '\0';
   }
   const char *suffix = raw_import + dots;
   if (package[0] && suffix[0])
      snprintf(out, out_cap, "%s.%s", package, suffix);
   else
      snprintf(out, out_cap, "%s%s", package, suffix);
   return out[0] ? 0 : -1;
}

int code_import_resolves_path(const char *importer_path, const char *raw_import,
                              const char *target_path)
{
   if (!importer_path || !raw_import || !target_path)
      return 0;
   char import_id[MAX_PATH_LEN];
   char target_id[MAX_PATH_LEN];
   if (code_import_identity(importer_path, raw_import, import_id, sizeof(import_id)) != 0 ||
       code_path_import_identity(target_path, target_id, sizeof(target_id)) != 0)
      return 0;
   if (strcmp(import_id, target_id) == 0)
      return 1;
   size_t target_len = strlen(target_id);
   return target_len + 9 < sizeof(target_id) && strncmp(import_id, target_id, target_len) == 0 &&
          strcmp(import_id + target_len, ".__init__") == 0;
}

static void py_export_line(const char *line, int lineno, void *ctx)
{
   export_ctx_t *ec = (export_ctx_t *)ctx;

   (void)lineno;

   /* Only top-level (no leading whitespace) */
   if (line[0] == ' ' || line[0] == '\t')
      return;

   if (strncmp(line, "def ", 4) == 0)
   {
      char name[256];
      if (extract_ident(line + 4, name, sizeof(name)))
         ec->count = add_str(ec->out, ec->count, ec->max, name);
      return;
   }
   if (strncmp(line, "class ", 6) == 0)
   {
      char name[256];
      if (extract_ident(line + 6, name, sizeof(name)))
         ec->count = add_str(ec->out, ec->count, ec->max, name);
   }
}

static void py_route_line(const char *line, int lineno, void *ctx)
{
   export_ctx_t *rc = (export_ctx_t *)ctx;
   const char *p = skip_ws(line);

   (void)lineno;

   static const char *decorators[] = {"@app.route(",  "@app.get(",    "@app.post(",    "@app.put(",
                                      "@app.delete(", "@router.get(", "@router.post(", NULL};

   for (int i = 0; decorators[i]; i++)
   {
      if (strncmp(p, decorators[i], strlen(decorators[i])) == 0)
      {
         const char *q = p + strlen(decorators[i]);
         q = skip_ws(q);
         char buf[512];
         if (extract_quoted(q, buf, sizeof(buf)))
            rc->count = add_str(rc->out, rc->count, rc->max, buf);
         return;
      }
   }
}

static void py_def_line(const char *line, int lineno, void *ctx)
{
   def_ctx_t *dc = (def_ctx_t *)ctx;

   /* Only top-level definitions */
   if (line[0] == ' ' || line[0] == '\t')
      return;

   if (strncmp(line, "def ", 4) == 0)
   {
      char name[256];
      if (extract_ident(line + 4, name, sizeof(name)))
         dc->count = add_def(dc->out, dc->count, dc->max, name, "definition", lineno);
      return;
   }
   if (strncmp(line, "class ", 6) == 0)
   {
      char name[256];
      if (extract_ident(line + 6, name, sizeof(name)))
         dc->count = add_def(dc->out, dc->count, dc->max, name, "definition", lineno);
   }
}

/* --- Go --- */

static void go_import_line(const char *line, int lineno, void *ctx)
{
   import_ctx_t *ic = (import_ctx_t *)ctx;
   const char *p = skip_ws(line);

   (void)lineno;

   /* import "..." or bare "..." inside import block */
   if (strncmp(p, "import ", 7) == 0)
      p += 7;
   p = skip_ws(p);

   char buf[512];
   if (extract_quoted(p, buf, sizeof(buf)))
      ic->count = add_str(ic->out, ic->count, ic->max, buf);
}

static void go_export_line(const char *line, int lineno, void *ctx)
{
   export_ctx_t *ec = (export_ctx_t *)ctx;
   const char *p = skip_ws(line);

   (void)lineno;

   static const char *kw[] = {"func ", "type ", "var ", "const ", NULL};

   for (int i = 0; kw[i]; i++)
   {
      if (strncmp(p, kw[i], strlen(kw[i])) == 0)
      {
         const char *np = p + strlen(kw[i]);
         /* Skip receiver for func: (r *Receiver) */
         if (i == 0 && *np == '(')
         {
            np = strchr(np, ')');
            if (!np)
               return;
            np++;
            np = skip_ws(np);
         }
         char name[256];
         if (extract_ident(np, name, sizeof(name)) && isupper((unsigned char)name[0]))
            ec->count = add_str(ec->out, ec->count, ec->max, name);
         return;
      }
   }
}

static void go_route_line(const char *line, int lineno, void *ctx)
{
   export_ctx_t *rc = (export_ctx_t *)ctx;
   (void)lineno;

   static const char *patterns[] = {"HandleFunc(", "Handle(",  ".Get(",   ".Post(",
                                    ".Put(",       ".Delete(", ".Patch(", NULL};

   for (int i = 0; patterns[i]; i++)
   {
      const char *p = strstr(line, patterns[i]);
      if (p)
      {
         p += strlen(patterns[i]);
         p = skip_ws(p);
         char buf[512];
         if (extract_quoted(p, buf, sizeof(buf)))
            rc->count = add_str(rc->out, rc->count, rc->max, buf);
         return;
      }
   }
}

static void go_def_line(const char *line, int lineno, void *ctx)
{
   def_ctx_t *dc = (def_ctx_t *)ctx;
   const char *p = skip_ws(line);

   static const char *kw[] = {"func ", "type ", "const ", "var ", NULL};

   for (int i = 0; kw[i]; i++)
   {
      if (strncmp(p, kw[i], strlen(kw[i])) == 0)
      {
         const char *np = p + strlen(kw[i]);
         /* Skip receiver */
         if (i == 0 && *np == '(')
         {
            np = strchr(np, ')');
            if (!np)
               return;
            np++;
            np = skip_ws(np);
         }
         char name[256];
         if (extract_ident(np, name, sizeof(name)))
            dc->count = add_def(dc->out, dc->count, dc->max, name, "definition", lineno);
         return;
      }
   }
}

/* --- Dispatch tables --- */

typedef enum
{
   LANG_JS = 0,
   LANG_TS,
   LANG_PY,
   LANG_GO,
   LANG_CS,
   LANG_SH,
   LANG_CSS,
   LANG_DART,
   LANG_C,
   LANG_LUA,
   LANG_JAVA,
   LANG_RUST,
   LANG_RUBY,
   LANG_KOTLIN,
   LANG_SWIFT,
   LANG_PHP,
   LANG_SCALA,
   LANG_GROOVY,
   LANG_OBJC,
   LANG_ELIXIR,
   LANG_POWERSHELL,
   LANG_CMAKE,
   LANG_MAKE,
   LANG_DOCKERFILE,
   LANG_YAML,
   LANG_TOML,
   LANG_JSON,
   LANG_UNKNOWN
} lang_t;

static lang_t detect_lang(const char *ext)
{
   switch (resolve_code_lang(ext))
   {
   case CODE_LANG_JAVASCRIPT: return LANG_JS;
   case CODE_LANG_TYPESCRIPT:
   case CODE_LANG_TSX:        return LANG_TS;
   case CODE_LANG_PYTHON:     return LANG_PY;
   case CODE_LANG_GO:         return LANG_GO;
   case CODE_LANG_CSHARP:     return LANG_CS;
   case CODE_LANG_BASH:       return LANG_SH;
   case CODE_LANG_CSS:        return LANG_CSS;
   case CODE_LANG_DART:       return LANG_DART;
   case CODE_LANG_C:
   case CODE_LANG_CPP:        return LANG_C;
   case CODE_LANG_LUA:        return LANG_LUA;
   case CODE_LANG_JAVA:       return LANG_JAVA;
   case CODE_LANG_RUST:       return LANG_RUST;
   case CODE_LANG_RUBY:       return LANG_RUBY;
   case CODE_LANG_KOTLIN:     return LANG_KOTLIN;
   case CODE_LANG_SWIFT:      return LANG_SWIFT;
   case CODE_LANG_PHP:        return LANG_PHP;
   case CODE_LANG_SCALA:      return LANG_SCALA;
   case CODE_LANG_GROOVY:     return LANG_GROOVY;
   case CODE_LANG_OBJC:       return LANG_OBJC;
   case CODE_LANG_ELIXIR:     return LANG_ELIXIR;
   case CODE_LANG_POWERSHELL: return LANG_POWERSHELL;
   case CODE_LANG_CMAKE:      return LANG_CMAKE;
   case CODE_LANG_MAKE:       return LANG_MAKE;
   case CODE_LANG_DOCKERFILE: return LANG_DOCKERFILE;
   case CODE_LANG_YAML:       return LANG_YAML;
   case CODE_LANG_TOML:       return LANG_TOML;
   case CODE_LANG_JSON:       return LANG_JSON;
   default:                   return LANG_UNKNOWN;
   }
}

int extract_imports(const char *ext, const char *content, char **out, int max)
{
   return extract_imports_sys(ext, content, out, NULL, max);
}

int extract_imports_sys(const char *ext, const char *content, char **out, int *sys, int max)
{
   lang_t lang = detect_lang(ext);
   import_ctx_t ctx = {out, 0, max, lang == LANG_TS, sys};
   if (sys)
      for (int i = 0; i < max; i++)
         sys[i] = 0; /* default: not a system/angle include */

   switch (lang)
   {
   case LANG_JS:
   case LANG_TS:
      for_each_line(content, js_import_line, &ctx);
      break;
   case LANG_PY:
      for_each_line(content, py_import_line, &ctx);
      break;
   case LANG_GO:
      for_each_line(content, go_import_line, &ctx);
      break;
   case LANG_CS:
      for_each_line(content, cs_import_line, &ctx);
      break;
   case LANG_SH:
      for_each_line(content, sh_import_line, &ctx);
      break;
   case LANG_CSS:
      for_each_line(content, css_import_line, &ctx);
      break;
   case LANG_DART:
      for_each_line(content, dart_import_line, &ctx);
      break;
   case LANG_C:
      for_each_line(content, c_import_line, &ctx);
      break;
   case LANG_LUA:
      for_each_line(content, lua_import_line, &ctx);
      break;
   case LANG_JAVA:
      for_each_line(content, java_import_line, &ctx);
      break;
   case LANG_RUST:
      for_each_line(content, rust_import_line, &ctx);
      break;
   case LANG_RUBY:
      for_each_line(content, ruby_import_line, &ctx);
      break;
   case LANG_KOTLIN:
      for_each_line(content, kotlin_import_line, &ctx);
      break;
   case LANG_SWIFT:
      for_each_line(content, swift_import_line, &ctx);
      break;
   case LANG_PHP:
      for_each_line(content, php_import_line, &ctx);
      break;
   default:
      break;
   }

   return ctx.count;
}

int extract_exports(const char *ext, const char *content, char **out, int max)
{
   lang_t lang = detect_lang(ext);
   export_ctx_t ctx = {out, 0, max};

   switch (lang)
   {
   case LANG_JS:
      for_each_line(content, js_export_line, &ctx);
      break;
   case LANG_TS:
      for_each_line(content, ts_export_line, &ctx);
      break;
   case LANG_PY:
      for_each_line(content, py_export_line, &ctx);
      break;
   case LANG_GO:
      for_each_line(content, go_export_line, &ctx);
      break;
   case LANG_CS:
      for_each_line(content, cs_export_line, &ctx);
      break;
   case LANG_CSS:
      for_each_line(content, css_export_line, &ctx);
      break;
   case LANG_DART:
      for_each_line(content, dart_export_line, &ctx);
      break;
   case LANG_C:
      for_each_line(content, c_export_line, &ctx);
      break;
   case LANG_LUA:
      for_each_line(content, lua_export_line, &ctx);
      break;
   case LANG_JAVA:
      for_each_line(content, java_export_line, &ctx);
      break;
   case LANG_RUST:
      for_each_line(content, rust_export_line, &ctx);
      break;
   case LANG_RUBY:
      for_each_line(content, ruby_export_line, &ctx);
      break;
   case LANG_KOTLIN:
      for_each_line(content, kotlin_export_line, &ctx);
      break;
   case LANG_SWIFT:
      for_each_line(content, swift_export_line, &ctx);
      break;
   case LANG_PHP:
      for_each_line(content, php_export_line, &ctx);
      break;
   default:
      break;
   }

   return ctx.count;
}

int extract_routes(const char *ext, const char *content, char **out, int max)
{
   lang_t lang = detect_lang(ext);
   export_ctx_t ctx = {out, 0, max};

   switch (lang)
   {
   case LANG_JS:
   case LANG_TS:
      for_each_line(content, js_route_line, &ctx);
      break;
   case LANG_PY:
      for_each_line(content, py_route_line, &ctx);
      break;
   case LANG_GO:
      for_each_line(content, go_route_line, &ctx);
      break;
   case LANG_CS:
      for_each_line(content, cs_route_line, &ctx);
      break;
   case LANG_JAVA:
      for_each_line(content, java_route_line, &ctx);
      break;
   case LANG_RUBY:
      for_each_line(content, ruby_route_line, &ctx);
      break;
   case LANG_KOTLIN:
      for_each_line(content, kotlin_route_line, &ctx);
      break;
   default:
      break;
   }

   return ctx.count;
}

int code_def_end_line(const char *content, int start_line, const char *ext)
{
   if (!content || start_line < 1)
      return start_line < 1 ? 1 : start_line;
   lang_t lang = detect_lang(ext);

   /* Walk to the start of line `start_line` (1-based). */
   const char *p = content;
   int line = 1;
   while (line < start_line && *p)
   {
      if (*p == '\n')
         line++;
      p++;
   }
   if (!*p)
      return start_line;

   if (lang == LANG_PY)
   {
      /* Body = the run of following lines indented deeper than the def line;
       * blank lines don't end it and trailing blanks aren't included. */
      int def_indent = 0;
      const char *q = p;
      while (*q == ' ' || *q == '\t')
      {
         def_indent++;
         q++;
      }
      int end = start_line, cur = start_line;
      const char *r = p;
      while (*r && *r != '\n')
         r++;
      while (*r == '\n')
      {
         r++;
         cur++;
         if (!*r)
            break;
         const char *s = r;
         int indent = 0;
         while (*s == ' ' || *s == '\t')
         {
            indent++;
            s++;
         }
         int blank = (*s == '\n' || *s == '\r' || *s == '\0');
         if (!blank && indent <= def_indent)
            break;
         if (!blank)
            end = cur;
         while (*r && *r != '\n')
            r++;
      }
      return end;
   }

   /* C-family (and most brace languages): match the symbol's first `{` to its
    * closing `}`. No `{` (a declaration / one-liner) -> the start line. Braces
    * inside strings/comments can skew this; acceptable for an advisory span. */
   int depth = 0, seen_open = 0, cur = start_line, scanned = 0;
   for (const char *r = p; *r && scanned < 2000000; r++, scanned++)
   {
      char c = *r;
      if (c == '\n')
         cur++;
      else if (c == '{')
      {
         depth++;
         seen_open = 1;
      }
      else if (c == '}')
      {
         depth--;
         if (seen_open && depth <= 0)
            return cur;
      }
   }
   return start_line;
}


/* --- S1 fallback definition extractors (active when tree-sitter is absent) --- */

static void css_def_line(const char *line, int lineno, void *ud)
{
   def_ctx_t *ctx = (def_ctx_t *)ud;
   const char *p = line;
   while (*p == ' ' || *p == '\t')
      p++;
   if (*p == '.' || *p == '#')
   {
      p++;
      char name[128];
      size_t k = 0;
      while (*p && (isalnum((unsigned char)*p) || *p == '_' || *p == '-') && k + 1 < sizeof(name))
         name[k++] = *p++;
      name[k] = '\0';
      if (k > 0 && strchr(p, '{'))
         ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "selector", lineno);
   }
   else if (strncmp(p, "@keyframes ", 11) == 0)
   {
      p += 11;
      while (*p == ' ' || *p == '\t')
         p++;
      char name[128];
      size_t k = 0;
      while (*p && (isalnum((unsigned char)*p) || *p == '_' || *p == '-') && k + 1 < sizeof(name))
         name[k++] = *p++;
      name[k] = '\0';
      if (k > 0)
         ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "type", lineno);
   }
   else if (strncmp(p, "--", 2) == 0)
   {
      char name[128];
      size_t k = 0;
      while (*p && (isalnum((unsigned char)*p) || *p == '_' || *p == '-') && k + 1 < sizeof(name))
         name[k++] = *p++;
      name[k] = '\0';
      if (k > 2 && *p == ':')
         ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "var", lineno);
   }
}

static void scala_groovy_def_line(const char *line, int lineno, void *ud)
{
   def_ctx_t *ctx = (def_ctx_t *)ud;
   const char *p = line;
   while (*p == ' ' || *p == '\t')
      p++;
   static const char *const mods[] = {"public ", "private ", "protected ", "override ",
                                      "final ",  "sealed ",  "case ",      "abstract ",
                                      "static ", NULL};
   for (int changed = 1; changed;)
   {
      changed = 0;
      for (int i = 0; mods[i]; i++)
      {
         size_t mlen = strlen(mods[i]);
         if (strncmp(p, mods[i], mlen) == 0)
         {
            p += mlen;
            while (*p == ' ' || *p == '\t')
               p++;
            changed = 1;
         }
      }
   }
   static const struct
   {
      const char *kw;
      size_t len;
      const char *kind;
   } kws[] = {
       {"def ", 4, "function"},
       {"class ", 6, "class"},
       {"object ", 7, "object"},
       {"trait ", 6, "trait"},
       {"interface ", 10, "interface"},
       {"task ", 5, "task"},
   };
   for (size_t i = 0; i < sizeof(kws) / sizeof(kws[0]); i++)
   {
      if (strncmp(p, kws[i].kw, kws[i].len) == 0)
      {
         const char *q = p + kws[i].len;
         while (*q == ' ' || *q == '\t')
            q++;
         char name[128];
         if (extract_ident(q, name, sizeof(name)))
            ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, kws[i].kind, lineno);
         return;
      }
   }
}

static void objc_def_line(const char *line, int lineno, void *ud)
{
   def_ctx_t *ctx = (def_ctx_t *)ud;
   const char *p = line;
   while (*p == ' ' || *p == '\t')
      p++;
   if (strncmp(p, "@interface ", 11) == 0 || strncmp(p, "@implementation ", 16) == 0 ||
       strncmp(p, "@protocol ", 10) == 0)
   {
      const char *q = strchr(p, ' ');
      if (!q)
         return;
      while (*q == ' ' || *q == '\t')
         q++;
      char name[128];
      if (extract_ident(q, name, sizeof(name)))
         ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "class", lineno);
   }
   else if ((*p == '-' || *p == '+') && (p[1] == ' ' || p[1] == '('))
   {
      const char *rp = strchr(p, ')');
      if (!rp)
         return;
      const char *q = rp + 1;
      while (*q == ' ' || *q == '\t')
         q++;
      char name[128];
      if (extract_ident(q, name, sizeof(name)))
         ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "method", lineno);
   }
}

static void elixir_def_line(const char *line, int lineno, void *ud)
{
   def_ctx_t *ctx = (def_ctx_t *)ud;
   const char *p = line;
   while (*p == ' ' || *p == '\t')
      p++;
   static const struct
   {
      const char *kw;
      size_t len;
      const char *kind;
   } kws[] = {
       {"defmodule ", 10, "module"},
       {"defprotocol ", 12, "protocol"},
       {"defmacro ", 9, "macro"},
       {"defp ", 5, "function"},
       {"def ", 4, "function"},
   };
   for (size_t i = 0; i < sizeof(kws) / sizeof(kws[0]); i++)
   {
      if (strncmp(p, kws[i].kw, kws[i].len) == 0)
      {
         const char *q = p + kws[i].len;
         while (*q == ' ' || *q == '\t')
            q++;
         char name[128];
         size_t k = 0;
         while (*q && (isalnum((unsigned char)*q) || *q == '_' || *q == '.') &&
                k + 1 < sizeof(name))
            name[k++] = *q++;
         name[k] = '\0';
         if (k > 0)
            ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, kws[i].kind, lineno);
         return;
      }
   }
}

static void powershell_def_line(const char *line, int lineno, void *ud)
{
   def_ctx_t *ctx = (def_ctx_t *)ud;
   const char *p = line;
   while (*p == ' ' || *p == '\t')
      p++;
   if (strncasecmp(p, "function ", 9) == 0 || strncasecmp(p, "filter ", 7) == 0 ||
       strncasecmp(p, "class ", 6) == 0)
   {
      const char *kind = (strncasecmp(p, "class ", 6) == 0) ? "class" : "function";
      const char *q = strchr(p, ' ');
      if (!q)
         return;
      while (*q == ' ' || *q == '\t')
         q++;
      char name[128];
      size_t k = 0;
      while (*q && (isalnum((unsigned char)*q) || *q == '_' || *q == '-') && k + 1 < sizeof(name))
         name[k++] = *q++;
      name[k] = '\0';
      if (k > 0)
         ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, kind, lineno);
   }
}

/* --- S2: Build & configuration structural symbol extractors --- */

static int is_sym_char(char c)
{
   return isalnum((unsigned char)c) || c == '_' || c == '-' || c == '.';
}

static void cmake_def_line(const char *line, int lineno, void *ud)
{
   def_ctx_t *ctx = (def_ctx_t *)ud;
   const char *p = line;
   while (*p == ' ' || *p == '\t')
      p++;
   if (*p == '#' || !*p)
      return;
   static const struct
   {
      const char *kw;
      size_t len;
      const char *kind;
   } kws[] = {
       {"add_executable", 14, "target"},
       {"add_library", 11, "target"},
       {"add_custom_target", 17, "target"},
       {"function", 8, "function"},
       {"macro", 5, "macro"},
   };
   for (size_t i = 0; i < sizeof(kws) / sizeof(kws[0]); i++)
   {
      if (strncasecmp(p, kws[i].kw, kws[i].len) == 0)
      {
         const char *q = p + kws[i].len;
         while (*q == ' ' || *q == '\t')
            q++;
         if (*q != '(')
            continue;
         q++;
         while (*q == ' ' || *q == '\t' || *q == '"')
            q++;
         char name[128];
         size_t k = 0;
         while (*q && is_sym_char(*q) && k + 1 < sizeof(name))
            name[k++] = *q++;
         name[k] = '\0';
         if (k > 0 && name[0] != '$')
            ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, kws[i].kind, lineno);
         return;
      }
   }
}

static void make_def_line(const char *line, int lineno, void *ud)
{
   def_ctx_t *ctx = (def_ctx_t *)ud;
   if (!line[0] || line[0] == '\t' || line[0] == ' ' || line[0] == '#' || line[0] == '.')
      return;
   const char *colon = strchr(line, ':');
   if (!colon || colon == line)
      return;
   if (colon[1] == '=' || colon[1] == ':')
      return; /* variable assignment := or :: */
   /* Reject assignments like `FOO = bar:baz` before the colon. */
   for (const char *p = line; p < colon; p++)
      if (*p == '=' || *p == '?' || *p == '+' || *p == '$')
         return;
   char name[128];
   size_t k = 0;
   const char *p = line;
   while (p < colon && *p != ' ' && *p != '\t' && k + 1 < sizeof(name))
      name[k++] = *p++;
   name[k] = '\0';
   if (k > 0 && name[0] != '%')
      ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "target", lineno);
}

static void dockerfile_def_line(const char *line, int lineno, void *ud)
{
   def_ctx_t *ctx = (def_ctx_t *)ud;
   const char *p = line;
   while (*p == ' ' || *p == '\t')
      p++;
   if (*p == '#' || !*p)
      return;
   if (strncasecmp(p, "FROM ", 5) == 0 || strncasecmp(p, "FROM\t", 5) == 0)
   {
      const char *q = p + 5;
      while (*q)
      {
         if ((*q == ' ' || *q == '\t') && strncasecmp(q + 1, "AS", 2) == 0 &&
             (q[3] == ' ' || q[3] == '\t'))
         {
            const char *s = q + 4;
            while (*s == ' ' || *s == '\t')
               s++;
            char name[128];
            size_t k = 0;
            while (*s && is_sym_char(*s) && k + 1 < sizeof(name))
               name[k++] = *s++;
            name[k] = '\0';
            if (k > 0)
               ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "stage", lineno);
            return;
         }
         q++;
      }
   }
   else if (strncasecmp(p, "ARG ", 4) == 0 || strncasecmp(p, "ARG\t", 4) == 0)
   {
      const char *s = p + 4;
      while (*s == ' ' || *s == '\t')
         s++;
      char name[128];
      size_t k = 0;
      while (*s && (isalnum((unsigned char)*s) || *s == '_') && k + 1 < sizeof(name))
         name[k++] = *s++;
      name[k] = '\0';
      if (k > 0)
         ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "arg", lineno);
   }
}

typedef struct
{
   definition_t *out;
   int count;
   int max;
   int in_services_or_jobs;
} yaml_def_ctx_t;

static void yaml_def_line(const char *line, int lineno, void *ud)
{
   yaml_def_ctx_t *ctx = (yaml_def_ctx_t *)ud;
   size_t indent = 0;
   while (line[indent] == ' ')
      indent++;
   const char *p = line + indent;
   if (!*p || *p == '#' || *p == '-')
      return;
   if (indent == 0)
   {
      const char *colon = strchr(p, ':');
      if (!colon || colon == p)
         return;
      if (colon[1] != '\0' && colon[1] != ' ' && colon[1] != '\t' && colon[1] != '\r')
         return;
      char name[128];
      size_t k = 0;
      for (const char *q = p; q < colon && k + 1 < sizeof(name); q++)
      {
         if (!is_sym_char(*q))
            return;
         name[k++] = *q;
      }
      name[k] = '\0';
      if (k == 0)
         return;
      ctx->in_services_or_jobs = (strcmp(name, "services") == 0 || strcmp(name, "jobs") == 0);
      ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "key", lineno);
   }
   else if (indent == 2 && ctx->in_services_or_jobs)
   {
      const char *colon = strchr(p, ':');
      if (!colon || colon == p)
         return;
      if (colon[1] != '\0' && colon[1] != ' ' && colon[1] != '\t' && colon[1] != '\r')
         return;
      char name[128];
      size_t k = 0;
      for (const char *q = p; q < colon && k + 1 < sizeof(name); q++)
      {
         if (!is_sym_char(*q))
            return;
         name[k++] = *q;
      }
      name[k] = '\0';
      if (k > 0)
         ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "service", lineno);
   }
}

static void toml_def_line(const char *line, int lineno, void *ud)
{
   def_ctx_t *ctx = (def_ctx_t *)ud;
   const char *p = line;
   while (*p == ' ' || *p == '\t')
      p++;
   if (*p != '[')
      return;
   p++;
   if (*p == '[')
      p++;
   while (*p == ' ' || *p == '\t' || *p == '"')
      p++;
   char name[128];
   size_t k = 0;
   while (*p && *p != ']' && *p != '"' && *p != '\r' && *p != '\n' && k + 1 < sizeof(name))
   {
      if (is_sym_char(*p))
         name[k++] = *p;
      p++;
   }
   name[k] = '\0';
   if (k > 0)
      ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "section", lineno);
}

static void json_def_line(const char *line, int lineno, void *ud)
{
   def_ctx_t *ctx = (def_ctx_t *)ud;
   /* Top-level keys in standard 2-space formatted JSON objects. */
   if (line[0] != ' ' || line[1] != ' ' || line[2] != '"')
      return;
   const char *p = line + 3;
   const char *end = strchr(p, '"');
   if (!end || end == p)
      return;
   const char *after = end + 1;
   while (*after == ' ' || *after == '\t')
      after++;
   if (*after != ':')
      return;
   char name[128];
   size_t k = 0;
   for (const char *q = p; q < end && k + 1 < sizeof(name); q++)
      name[k++] = *q;
   name[k] = '\0';
   if (k > 0)
      ctx->count = add_def(ctx->out, ctx->count, ctx->max, name, "key", lineno);
}

int extract_definitions(const char *ext, const char *content, definition_t *out, int max)
{
   /* §2: prefer the tree-sitter front-end where a grammar is compiled in; fall through
    * to the hand-rolled line scanners below when it's absent or has no grammar for
    * `ext` (the default build, with no -DAIMEE_TREESITTER, always falls through). */
   if (code_treesitter_available(ext))
   {
      int n = code_treesitter_definitions(ext, content, out, max);
      if (n >= 0)
      {
         /* Tree-sitter's C/C++ grammar does NOT emit preprocessor macros, but the
          * hand-rolled C path does (def_kind='macro'). Preserve them on the
          * tree-sitter path by appending a macro-only scan, so the extractor swap
          * is not a macro regression (cpp-class-method-extraction §3). Macro names
          * carry a distinct def_kind, so they never collide with the tree-sitter
          * function/type defs already in out[0..n). detect_lang maps every C/C++
          * extension (.c/.h/.cpp/.cc/.cxx/.hpp/.hh/.hxx/.inc) to LANG_C — there is no
          * separate LANG_CPP — so this gate covers all C++ headers/sources. (Edge: if
          * tree-sitter already filled out[] to `max`, the macro pass is skipped; the
          * defs array is sized generously by callers, so this is not hit in practice.) */
         int n_orig = n;
         if (n < max && detect_lang(ext) == LANG_C)
         {
            c_def_ctx_t mctx = {out, n, max, 0};
            for_each_line(content, c_macro_def_line, &mctx);
            n = mctx.count;
         }
         /* Fill body-end lines for ONLY the appended macro defs (tree-sitter already
          * set line_end for its own defs; never overwrite them). */
         for (int i = n_orig; i < n; i++)
            if (out[i].line >= 1 && out[i].line_end <= 0)
               out[i].line_end = code_def_end_line(content, out[i].line, ext);
         return n;
      }
   }
   lang_t lang = detect_lang(ext);
   def_ctx_t ctx = {out, 0, max, lang == LANG_TS};
   int count = 0;

   switch (lang)
   {
   case LANG_JS:
   case LANG_TS:
      for_each_line(content, js_def_line, &ctx);
      break;
   case LANG_PY:
      for_each_line(content, py_def_line, &ctx);
      break;
   case LANG_GO:
      for_each_line(content, go_def_line, &ctx);
      break;
   case LANG_CS:
      for_each_line(content, cs_def_line, &ctx);
      break;
   case LANG_SH:
      for_each_line(content, sh_def_line, &ctx);
      break;
   case LANG_DART:
      for_each_line(content, dart_def_line, &ctx);
      break;
   case LANG_C:
   {
      c_def_ctx_t cctx = {out, 0, max, 0};
      for_each_line(content, c_def_line, &cctx);
      count = cctx.count;
      break;
   }
   case LANG_LUA:
      for_each_line(content, lua_def_line, &ctx);
      break;
   case LANG_JAVA:
      for_each_line(content, java_def_line, &ctx);
      break;
   case LANG_RUST:
      for_each_line(content, rust_def_line, &ctx);
      break;
   case LANG_RUBY:
      for_each_line(content, ruby_def_line, &ctx);
      break;
   case LANG_KOTLIN:
      for_each_line(content, kotlin_def_line, &ctx);
      break;
   case LANG_SWIFT:
      for_each_line(content, swift_def_line, &ctx);
      break;
   case LANG_PHP:
      for_each_line(content, php_def_line, &ctx);
      break;
   case LANG_CSS:
      for_each_line(content, css_def_line, &ctx);
      break;
   case LANG_SCALA:
   case LANG_GROOVY:
      for_each_line(content, scala_groovy_def_line, &ctx);
      break;
   case LANG_OBJC:
      for_each_line(content, objc_def_line, &ctx);
      break;
   case LANG_ELIXIR:
      for_each_line(content, elixir_def_line, &ctx);
      break;
   case LANG_POWERSHELL:
      for_each_line(content, powershell_def_line, &ctx);
      break;
   case LANG_CMAKE:
      for_each_line(content, cmake_def_line, &ctx);
      break;
   case LANG_MAKE:
      for_each_line(content, make_def_line, &ctx);
      break;
   case LANG_DOCKERFILE:
      for_each_line(content, dockerfile_def_line, &ctx);
      break;
   case LANG_YAML:
   {
      yaml_def_ctx_t yctx = {out, 0, max, 0};
      for_each_line(content, yaml_def_line, &yctx);
      count = yctx.count;
      break;
   }
   case LANG_TOML:
      for_each_line(content, toml_def_line, &ctx);
      break;
   case LANG_JSON:
      for_each_line(content, json_def_line, &ctx);
      break;
   default:
      break;
   }

   if (lang != LANG_C && lang != LANG_YAML)
      count = ctx.count;
   /* Fill each definition's body end line from the source span. */
   for (int i = 0; i < count; i++)
      if (out[i].line >= 1)
         out[i].line_end = code_def_end_line(content, out[i].line, ext);
   return count;
}

int extract_calls(const char *ext, const char *content, call_ref_t *out, int max)
{
   /* Prefer the tree-sitter front-end where it is compiled in and handles this language;
    * fall back to the hand-rolled per-line extractors otherwise (and in the default
    * build, where code_treesitter_* is a stub). */
   if (code_treesitter_available(ext))
   {
      int n = code_treesitter_calls(ext, content, out, max);
      if (n >= 0)
         return n;
   }

   lang_t lang = detect_lang(ext);
   call_ctx_t ctx;
   memset(&ctx, 0, sizeof(ctx));
   ctx.out = out;
   ctx.max = max;

   switch (lang)
   {
   case LANG_C:
      for_each_line(content, c_call_line, &ctx);
      break;
   case LANG_PY:
      for_each_line(content, py_call_line, &ctx);
      break;
   case LANG_JS:
   case LANG_TS:
      for_each_line(content, js_call_line, &ctx);
      break;
   case LANG_GO:
      for_each_line(content, go_call_line, &ctx);
      break;
   case LANG_CS:
   case LANG_DART:
   case LANG_LUA:
   case LANG_JAVA:
   case LANG_RUST:
   case LANG_RUBY:
   case LANG_KOTLIN:
   case LANG_SWIFT:
   case LANG_PHP:
      for_each_line(content, generic_call_line, &ctx);
      break;
   default:
      break;
   }

   return ctx.count;
}
