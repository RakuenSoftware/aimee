#include "git_verify_internal.h"

#include <aimee/git/module_api.h>

#include "aimee_home.h"
#include "config.h"
#include "dstr.h"
#include "log.h"
#include "platform_path.h"
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int find_makefile_subdir(const char *project_root, char *subdir_out, size_t subdir_len);

static int makefile_has_target(const char *project_root, const char *target, char *subdir,
                               size_t subdir_len)
{
   if (find_makefile_subdir(project_root, subdir, subdir_len) != 0)
      return 0;

   char path[MAX_PATH_LEN];
   if (subdir[0])
      snprintf(path, sizeof(path), "%s/%s/Makefile", project_root, subdir);
   else
      snprintf(path, sizeof(path), "%s/Makefile", project_root);

   FILE *f = fopen(path, "r");
   if (!f)
      return 0;

   char line[1024];
   size_t tlen = strlen(target);
   int found = 0;
   while (fgets(line, sizeof(line), f))
      if (strncmp(line, target, tlen) == 0 && line[tlen] == ':')
      {
         found = 1;
         break;
      }
   fclose(f);
   return found;
}

static int generated_make_run(const char *run)
{
   return strstr(run, "make -j$(nproc | awk '{print ($1>8)?8:$1}')") ||
          strstr(run, "make -j${AIMEE_VERIFY_MAKE_JOBS:-2}");
}

static int generated_make_step_set(const verify_config_t *cfg)
{
   if (!cfg || cfg->count < 3 || cfg->count > 4)
      return 0;

   int has_lint = 0, has_build = 0, has_test = 0, has_integrity = 0;
   for (int i = 0; i < cfg->count; i++)
   {
      const verify_step_t *s = &cfg->steps[i];
      if (!generated_make_run(s->run))
         return 0;
      if (strcmp(s->name, "lint") == 0)
         has_lint = 1;
      else if (strcmp(s->name, "build") == 0)
         has_build = 1;
      else if (strcmp(s->name, "unit-tests") == 0 || strcmp(s->name, "test") == 0)
         has_test = 1;
      else if (strcmp(s->name, "build-integrity") == 0)
         has_integrity = 1;
      else
         return 0;
   }
   return has_lint && has_build && has_test && (cfg->count == 3 || has_integrity);
}

static int generated_verify_local_step(const verify_config_t *cfg)
{
   return cfg && cfg->count == 1 && strcmp(cfg->steps[0].name, "verify-local") == 0 &&
          strstr(cfg->steps[0].run, "AIMEE_VERIFY_MAKE_JOBS") != NULL &&
          strstr(cfg->steps[0].run, "verify-local") != NULL;
}

static int safe_module_dir(const char *name)
{
   if (!name || !name[0] || strlen(name) > 48)
      return 0;
   for (const unsigned char *p = (const unsigned char *)name; *p; p++)
      if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
            *p == '_' || *p == '-' || *p == '.'))
         return 0;
   return strcmp(name, ".") != 0 && strcmp(name, "..") != 0;
}

static int compare_module_dirs(const void *a, const void *b)
{
   return strcmp((const char *)a, (const char *)b);
}

/* Auto-generated plans are repository discovery, not user policy. Keep them
 * complete when a repository contains top-level Go modules that its Makefile
 * gate does not know about yet. This also repairs already-generated project.yaml
 * files, which are intentionally never rewritten. Explicit/custom plans are
 * left alone by the caller's generated-plan check. */
static void append_go_module_steps(const char *project_root, verify_config_t *cfg)
{
   char modules[MAX_VERIFY_STEPS][MAX_STEP_NAME];
   int module_count = 0;
   char path[MAX_PATH_LEN];
   struct stat st;

   snprintf(path, sizeof(path), "%s/go.mod", project_root);
   if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
      snprintf(modules[module_count++], MAX_STEP_NAME, "%s", ".");

   DIR *dir = opendir(project_root);
   if (dir)
   {
      struct dirent *entry;
      while ((entry = readdir(dir)) != NULL)
      {
         if (!safe_module_dir(entry->d_name))
            continue;
         snprintf(path, sizeof(path), "%s/%s", project_root, entry->d_name);
         if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
            continue;
         snprintf(path, sizeof(path), "%s/%s/go.mod", project_root, entry->d_name);
         if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            continue;
         if (module_count >= MAX_VERIFY_STEPS)
         {
            cfg->incomplete = 1;
            continue;
         }
         snprintf(modules[module_count++], MAX_STEP_NAME, "%s", entry->d_name);
      }
      closedir(dir);
   }

   if (module_count > MAX_VERIFY_STEPS - cfg->count)
      cfg->incomplete = 1;
   qsort(modules, (size_t)module_count, sizeof(modules[0]), compare_module_dirs);
   for (int i = 0; i < module_count && cfg->count < MAX_VERIFY_STEPS; i++)
   {
      verify_step_t *step = &cfg->steps[cfg->count++];
      const char *label = strcmp(modules[i], ".") == 0 ? "root" : modules[i];
      snprintf(step->name, MAX_STEP_NAME, "go-test-%s", label);
      snprintf(step->run, MAX_STEP_CMD,
               "cd %s && go_bin=$(command -v go 2>/dev/null || true); "
               "if [ -z \"$go_bin\" ] && [ -x /usr/local/go/bin/go ]; then "
               "go_bin=/usr/local/go/bin/go; fi; [ -n \"$go_bin\" ] || { "
               "echo 'go test: Go toolchain unavailable'; exit 1; }; "
               "unset AIMEE_WFE_ENGINE AIMEE_WFE_HTTP_SOCKET; \"$go_bin\" test ./...",
               modules[i]);
   }
}

void verify_config_prefer_verify_local(const char *project_root, verify_config_t *cfg)
{
   const char *root = (project_root && project_root[0]) ? project_root : ".";
   char subdir[MAX_PATH_LEN];
   int generated = generated_verify_local_step(cfg);
   if (generated_make_step_set(cfg) &&
       makefile_has_target(root, "verify-local", subdir, sizeof(subdir)))
   {
      int enforce = cfg->enforce;
      memset(cfg->steps, 0, sizeof(cfg->steps));
      cfg->count = 1;
      cfg->enforce = enforce;
      snprintf(cfg->steps[0].name, MAX_STEP_NAME, "%s", "verify-local");
      if (subdir[0])
         snprintf(cfg->steps[0].run, MAX_STEP_CMD,
                  "cd %s && make -j${AIMEE_VERIFY_MAKE_JOBS:-2} "
                  "TEST_RUN_JOBS=${AIMEE_VERIFY_TEST_JOBS:-1} verify-local",
                  subdir);
      else
         snprintf(cfg->steps[0].run, MAX_STEP_CMD,
                  "make -j${AIMEE_VERIFY_MAKE_JOBS:-2} "
                  "TEST_RUN_JOBS=${AIMEE_VERIFY_TEST_JOBS:-1} verify-local");
      generated = 1;
   }
   if (generated)
      append_go_module_steps(root, cfg);
}

/* Derive the project directory name from a project root path (or CWD).
 * Resolves to the canonical main-repo root so that every worktree of a repo
 * shares one verify config keyed by the real repo name. A worktree's own
 * toplevel basename is unsuitable here: session worktrees live at
 * .aimee/worktrees/<hash>/main, so the basename is the literal "main" for
 * every repo, which collides all worktrees onto a single projects/main config.
 * Writes into buf and returns buf, or NULL on failure. */
static const char *project_dirname(const char *project_root, char *buf, size_t len)
{
   char resolved[MAX_PATH_LEN];
   if (resolve_main_repo_root(project_root, resolved, sizeof(resolved)) != 0)
      return NULL;

   size_t rlen = strlen(resolved);
   while (rlen > 1 && resolved[rlen - 1] == '/')
      resolved[--rlen] = '\0';

   const char *base = strrchr(resolved, '/');
   base = base ? base + 1 : resolved;
   snprintf(buf, len, "%s", base);
   return buf;
}

/* Locate the directory containing the project's Makefile. Checks the
 * project root first, then a `src/` subdir. Writes a path relative to
 * the project root into subdir_out (empty string for root). Returns 0
 * on success, -1 if no Makefile is found. */
static int find_makefile_subdir(const char *project_root, char *subdir_out, size_t subdir_len)
{
   char path[MAX_PATH_LEN];
   struct stat st;

   snprintf(path, sizeof(path), "%s/Makefile", project_root);
   if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
   {
      snprintf(subdir_out, subdir_len, "%s", "");
      return 0;
   }

   snprintf(path, sizeof(path), "%s/src/Makefile", project_root);
   if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
   {
      snprintf(subdir_out, subdir_len, "%s", "src");
      return 0;
   }

   return -1;
}

static int make_output_has_target(const char *make_output, const char *target)
{
   if (!make_output || !target || !target[0])
      return 0;

   size_t tlen = strlen(target);
   if (strncmp(make_output, target, tlen) == 0 && make_output[tlen] == ':')
      return 1;

   char needle[128];
   snprintf(needle, sizeof(needle), "\n%s:", target);
   return strstr(make_output, needle) != NULL;
}

static int append_verify_local_step(dstr_t *yaml, const char *make_subdir)
{
   dstr_appendf(yaml, "    - name: verify-local\n");
   if (make_subdir && make_subdir[0])
      dstr_appendf(yaml,
                   "      run: cd %s && make -j${AIMEE_VERIFY_MAKE_JOBS:-$(nproc 2>/dev/null || "
                   "echo 4)} AIMEE_VERIFY_TEST_JOBS=${AIMEE_VERIFY_TEST_JOBS:-2} verify-local\n",
                   make_subdir);
   else
      dstr_appendf(yaml,
                   "      run: make -j${AIMEE_VERIFY_MAKE_JOBS:-$(nproc 2>/dev/null || echo 4)} "
                   "AIMEE_VERIFY_TEST_JOBS=${AIMEE_VERIFY_TEST_JOBS:-2} "
                   "verify-local\n");
   return 1;
}

/* Generate ~/.config/aimee/projects/<name>/project.yaml for the given
 * project by introspecting its Makefile and emitting a verify step for
 * the repo's verify-local target, or each well-known target found when no
 * verify-local target exists. Returns 0 on success, -1 on failure
 * (no Makefile, no recognized targets, or write error).
 *
 * The generated file is never overwritten on subsequent calls — callers
 * must check existence first. */
static int generate_project_yaml(const char *project_root, const char *output_path)
{
   char root[MAX_PATH_LEN];
   if (resolve_verify_root(project_root, root, sizeof(root)) != 0)
      return -1;

   char make_subdir[MAX_PATH_LEN];
   if (find_makefile_subdir(root, make_subdir, sizeof(make_subdir)) != 0)
      return -1;

   /* Run `make -pn` to enumerate targets without executing recipes. */
   char cmd[2 * MAX_PATH_LEN + 64];
   if (make_subdir[0])
      snprintf(cmd, sizeof(cmd), "cd '%s/%s' && make -pn 2>/dev/null", root, make_subdir);
   else
      snprintf(cmd, sizeof(cmd), "cd '%s' && make -pn 2>/dev/null", root);

   int rc;
   char *out = run_cmd(cmd, &rc);
   if (!out)
      return -1;

   /* Prefer a repo-defined `verify-local` target when it exists. It is the
    * project's curated fast local gate and can encode repo-specific choices
    * such as serial test execution or omitting heavier CI-only checks.
    *
    * Without verify-local, fall back to well-known targets. `all` becomes a
    * "build" step so unit-tests can declare `after: build`; `test` is
    * suppressed when `unit-tests` is also present. Prefer `check-linking`
    * over `all` when it exists because it links every shippable binary. */
   static const char *KNOWN[] = {"lint", "all", "unit-tests", "test", "build-integrity", NULL};

   /* Auto-generated config gates pushes/PRs only when the global verify master
    * switch is on; with verify disabled (default) it is generated non-enforcing
    * so explicit `aimee git verify` runs still work without imposing a gate.
    * Users opt a project in by editing this to enforce: true. */
   const char *enforce_default = verify_enabled_global() ? "true" : "false";

   dstr_t yaml;
   dstr_init(&yaml);
   dstr_append_str(&yaml, "# Auto-generated by aimee on first verify. Edit freely —\n"
                          "# aimee will not regenerate this file unless it is removed.\n"
                          "verify:\n");
   dstr_appendf(&yaml, "  enforce: %s\n", enforce_default);
   dstr_append_str(&yaml, "  steps:\n");

   int emitted = 0;
   int has_build = 0;
   int has_unit_tests = 0;
   if (make_output_has_target(out, "verify-local"))
   {
      emitted += append_verify_local_step(&yaml, make_subdir);
   }
   else
   {
      for (int i = 0; KNOWN[i]; i++)
      {
         const char *target = KNOWN[i];
         if (strcmp(target, "all") == 0 && make_output_has_target(out, "check-linking"))
            target = "check-linking";

         if (strcmp(target, "test") == 0 && has_unit_tests)
            continue;

         if (!make_output_has_target(out, target))
            continue;

         const char *step_name =
             (strcmp(target, "all") == 0 || strcmp(target, "check-linking") == 0) ? "build"
                                                                                  : target;
         dstr_appendf(&yaml, "    - name: %s\n", step_name);
         const int is_test_target =
             (strcmp(target, "unit-tests") == 0 || strcmp(target, "test") == 0);
         const char *test_jobs =
             is_test_target ? " TEST_RUN_JOBS=${AIMEE_VERIFY_TEST_JOBS:-2}" : "";
         if (make_subdir[0])
            dstr_appendf(&yaml,
                         "      run: cd %s && make "
                         "-j${AIMEE_VERIFY_MAKE_JOBS:-$(nproc 2>/dev/null || echo 4)}%s %s\n",
                         make_subdir, test_jobs, target);
         else
            dstr_appendf(&yaml,
                         "      run: make -j${AIMEE_VERIFY_MAKE_JOBS:-$(nproc 2>/dev/null || "
                         "echo 4)}%s %s\n",
                         test_jobs, target);

         /* unit-tests depends on the build step completing first — both hit
          * the same Makefile and race on object files if run in parallel.
          * build-integrity also runs isolated make builds internally, so keep it
          * behind unit-tests when they exist; otherwise it can race with the
          * verify unit-test wave on generated build artifacts. */
         if ((strcmp(target, "unit-tests") == 0 || strcmp(target, "test") == 0) && has_build)
            dstr_appendf(&yaml, "      after: build\n");
         else if (strcmp(target, "build-integrity") == 0)
         {
            if (has_unit_tests)
               dstr_appendf(&yaml, "      after: unit-tests\n");
            else if (has_build)
               dstr_appendf(&yaml, "      after: build\n");
         }

         if (strcmp(step_name, "build") == 0)
            has_build = 1;
         if (strcmp(target, "unit-tests") == 0 || strcmp(target, "test") == 0)
            has_unit_tests = 1;
         emitted++;
      }
   }
   free(out);

   if (emitted == 0)
   {
      dstr_free(&yaml);
      return -1;
   }

   /* Create parent directory tree. */
   char dir[MAX_PATH_LEN];
   snprintf(dir, sizeof(dir), "%s", output_path);
   char *slash = strrchr(dir, '/');
   if (slash)
   {
      *slash = '\0';
      platform_mkdir_p(dir, 0755);
   }

   FILE *f = fopen(output_path, "w");
   if (!f)
   {
      dstr_free(&yaml);
      return -1;
   }
   fputs(dstr_cstr(&yaml), f);
   fclose(f);
   dstr_free(&yaml);
   return 0;
}

/* Build the absolute path of the global project.yaml for the given
 * project. Returns 0 on success, -1 if HOME or project name cannot be
 * resolved. Worktrees resolve to the same path as the main checkout. */
int project_yaml_path(const char *project_root, char *out, size_t out_len)
{
   const char *base = aimee_home();
   if (!base)
      return -1;

   char dirname[256];
   if (!project_dirname(project_root, dirname, sizeof(dirname)))
      return -1;

   snprintf(out, out_len, "%s/projects/%s/project.yaml", base, dirname);
   return 0;
}

/* Say WHY there is no verify config, on the error path only.
 *
 * generate_project_yaml collapses five distinct causes into a single -1: no
 * resolvable root, no Makefile, make not runnable, no recognised targets, and a
 * config that could not be written. The message shown to operators asserted two
 * of them ("no Makefile found, or no recognized targets") and named neither the
 * root it searched nor which of the two it actually hit.
 *
 * That message is wrong far more often than it looks. Measured in this repo,
 * which HAS src/Makefile and a verify-local target that find_makefile_subdir
 * handles explicitly: `aimee git verify` reports "no Makefile found" from both
 * the repository root and src/. The Makefile was never the problem. verify_root
 * comes from the server's thread-local cwd via the session's worktree mapping,
 * so when that mapping does not cover the caller's checkout, verify resolves a
 * DIFFERENT directory and truthfully finds no Makefile in it. An operator
 * reading "no Makefile found" goes looking at a Makefile that is sitting right
 * there, which is the one place the answer is not.
 *
 * So name the path. A wrong root is obvious the moment it is printed, and
 * unguessable until then. Re-deriving the cause here rather than threading an
 * out-param through verify_load_config keeps the cost on the failure path,
 * where a few stat() calls are free and a diagnosis is the entire point. */
void verify_config_unavailable_reason(const char *verify_root, char *out, size_t out_len)
{
   if (!verify_root || !verify_root[0])
   {
      snprintf(out, out_len,
               "no repository root could be resolved for this session, so there was nowhere "
               "to look for a Makefile.");
      return;
   }

   char subdir[MAX_PATH_LEN];
   if (find_makefile_subdir(verify_root, subdir, sizeof(subdir)) != 0)
   {
      snprintf(out, out_len,
               "no Makefile at %s/Makefile or %s/src/Makefile. If that is not the repository "
               "you meant, verify resolved it from this session's worktree mapping rather "
               "than your shell's directory -- pass path=<repo> to target it explicitly.",
               verify_root, verify_root);
      return;
   }

   snprintf(out, out_len,
            "%s%s%s/Makefile exists but declares no target aimee recognises (verify-local, "
            "lint, all, check-linking, unit-tests, test, build-integrity), or `make -pn` "
            "could not be run there.",
            verify_root, subdir[0] ? "/" : "", subdir);
}

/* Open the project.yaml for the given project. Looks only at
 * ~/.config/aimee/projects/<name>/project.yaml. If the file does not
 * exist, attempts to auto-generate it from the project's Makefile and
 * retries the open. Returns NULL if neither resolution nor generation
 * succeeds. */
static FILE *open_project_yaml(const char *project_root)
{
   char path[MAX_PATH_LEN];
   if (project_yaml_path(project_root, path, sizeof(path)) != 0)
      return NULL;

   FILE *f = fopen(path, "r");
   if (f)
      return f;

   if (generate_project_yaml(project_root, path) != 0)
      return NULL;

   return fopen(path, "r");
}

static void verify_normalize_step_order(verify_config_t *cfg)
{
   const char *test_step = NULL;
   if (!cfg)
      return;
   for (int i = 0; i < cfg->count && !test_step; i++)
      if (strcmp(cfg->steps[i].name, "unit-tests") == 0 || strcmp(cfg->steps[i].name, "test") == 0)
         test_step = cfg->steps[i].name;
   if (!test_step)
      return;
   for (int i = 0; i < cfg->count; i++)
      if (strcmp(cfg->steps[i].name, "build-integrity") == 0 &&
          strcmp(cfg->steps[i].after, "build") == 0)
         snprintf(cfg->steps[i].after, MAX_STEP_NAME, "%s", test_step);
}

static aimee_git_verify_config_parse_provider_fn g_verify_config_parse_provider = NULL;

void aimee_git_verify_config_parse_register_provider(aimee_git_verify_config_parse_provider_fn fn)
{
   g_verify_config_parse_provider = fn;
}

static int verify_load_config_via_provider(FILE *f, verify_config_t *cfg, int *configured_out)
{
   if (!g_verify_config_parse_provider || !f || !cfg || !configured_out)
      return -1;
   if (fseek(f, 0, SEEK_END) != 0)
      return -1;
   long sz = ftell(f);
   if (sz < 0 || sz > 256 * 1024 || fseek(f, 0, SEEK_SET) != 0)
      return -1;
   char *buf = malloc((size_t)sz + 1);
   if (!buf)
      return -1;
   size_t nread = fread(buf, 1, (size_t)sz, f);
   if (ferror(f))
   {
      free(buf);
      return -1;
   }
   buf[nread] = '\0';

   cJSON *req = cJSON_CreateObject();
   if (!req)
   {
      free(buf);
      return -1;
   }
   cJSON_AddNumberToObject(req, "version", 1);
   cJSON_AddStringToObject(req, "yaml", buf);
   free(buf);
   char *req_str = cJSON_PrintUnformatted(req);
   cJSON_Delete(req);
   if (!req_str)
      return -1;

   char *resp_str = NULL;
   int rc = g_verify_config_parse_provider(req_str, &resp_str);
   free(req_str);
   if (rc != 0 || !resp_str)
   {
      free(resp_str);
      return -1;
   }
   cJSON *resp = cJSON_Parse(resp_str);
   free(resp_str);
   if (!cJSON_IsObject(resp))
   {
      cJSON_Delete(resp);
      return -1;
   }

   const cJSON *j_cfg = cJSON_GetObjectItemCaseSensitive(resp, "configured");
   const cJSON *j_enf = cJSON_GetObjectItemCaseSensitive(resp, "enforce");
   const cJSON *j_inc = cJSON_GetObjectItemCaseSensitive(resp, "incremental");
   const cJSON *j_globs = cJSON_GetObjectItemCaseSensitive(resp, "always_run_globs");
   const cJSON *j_incomp = cJSON_GetObjectItemCaseSensitive(resp, "incomplete");
   const cJSON *j_steps = cJSON_GetObjectItemCaseSensitive(resp, "steps");
   const cJSON *j_env = cJSON_GetObjectItemCaseSensitive(resp, "env_checks");
   if (!cJSON_IsBool(j_cfg))
   {
      cJSON_Delete(resp);
      return -1;
   }

   memset(cfg, 0, sizeof(*cfg));
   cfg->enforce = cJSON_IsTrue(j_enf) ? 1 : 0;
   cfg->incremental = cJSON_IsTrue(j_inc) ? 1 : 0;
   cfg->incomplete = cJSON_IsTrue(j_incomp) ? 1 : 0;
   if (cJSON_IsString(j_globs) && j_globs->valuestring)
      snprintf(cfg->always_run_globs, sizeof(cfg->always_run_globs), "%s", j_globs->valuestring);

   if (cJSON_IsArray(j_steps))
   {
      const cJSON *it = NULL;
      cJSON_ArrayForEach(it, j_steps)
      {
         if (cfg->count >= MAX_VERIFY_STEPS || !cJSON_IsObject(it))
            break;
         verify_step_t *st = &cfg->steps[cfg->count];
         const cJSON *jn = cJSON_GetObjectItemCaseSensitive(it, "name");
         const cJSON *jr = cJSON_GetObjectItemCaseSensitive(it, "run");
         const cJSON *ja = cJSON_GetObjectItemCaseSensitive(it, "after");
         const cJSON *jp = cJSON_GetObjectItemCaseSensitive(it, "paths");
         const cJSON *js = cJSON_GetObjectItemCaseSensitive(it, "scope_changed");
         const cJSON *jt = cJSON_GetObjectItemCaseSensitive(it, "tier");
         if (cJSON_IsString(jn) && jn->valuestring)
            snprintf(st->name, MAX_STEP_NAME, "%s", jn->valuestring);
         if (cJSON_IsString(jr) && jr->valuestring)
            snprintf(st->run, MAX_STEP_CMD, "%s", jr->valuestring);
         if (cJSON_IsString(ja) && ja->valuestring)
            snprintf(st->after, MAX_STEP_NAME, "%s", ja->valuestring);
         if (cJSON_IsString(jp) && jp->valuestring)
            snprintf(st->paths, sizeof(st->paths), "%s", jp->valuestring);
         st->scope_changed = cJSON_IsTrue(js) ? 1 : 0;
         if (cJSON_IsString(jt) && jt->valuestring)
            snprintf(st->tier, MAX_STEP_NAME, "%s", jt->valuestring);
         cfg->count++;
      }
   }
   if (cJSON_IsArray(j_env))
   {
      const cJSON *it = NULL;
      cJSON_ArrayForEach(it, j_env)
      {
         if (cfg->env_count >= MAX_ENV_CHECKS)
            break;
         if (cJSON_IsString(it) && it->valuestring)
         {
            snprintf(cfg->env_checks[cfg->env_count], MAX_STEP_NAME, "%s", it->valuestring);
            cfg->env_count++;
         }
      }
   }

   *configured_out = cJSON_IsTrue(j_cfg) ? 1 : 0;
   cJSON_Delete(resp);
   return 0;
}

int verify_load_config(const char *project_root, verify_config_t *cfg)
{
   memset(cfg, 0, sizeof(*cfg));

   FILE *f = open_project_yaml(project_root);
   if (!f)
      return -1;

   int configured = 0;
   if (verify_load_config_via_provider(f, cfg, &configured) == 0)
   {
      fclose(f);
      verify_config_prefer_verify_local(project_root, cfg);
      return configured ? 0 : -1;
   }
   rewind(f);

   int in_verify = 0;
   int in_steps = 0; /* inside the nested steps: sub-key */
   int in_env = 0;
   int pending_name = 0; /* saw a - name: line, expecting run: next */
   char line[1024];

   while (fgets(line, sizeof(line), f))
   {
      /* Strip trailing newline/cr */
      size_t len = strlen(line);
      if (len == sizeof(line) - 1 && line[len - 1] != '\n')
         cfg->incomplete = 1;
      while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
         line[--len] = '\0';

      /* Blank line or comment */
      if (len == 0 || line[0] == '#')
         continue;

      /* Non-indented line: entering or leaving top-level sections */
      if (line[0] != ' ' && line[0] != '\t')
      {
         if (strncmp(line, "verify:", 7) == 0)
         {
            in_verify = 1;
            in_steps = 0;
            in_env = 0;
            continue;
         }
         else if (strncmp(line, "env_check:", 10) == 0)
         {
            in_env = 1;
            in_verify = 0;
            in_steps = 0;
            continue;
         }
         else
         {
            in_verify = 0;
            in_steps = 0;
            in_env = 0;
            continue;
         }
      }

      char *trimmed = line;
      while (*trimmed == ' ' || *trimmed == '\t')
         trimmed++;

      if (in_verify)
      {
         if (strncmp(trimmed, "enforce:", 8) == 0)
         {
            char *val = trimmed + 8;
            while (*val == ' ')
               val++;
            cfg->enforce = (strncmp(val, "true", 4) == 0) ? 1 : 0;
         }
         else if (strncmp(trimmed, "incremental:", 12) == 0)
         {
            char *val = trimmed + 12;
            while (*val == ' ')
               val++;
            cfg->incremental = (strncmp(val, "true", 4) == 0) ? 1 : 0;
         }
         else if (strncmp(trimmed, "always_run_globs:", 17) == 0)
         {
            char *val = trimmed + 17;
            while (*val == ' ')
               val++;
            snprintf(cfg->always_run_globs, sizeof(cfg->always_run_globs), "%s", val);
         }
         else if (strncmp(trimmed, "steps:", 6) == 0)
         {
            in_steps = 1;
         }
         else if (in_steps)
         {
            if (strncmp(trimmed, "- name:", 7) == 0)
            {
               if (pending_name)
                  cfg->incomplete = 1;
               if (cfg->count >= MAX_VERIFY_STEPS)
               {
                  cfg->incomplete = 1;
                  break;
               }
               char *val = trimmed + 7;
               while (*val == ' ')
                  val++;
               if (strlen(val) >= MAX_STEP_NAME || val[0] == '\'' || val[0] == '"' ||
                   val[0] == '|' || val[0] == '>')
                  cfg->incomplete = 1;
               snprintf(cfg->steps[cfg->count].name, MAX_STEP_NAME, "%s", val);
               pending_name = 1;
            }
            else if (strncmp(trimmed, "run:", 4) == 0 && pending_name)
            {
               char *val = trimmed + 4;
               while (*val == ' ')
                  val++;
               if (strlen(val) >= MAX_STEP_CMD || val[0] == '\'' || val[0] == '"' ||
                   val[0] == '|' || val[0] == '>')
                  cfg->incomplete = 1;
               snprintf(cfg->steps[cfg->count].run, MAX_STEP_CMD, "%s", val);
               cfg->count++;
               pending_name = 0;
            }
            else if (strncmp(trimmed, "after:", 6) == 0 && cfg->count > 0)
            {
               char *val = trimmed + 6;
               while (*val == ' ')
                  val++;
               if (strlen(val) >= MAX_STEP_NAME)
                  cfg->incomplete = 1;
               snprintf(cfg->steps[cfg->count - 1].after, MAX_STEP_NAME, "%s", val);
            }
            else if (strncmp(trimmed, "paths:", 6) == 0 && cfg->count > 0)
            {
               char *val = trimmed + 6;
               while (*val == ' ')
                  val++;
               if (strlen(val) >= sizeof(cfg->steps[0].paths))
                  cfg->incomplete = 1;
               snprintf(cfg->steps[cfg->count - 1].paths, sizeof(cfg->steps[0].paths), "%s", val);
            }
            else if (strncmp(trimmed, "scope:", 6) == 0 && cfg->count > 0)
            {
               char *val = trimmed + 6;
               while (*val == ' ')
                  val++;
               cfg->steps[cfg->count - 1].scope_changed = (strncmp(val, "changed", 7) == 0) ? 1 : 0;
            }
            else if (strncmp(trimmed, "tier:", 5) == 0 && cfg->count > 0)
            {
               char *val = trimmed + 5;
               while (*val == ' ')
                  val++;
               if (strlen(val) >= MAX_STEP_NAME)
                  cfg->incomplete = 1;
               snprintf(cfg->steps[cfg->count - 1].tier, MAX_STEP_NAME, "%s", val);
            }
            else if (trimmed[0] && trimmed[0] != '#')
               cfg->incomplete = 1;
         }
      }
      else if (in_env)
      {
         /* Inside env_check section: look for "  - tool" */
         if (strncmp(trimmed, "- ", 2) == 0)
         {
            if (cfg->env_count < MAX_ENV_CHECKS)
            {
               char *val = trimmed + 2;
               while (*val == ' ')
                  val++;
               if (strlen(val) >= MAX_STEP_NAME)
                  cfg->incomplete = 1;
               snprintf(cfg->env_checks[cfg->env_count], MAX_STEP_NAME, "%s", val);
               cfg->env_count++;
            }
            else
               cfg->incomplete = 1;
         }
      }
   }

   if (pending_name || ferror(f))
      cfg->incomplete = 1;
   fclose(f);
   verify_normalize_step_order(cfg);
   verify_config_prefer_verify_local(project_root, cfg);
   /* Return 0 (success) if either enforce is set, steps are defined, or env checks exist.
    * This allows a verify: section with only enforce: true and no steps to still be
    * detected as a configured verify section. */
   return (cfg->enforce || cfg->count > 0 || cfg->env_count > 0) ? 0 : -1;
}
