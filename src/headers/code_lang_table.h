/* code_lang_table.h: single canonical extension-to-language table shared by
 * the thin-client collector (code_collect.c) and tree-sitter extractor
 * (code_treesitter.c). Keeping one source of truth prevents compiled grammars
 * from becoming unreachable during `aimee index scan`. */
#ifndef AIMEE_CODE_LANG_TABLE_H
#define AIMEE_CODE_LANG_TABLE_H

#include <stddef.h>
#include <string.h>

typedef enum
{
   CODE_LANG_NONE = 0,
   CODE_LANG_C,
   CODE_LANG_CPP,
   CODE_LANG_CSHARP,
   CODE_LANG_PYTHON,
   CODE_LANG_GO,
   CODE_LANG_JAVASCRIPT,
   CODE_LANG_TYPESCRIPT,
   CODE_LANG_TSX,
   CODE_LANG_RUST,
   CODE_LANG_JAVA,
   CODE_LANG_RUBY,
   CODE_LANG_PHP,
   CODE_LANG_LUA,
   CODE_LANG_BASH,
   CODE_LANG_SWIFT,
   CODE_LANG_KOTLIN,
   CODE_LANG_DART,
   CODE_LANG_CSS,
   CODE_LANG_SCALA,
   CODE_LANG_GROOVY,
   CODE_LANG_OBJC,
   CODE_LANG_ELIXIR,
   CODE_LANG_POWERSHELL,
   /* Non-tree-sitter text/config formats collected for indexing. */
   CODE_LANG_MARKDOWN,
   CODE_LANG_YAML,
   CODE_LANG_TOML,
   CODE_LANG_JSON,
   /* S2 build/deployment manifest languages classified by filename or ext. */
   CODE_LANG_CMAKE,
   CODE_LANG_MAKE,
   CODE_LANG_DOCKERFILE
} code_lang_id_t;

typedef struct
{
   const char *ext;
   code_lang_id_t lang;
   const char *lang_name;
   int has_treesitter;
} code_lang_ext_entry_t;

/* Canonical extension table. Ambiguous extension ownership is recorded explicitly:
 * - `.m` belongs to Objective-C (not MATLAB).
 * - `.sc` belongs to Scala (Ammonite/Mill scripts).
 * - `.inc` is intentionally omitted (high-volume generated fragments). */
static const code_lang_ext_entry_t CODE_LANG_EXT_TABLE[] = {
    {".c", CODE_LANG_C, "c", 1},
    {".h", CODE_LANG_C, "c", 1},
    {".cpp", CODE_LANG_CPP, "cpp", 1},
    {".cc", CODE_LANG_CPP, "cpp", 1},
    {".cxx", CODE_LANG_CPP, "cpp", 1},
    {".hpp", CODE_LANG_CPP, "cpp", 1},
    {".hh", CODE_LANG_CPP, "cpp", 1},
    {".hxx", CODE_LANG_CPP, "cpp", 1},
    {".cs", CODE_LANG_CSHARP, "c_sharp", 1},
    {".py", CODE_LANG_PYTHON, "python", 1},
    {".go", CODE_LANG_GO, "go", 1},
    {".js", CODE_LANG_JAVASCRIPT, "javascript", 1},
    {".mjs", CODE_LANG_JAVASCRIPT, "javascript", 1},
    {".cjs", CODE_LANG_JAVASCRIPT, "javascript", 1},
    {".jsx", CODE_LANG_JAVASCRIPT, "javascript", 1},
    {".ts", CODE_LANG_TYPESCRIPT, "typescript", 1},
    {".mts", CODE_LANG_TYPESCRIPT, "typescript", 1},
    {".cts", CODE_LANG_TYPESCRIPT, "typescript", 1},
    {".tsx", CODE_LANG_TSX, "tsx", 1},
    {".rs", CODE_LANG_RUST, "rust", 1},
    {".java", CODE_LANG_JAVA, "java", 1},
    {".rb", CODE_LANG_RUBY, "ruby", 1},
    {".php", CODE_LANG_PHP, "php", 1},
    {".lua", CODE_LANG_LUA, "lua", 1},
    {".sh", CODE_LANG_BASH, "bash", 1},
    {".bash", CODE_LANG_BASH, "bash", 1},
    {".zsh", CODE_LANG_BASH, "bash", 1},
    {".swift", CODE_LANG_SWIFT, "swift", 1},
    {".kt", CODE_LANG_KOTLIN, "kotlin", 1},
    {".kts", CODE_LANG_KOTLIN, "kotlin", 1},
    {".dart", CODE_LANG_DART, "dart", 1},
    {".css", CODE_LANG_CSS, "css", 1},
    {".scala", CODE_LANG_SCALA, "scala", 1},
    {".sc", CODE_LANG_SCALA, "scala", 1},
    {".groovy", CODE_LANG_GROOVY, "groovy", 1},
    {".gradle", CODE_LANG_GROOVY, "groovy", 1},
    {".m", CODE_LANG_OBJC, "objc", 1},
    {".mm", CODE_LANG_OBJC, "objc", 1},
    {".ex", CODE_LANG_ELIXIR, "elixir", 1},
    {".exs", CODE_LANG_ELIXIR, "elixir", 1},
    {".ps1", CODE_LANG_POWERSHELL, "powershell", 1},
    {".psm1", CODE_LANG_POWERSHELL, "powershell", 1},
    {".md", CODE_LANG_MARKDOWN, "markdown", 0},
    {".yaml", CODE_LANG_YAML, "yaml", 0},
    {".yml", CODE_LANG_YAML, "yaml", 0},
    {".toml", CODE_LANG_TOML, "toml", 0},
    {".json", CODE_LANG_JSON, "json", 0},
    {".cmake", CODE_LANG_CMAKE, "cmake", 0},
    {".mk", CODE_LANG_MAKE, "make", 0},
};

#define CODE_LANG_EXT_COUNT (sizeof(CODE_LANG_EXT_TABLE) / sizeof(CODE_LANG_EXT_TABLE[0]))

static inline const code_lang_ext_entry_t *code_lang_lookup_ext(const char *ext)
{
   if (!ext || ext[0] != '.')
      return NULL;
   for (size_t i = 0; i < CODE_LANG_EXT_COUNT; i++)
      if (strcmp(ext, CODE_LANG_EXT_TABLE[i].ext) == 0)
         return &CODE_LANG_EXT_TABLE[i];
   return NULL;
}

static inline int code_lang_ends_with(const char *s, const char *suffix)
{
   size_t slen = strlen(s);
   size_t suflen = strlen(suffix);
   return slen >= suflen && strcmp(s + slen - suflen, suffix) == 0;
}

/* Exclude lockfiles and minified/generated bundles by name before size caps so
 * high-volume machine-generated artifacts never flood the code index. */
static inline int code_lang_is_excluded_generated_file(const char *base)
{
   static const char *const lockfiles[] = {
       "package-lock.json",
       "npm-shrinkwrap.json",
       "pnpm-lock.yaml",
       "yarn.lock",
       "Cargo.lock",
       "composer.lock",
       "poetry.lock",
       "Pipfile.lock",
       "Gemfile.lock",
       "flake.lock",
       NULL,
   };
   if (!base || !base[0])
      return 0;
   for (int i = 0; lockfiles[i]; i++)
      if (strcmp(base, lockfiles[i]) == 0)
         return 1;
   if (code_lang_ends_with(base, ".min.js") || code_lang_ends_with(base, ".min.css") ||
       code_lang_ends_with(base, ".min.mjs") || code_lang_ends_with(base, ".bundle.js"))
      return 1;
   return 0;
}


static inline const char *code_lang_basename(const char *path)
{
   if (!path)
      return "";
   const char *slash = strrchr(path, '/');
   return slash ? slash + 1 : path;
}

static inline code_lang_id_t code_lang_lookup_filename(const char *path)
{
   const char *base = code_lang_basename(path);
   if (!base[0])
      return CODE_LANG_NONE;
   if (strcmp(base, "CMakeLists.txt") == 0 || code_lang_ends_with(base, ".cmake"))
      return CODE_LANG_CMAKE;
   if (strcmp(base, "Makefile") == 0 || strcmp(base, "GNUmakefile") == 0 ||
       code_lang_ends_with(base, ".mk"))
      return CODE_LANG_MAKE;
   if (strcmp(base, "Dockerfile") == 0 || strncmp(base, "Dockerfile.", 11) == 0 ||
       strcmp(base, "Containerfile") == 0 || strncmp(base, "Containerfile.", 14) == 0)
      return CODE_LANG_DOCKERFILE;
   return CODE_LANG_NONE;
}

#endif /* AIMEE_CODE_LANG_TABLE_H */
