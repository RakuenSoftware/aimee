/* canonical_index_walk.c: filesystem traversal, build-manifest exclusion
 * parsing, binary extension filtering, and bounded file reads.
 * Split from canonical_index.c. */
#include "canonical_index_internal.h"
#include "aimee.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ---- File system traversal ------------------------------------- */

typedef struct
{
   char paths[64][256];
   int count;
} ci_exclusion_list_t;

static int ci_path_component_is_hidden(const char *component, size_t len)
{
   if (len == 0)
      return 0;
   return component[0] == '.';
}

int ci_path_has_hidden_component(const char *path)
{
   const char *p = path;
   while (*p == '/')
      p++;

   const char *start = p;
   for (;;)
   {
      if (*p == '/' || *p == '\0')
      {
         if (ci_path_component_is_hidden(start, (size_t)(p - start)))
            return 1;
         if (*p == '\0')
            break;
         p++;
         start = p;
      }
      else
      {
         p++;
      }
   }

   return 0;
}

/* A hidden final filename the thin-client collector legitimately sends. Mirror
 * its structural extension rule so one accepted dot-file cannot be dropped here
 * and make the complete manifest's expected count impossible to satisfy. */
static int ci_is_wanted_dotfile(const char *component, size_t len)
{
   if (len == 11 && strncmp(component, ".gitmodules", 11) == 0)
      return 1;
   for (size_t i = 1; i + 1 < len; i++)
      if (component[i] == '.')
         return 1;
   return 0;
}

/* Like ci_path_has_hidden_component, but a hidden FINAL (filename) component is
 * allowed when it is a wanted dotfile (ci_is_wanted_dotfile).
 * For thin-client file ingest: the client already gated the file set, and a
 * .gitmodules must be ingested; interior hidden DIRECTORY components (.git/,
 * .github/, ...) are still rejected. The exemption is for the FINAL component at
 * ANY depth (a/b/.gitmodules), not just repo-root — the client gates which paths
 * it sends, so the kb need not second-guess depth. (Leading slashes are tolerated
 * for parity with ci_path_has_hidden_component, though the sole caller already
 * rejects a leading '/'.) */
int ci_path_ingest_excluded(const char *path)
{
   const char *p = path;
   while (*p == '/')
      p++;

   const char *start = p;
   for (;;)
   {
      if (*p == '/' || *p == '\0')
      {
         size_t len = (size_t)(p - start);
         int is_final = (*p == '\0');
         if (ci_path_component_is_hidden(start, len) &&
             !(is_final && ci_is_wanted_dotfile(start, len)))
            return 1;
         if (is_final)
            break;
         p++;
         start = p;
      }
      else
      {
         p++;
      }
   }

   return 0;
}

static int ci_file_list_append(ci_file_list_t *list, const char *path)
{
   if (list->count >= list->max)
   {
      int next = list->max > 0 ? list->max * 2 : 1024;
      char **grown = realloc(list->paths, sizeof(*grown) * (size_t)next);
      if (!grown)
         return -1;
      list->paths = grown;
      list->max = next;
   }

   list->paths[list->count] = strdup(path);
   if (!list->paths[list->count])
      return -1;
   list->count++;
   return 0;
}

static int ci_ascii_contains(const char *haystack, const char *needle)
{
   size_t needle_len = strlen(needle);
   if (needle_len == 0)
      return 1;
   for (const char *p = haystack; *p; p++)
   {
      size_t i = 0;
      while (i < needle_len && p[i] &&
             toupper((unsigned char)p[i]) == toupper((unsigned char)needle[i]))
         i++;
      if (i == needle_len)
         return 1;
   }
   return 0;
}

static int ci_key_matches_output_subject(const char *key, const char *subject)
{
   size_t subject_len = strlen(subject);
   for (const char *p = key; *p; p++)
   {
      if (p > key && (isalnum((unsigned char)p[-1]) || p[-1] == '-'))
         continue;

      size_t i = 0;
      while (i < subject_len && p[i] &&
             toupper((unsigned char)p[i]) == toupper((unsigned char)subject[i]))
         i++;
      if (i != subject_len)
         continue;

      const char *after = p + subject_len;
      if (*after == '\0' || !isalnum((unsigned char)*after) || ci_ascii_contains(after, "DIR") ||
          ci_ascii_contains(after, "PATH") || ci_ascii_contains(after, "FILE"))
         return 1;
   }
   return 0;
}

static int ci_build_key_is_output(const char *key)
{
   int subject =
       ci_key_matches_output_subject(key, "BUILD") || ci_key_matches_output_subject(key, "OBJ") ||
       ci_key_matches_output_subject(key, "OUT") || ci_key_matches_output_subject(key, "OUTPUT") ||
       ci_key_matches_output_subject(key, "DIST") || ci_key_matches_output_subject(key, "TARGET") ||
       ci_key_matches_output_subject(key, "GEN") || ci_key_matches_output_subject(key, "GENERATED");
   int shape = ci_ascii_contains(key, "DIR") || ci_ascii_contains(key, "PATH") ||
               ci_ascii_contains(key, "FILE");
   return subject && shape;
}

static void ci_trim_token(char *token)
{
   while (*token == '"' || *token == '\'' || *token == '`')
      memmove(token, token + 1, strlen(token));
   size_t len = strlen(token);
   while (len > 0 && (token[len - 1] == '"' || token[len - 1] == '\'' || token[len - 1] == '`' ||
                      token[len - 1] == ';' || token[len - 1] == ',' || token[len - 1] == ')'))
      token[--len] = '\0';
}

int ci_join_path(char *out, size_t out_len, const char *base, const char *leaf)
{
   size_t base_len = strlen(base);
   size_t leaf_len = strlen(leaf);
   if (base_len + 1 + leaf_len >= out_len)
      return -1;
   memcpy(out, base, base_len);
   out[base_len] = '/';
   memcpy(out + base_len + 1, leaf, leaf_len + 1);
   return 0;
}

static void ci_exclusions_add(ci_exclusion_list_t *exclusions, const char *base_dir,
                              const char *token, int force_dir)
{
   if (exclusions->count >= (int)(sizeof(exclusions->paths) / sizeof(exclusions->paths[0])) ||
       !token || !*token || token[0] == '/' || strstr(token, "://") || strchr(token, '$') ||
       strchr(token, '*') || strchr(token, '%') || strchr(token, '&'))
      return;

   while (strncmp(token, "./", 2) == 0)
      token += 2;
   if (!*token || ci_path_has_hidden_component(token))
      return;

   char rel[256];
   if (base_dir && *base_dir)
   {
      if (ci_join_path(rel, sizeof(rel), base_dir, token) != 0)
         return;
   }
   else
   {
      size_t token_len = strlen(token);
      if (token_len >= sizeof(rel))
         return;
      memcpy(rel, token, token_len + 1);
   }

   const char *slash = strrchr(rel, '/');
   const char *dot = strrchr(rel, '.');
   int is_dir = force_dir || !dot || (slash && dot < slash);
   if (is_dir)
   {
      size_t len = strlen(rel);
      if (len + 1 < sizeof(rel) && rel[len - 1] != '/')
      {
         rel[len] = '/';
         rel[len + 1] = '\0';
      }
   }

   for (int i = 0; i < exclusions->count; i++)
      if (strcmp(exclusions->paths[i], rel) == 0)
         return;
   snprintf(exclusions->paths[exclusions->count++], sizeof(exclusions->paths[0]), "%s", rel);
}

static int ci_path_is_build_excluded(const ci_exclusion_list_t *exclusions, const char *rel_path)
{
   for (int i = 0; i < exclusions->count; i++)
   {
      const char *exclude = exclusions->paths[i];
      size_t len = strlen(exclude);
      if (len > 0 && exclude[len - 1] == '/')
      {
         if (strncmp(rel_path, exclude, len) == 0)
            return 1;
      }
      else if (strcmp(rel_path, exclude) == 0)
      {
         return 1;
      }
   }
   return 0;
}

static void ci_parse_build_assignment(ci_exclusion_list_t *exclusions, const char *base_dir,
                                      const char *key, char *value)
{
   if (!ci_build_key_is_output(key))
      return;

   char *comment = strchr(value, '#');
   if (comment)
      *comment = '\0';

   int force_dir = ci_ascii_contains(key, "DIR") || ci_ascii_contains(key, "PATH");
   char *save = NULL;
   for (char *tok = strtok_r(value, " \t\r\n", &save); tok; tok = strtok_r(NULL, " \t\r\n", &save))
   {
      ci_trim_token(tok);
      ci_exclusions_add(exclusions, base_dir, tok, force_dir);
   }
}

static void ci_parse_build_manifest(const char *root, const char *path,
                                    ci_exclusion_list_t *exclusions)
{
   const char *rel = path;
   size_t root_len = strlen(root);
   if (strncmp(path, root, root_len) == 0)
   {
      rel = path + root_len;
      if (*rel == '/')
         rel++;
   }

   char base_dir[256] = "";
   size_t rel_len = strlen(rel);
   if (rel_len >= sizeof(base_dir))
      return;
   memcpy(base_dir, rel, rel_len + 1);
   char *slash = strrchr(base_dir, '/');
   if (slash)
      *slash = '\0';
   else
      base_dir[0] = '\0';

   FILE *f = fopen(path, "r");
   if (!f)
      return;

   char line[1024];
   while (fgets(line, sizeof(line), f))
   {
      char *eq = strchr(line, '=');
      if (!eq)
         continue;
      *eq = '\0';

      char *key = line;
      while (*key == ' ' || *key == '\t')
         key++;
      char *end = key + strlen(key);
      while (end > key && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == ':' || end[-1] == '?' ||
                           end[-1] == '+'))
         *--end = '\0';

      ci_parse_build_assignment(exclusions, base_dir, key, eq + 1);
   }
   fclose(f);
}

static void ci_collect_build_exclusions(const char *root, ci_exclusion_list_t *exclusions)
{
   int rc;
   const char *probe_argv[] = {"git", "-C", root, "rev-parse", "--is-inside-work-tree", NULL};
   char *probe = ci_capture_argv(probe_argv, &rc);
   int in_git = (rc == 0 && probe && strncmp(probe, "true", 4) == 0);
   free(probe);

   char *out = NULL;
   if (in_git)
   {
      const char *list_argv[] = {
          "git", "-C", root, "ls-files", "--cached", "--others", "--exclude-standard", NULL};
      out = ci_capture_argv(list_argv, &rc);
   }
   else
   {
      const char *find_argv[] = {"find",   root,    "-maxdepth",      "4",  "-type", "f",
                                 "(",      "-name", "Makefile",       "-o", "-name", "makefile",
                                 "-o",     "-name", "GNUmakefile",    "-o", "-name", "*.mk",
                                 "-o",     "-name", "CMakeLists.txt", "-o", "-name", "package.json",
                                 "-o",     "-name", "pyproject.toml", "-o", "-name", "Cargo.toml",
                                 ")",      "!",     "-name",          ".*", "!",     "-path",
                                 "*/.*/*", NULL};
      out = ci_capture_argv(find_argv, &rc);
   }
   if (!out)
      return;

   size_t root_len = strlen(root);
   for (char *line = out, *nl; line && *line; line = nl ? nl + 1 : NULL)
   {
      nl = strchr(line, '\n');
      if (nl)
         *nl = '\0';
      if (!line[0] || ci_path_has_hidden_component(line))
         continue;

      const char *base = strrchr(line, '/');
      base = base ? base + 1 : line;
      if (strcmp(base, "Makefile") != 0 && strcmp(base, "makefile") != 0 &&
          strcmp(base, "GNUmakefile") != 0 && !strstr(base, ".mk") &&
          strcmp(base, "CMakeLists.txt") != 0 && strcmp(base, "package.json") != 0 &&
          strcmp(base, "pyproject.toml") != 0 && strcmp(base, "Cargo.toml") != 0)
         continue;

      char full[MAX_PATH_LEN];
      const char *path = line;
      if (in_git)
      {
         snprintf(full, sizeof(full), "%.*s/%s", (int)root_len, root, line);
         path = full;
      }
      ci_parse_build_manifest(root, path, exclusions);
   }
   free(out);
}

/* Extensions we know are binary blobs and should never be indexed.
 * Anything not on this list is given a chance — content sniffing in
 * ci_read_file_content will reject anything with embedded NULs. */
int ci_is_binary_extension(const char *ext)
{
   static const char *bin_exts[] = {
       /* images (svg is text, kept) */
       ".png",
       ".jpg",
       ".jpeg",
       ".gif",
       ".bmp",
       ".ico",
       ".webp",
       ".tiff",
       ".tif",
       ".heic",
       ".avif",
       ".psd",
       ".ai",
       /* archives */
       ".zip",
       ".tar",
       ".gz",
       ".tgz",
       ".bz2",
       ".tbz2",
       ".xz",
       ".txz",
       ".7z",
       ".rar",
       ".zst",
       ".lz4",
       ".lzma",
       ".jar",
       ".war",
       ".ear",
       ".whl",
       ".egg",
       /* compiled artefacts */
       ".o",
       ".a",
       ".so",
       ".dylib",
       ".dll",
       ".exe",
       ".obj",
       ".lib",
       ".pdb",
       ".class",
       ".pyc",
       ".pyo",
       ".wasm",
       /* media */
       ".mp3",
       ".mp4",
       ".m4a",
       ".m4v",
       ".avi",
       ".mov",
       ".mkv",
       ".wav",
       ".ogg",
       ".oga",
       ".ogv",
       ".flac",
       ".webm",
       ".opus",
       ".mid",
       ".midi",
       ".aiff",
       /* documents */
       ".pdf",
       ".doc",
       ".docx",
       ".xls",
       ".xlsx",
       ".ppt",
       ".pptx",
       ".odt",
       ".ods",
       ".odp",
       ".pages",
       ".numbers",
       ".key",
       /* fonts */
       ".ttf",
       ".otf",
       ".woff",
       ".woff2",
       ".eot",
       /* databases / containers */
       ".db",
       ".sqlite",
       ".sqlite3",
       ".mdb",
       ".dbf",
       /* misc binary */
       ".bin",
       ".dat",
       ".iso",
       ".dmg",
       ".deb",
       ".rpm",
       ".pkg",
       ".msi",
       ".apk",
       ".ipa",
       NULL,
   };
   if (!ext || !*ext)
      return 0;
   for (int i = 0; bin_exts[i]; i++)
      if (strcasecmp(ext, bin_exts[i]) == 0)
         return 1;
   return 0;
}

void ci_collect_text_files(const char *root, ci_file_list_t *list)
{
   ci_exclusion_list_t build_exclusions = {0};
   ci_collect_build_exclusions(root, &build_exclusions);

   int rc;
   const char *probe_argv[] = {"git", "-C", root, "rev-parse", "--is-inside-work-tree", NULL};
   char *probe = ci_capture_argv(probe_argv, &rc);
   int in_git = (rc == 0 && probe && strncmp(probe, "true", 4) == 0);
   free(probe);

   char *out = NULL;
   if (in_git)
   {
      const char *list_argv[] = {
          "git", "-C", root, "ls-files", "--cached", "--others", "--exclude-standard", NULL};
      out = ci_capture_argv(list_argv, &rc);
   }
   else
   {
      char size_arg[32];
      snprintf(size_arg, sizeof(size_arg), "-%dc", MAX_FILE_SIZE + 1);
      const char *find_argv[] = {"find", root,    "-type",  "f",     "!",      "-name", ".*",
                                 "!",    "-path", "*/.*/*", "-size", size_arg, NULL};
      out = ci_capture_argv(find_argv, &rc);
   }
   if (!out)
      return;

   size_t root_len = strlen(root);
   for (char *line = out, *nl; line && *line; line = nl ? nl + 1 : NULL)
   {
      nl = strchr(line, '\n');
      if (nl)
         *nl = '\0';
      if (!line[0])
         continue;

      char full[MAX_PATH_LEN];
      char relbuf[MAX_PATH_LEN];
      const char *abs_path = line;
      const char *policy_path = line;
      if (in_git)
      {
         snprintf(full, sizeof(full), "%.*s/%s", (int)root_len, root, line);
         abs_path = full;
         policy_path = line;
      }
      else if (strncmp(line, root, root_len) == 0)
      {
         const char *rel = line + root_len;
         if (*rel == '/')
            rel++;
         snprintf(relbuf, sizeof(relbuf), "%s", rel);
         policy_path = relbuf;
      }

      if (ci_path_has_hidden_component(policy_path))
         continue;
      if (ci_path_is_build_excluded(&build_exclusions, policy_path))
         continue;
      if (ci_is_binary_extension(ci_get_extension(abs_path)))
         continue;
      if (ci_file_list_append(list, abs_path) != 0)
         break;
   }
   free(out);
}

/* Read a file into a NUL-terminated buffer. Rejects files that contain
 * embedded NULs in the first 4 KiB — those are almost always binary
 * formats slipping past the extension allowlist (PDFs with .txt
 * extensions, sqlite blobs, etc.) and storing them in file_contents
 * would either truncate or pollute the index. */
char *ci_read_file_content(const char *path, size_t *out_len)
{
   FILE *f = fopen(path, "rb");
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   long len = ftell(f);
   fseek(f, 0, SEEK_SET);
   if (len <= 0 || len > MAX_FILE_SIZE)
   {
      fclose(f);
      return NULL;
   }
   char *buf = malloc((size_t)len + 1);
   if (!buf)
   {
      fclose(f);
      return NULL;
   }
   size_t n = fread(buf, 1, (size_t)len, f);
   buf[n] = '\0';
   fclose(f);

   size_t sniff = n < 4096 ? n : 4096;
   if (memchr(buf, '\0', sniff) != NULL)
   {
      free(buf);
      return NULL;
   }

   if (out_len)
      *out_len = n;
   return buf;
}
