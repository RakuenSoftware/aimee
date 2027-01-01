/* test_code_collect.c: integration tests for the code collector's source
 * selection. Code indexing must read the git DEFAULT branch (canonical code),
 * not the user's working tree / feature-branch WIP. Each test materializes a
 * throwaway git repo under TMPDIR via the real `git` binary (already a build
 * prerequisite) and drives code_collect_files_cb() against it. */
#include "code_collect.h"
#include "code_lang_table.h"

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- collected-file recorder ---- */
#define MAX_FILES 64
static char g_paths[MAX_FILES][512];
static char g_content[MAX_FILES][512];
static int g_n;

static void reset(void)
{
   g_n = 0;
}
static int rec_cb(const char *rel, const char *content, void *ctx)
{
   (void)ctx;
   if (g_n < MAX_FILES)
   {
      snprintf(g_paths[g_n], sizeof(g_paths[g_n]), "%s", rel);
      snprintf(g_content[g_n], sizeof(g_content[g_n]), "%s", content);
      g_n++;
   }
   return 0;
}
static const char *content_of(const char *rel)
{
   for (int i = 0; i < g_n; i++)
      if (strcmp(g_paths[i], rel) == 0)
         return g_content[i];
   return NULL;
}
static int has(const char *rel)
{
   return content_of(rel) != NULL;
}

/* ---- temp-repo scaffolding ---- */
static char g_root[1024];

static void sh(const char *fmt, ...)
{
   char cmd[4096];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(cmd, sizeof(cmd), fmt, ap);
   va_end(ap);
   int rc = system(cmd);
   assert(rc == 0);
}

static void write_file(const char *rel, const char *content)
{
   char path[2048];
   snprintf(path, sizeof(path), "%s/%s", g_root, rel);
   /* ensure parent dir */
   char dir[2048];
   snprintf(dir, sizeof(dir), "%s", path);
   char *slash = strrchr(dir, '/');
   if (slash)
   {
      *slash = '\0';
      sh("mkdir -p '%s'", dir);
   }
   FILE *fp = fopen(path, "wb");
   assert(fp);
   fputs(content, fp);
   fclose(fp);
}

/* Read a whole file into a malloc'd NUL-terminated buffer (caller frees), or NULL. */
static char *read_file(const char *path)
{
   FILE *fp = fopen(path, "rb");
   if (!fp)
      return NULL;
   fseek(fp, 0, SEEK_END);
   long n = ftell(fp);
   fseek(fp, 0, SEEK_SET);
   if (n < 0)
   {
      fclose(fp);
      return NULL;
   }
   char *buf = malloc((size_t)n + 1);
   if (buf)
   {
      size_t got = fread(buf, 1, (size_t)n, fp);
      buf[got] = '\0';
   }
   fclose(fp);
   return buf;
}

static void make_root(const char *name)
{
   const char *tmp = getenv("TMPDIR");
   if (!tmp || !tmp[0])
      tmp = "/tmp";
   snprintf(g_root, sizeof(g_root), "%s/aimee-cct-%s-%d", tmp, name, (int)getpid());
   sh("rm -rf '%s' && mkdir -p '%s'", g_root, g_root);
}

static void git(const char *args)
{
   sh("git -C '%s' %s >/dev/null 2>&1", g_root, args);
}

/* The default branch is canonical: WIP on a feature branch + uncommitted edits
 * must never leak into the indexed view. */
static void test_default_branch_is_canonical(void)
{
   make_root("canon");
   git("init -q -b main");
   git("config user.email t@t");
   git("config user.name t");
   write_file("src/main.c", "int canonical(void){return 0;}");
   write_file("README.md", "# canonical readme");
   write_file("src/vendor/lib.c", "vendored, tracked, must be skipped");
   git("add -A");
   git("commit -qm init");
   /* diverge: feature branch + uncommitted working-tree garbage */
   git("checkout -q -b feature");
   write_file("src/main.c", "GARBAGE WIP MUST NOT INDEX");
   write_file("src/untracked.c", "uncommitted untracked");

   reset();
   int n = code_collect_files_cb(g_root, rec_cb, NULL);

   assert(n == 2); /* src/main.c + README.md; vendor/ skipped, untracked absent */
   assert(has("src/main.c") && has("README.md"));
   assert(strcmp(content_of("src/main.c"), "int canonical(void){return 0;}") == 0);
   assert(!has("src/vendor/lib.c")); /* vendor path component filtered */
   assert(!has("src/untracked.c"));  /* working-tree-only file not on the branch */
   printf("  test_default_branch_is_canonical: ok\n");
}

/* The working tree never reaches this index, even under the retired
 * AIMEE_CODE_INDEX_SOURCE=worktree opt-in: memory holds the default branch, and
 * work in progress is the local index's. */
static void test_worktree_never_indexed(void)
{
   make_root("wt");
   git("init -q -b main");
   git("config user.email t@t");
   git("config user.name t");
   write_file("src/main.c", "int canonical(void){return 0;}");
   git("add -A");
   git("commit -qm init");
   git("checkout -q -b feature");
   write_file("src/main.c", "WIP EDIT");
   write_file("src/untracked.c", "untracked wip");

   setenv("AIMEE_CODE_INDEX_SOURCE", "worktree", 1);
   reset();
   int n = code_collect_files_cb(g_root, rec_cb, NULL);
   unsetenv("AIMEE_CODE_INDEX_SOURCE");

   assert(n == 1);
   assert(strcmp(content_of("src/main.c"), "int canonical(void){return 0;}") == 0);
   assert(!has("src/untracked.c"));
   printf("  test_worktree_never_indexed: ok\n");
}

/* origin/HEAD is resolved (and repaired if unset) so a clone indexes the remote
 * default even while checked out on a local feature branch. */
static void test_clone_resolves_origin_head(void)
{
   const char *tmp = getenv("TMPDIR");
   if (!tmp || !tmp[0])
      tmp = "/tmp";
   char up[1024];
   snprintf(up, sizeof(up), "%s/aimee-cct-up-%d", tmp, (int)getpid());
   sh("rm -rf '%s'", up);
   sh("git init -q -b master '%s'", up);
   sh("git -C '%s' config user.email t@t && git -C '%s' config user.name t", up, up);
   sh("printf 'canonical on master' > '%s/app.py'", up);
   sh("git -C '%s' add -A && git -C '%s' commit -qm init >/dev/null 2>&1", up, up);

   make_root("clone");
   sh("git clone -q '%s' '%s'", up, g_root);
   git("checkout -q -b mybranch");
   write_file("app.py", "WIP");
   git("symbolic-ref -d refs/remotes/origin/HEAD"); /* force the repair path */

   reset();
   int n = code_collect_files_cb(g_root, rec_cb, NULL);
   sh("rm -rf '%s'", up);

   assert(n == 1);
   assert(strcmp(content_of("app.py"), "canonical on master") == 0); /* not "WIP" */
   printf("  test_clone_resolves_origin_head: ok\n");
}

/* A git repo with no resolvable default branch (a fresh init before its first
 * commit) is not indexed, and the collector says why on stderr: memory holds
 * default branches only. */
static void test_no_default_branch_not_indexed(void)
{
   make_root("nobranch");
   git("init -q -b main");
   write_file("x.c", "int x;"); /* never committed: no main/master ref exists */

   reset();
   int n = code_collect_files_cb(g_root, rec_cb, NULL);
   assert(n == 0 && g_n == 0);
   printf("  test_no_default_branch_not_indexed: ok\n");
}

/* A non-git directory falls back to the working-tree walk unconditionally. */
static void test_non_git_uses_worktree(void)
{
   make_root("nongit");
   write_file("a.py", "plain = 1");

   reset();
   int n = code_collect_files_cb(g_root, rec_cb, NULL);
   assert(n == 1 && has("a.py"));
   printf("  test_non_git_uses_worktree: ok\n");
}

/* R2: build manifests (CMakeLists.txt, *.cmake, .gitmodules, meson.build) are
 * collected so the build-declared-edge pass can read their content; a non-manifest
 * .txt is NOT collected. */
static void test_build_manifests_collected(void)
{
   make_root("buildman");
   write_file("CMakeLists.txt", "FetchContent_Declare(dep GIT_REPOSITORY x)");
   write_file("cmake/deps.cmake", "find_package(foo)");
   write_file(".gitmodules", "[submodule \"x\"]");
   write_file("meson.build", "project('p')");
   write_file("src/a.cpp", "int a(){return 0;}");
   write_file("README.txt", "not a manifest");
   /* a CMakeLists.txt under a build-output dir must NOT be collected (the walk skips
    * build/ at directory recursion, so FetchContent'd _deps manifests never enter). */
   write_file("build/_deps/dep-src/CMakeLists.txt", "FetchContent_Declare(other GIT_REPOSITORY y)");

   reset();
   code_collect_files_cb(g_root, rec_cb, NULL);
   assert(has("CMakeLists.txt"));
   assert(has("cmake/deps.cmake"));
   assert(has(".gitmodules"));
   assert(has("meson.build"));
   assert(has("src/a.cpp"));
   assert(!has("README.txt"));                         /* plain .txt is not a build manifest */
   assert(!has("build/_deps/dep-src/CMakeLists.txt")); /* build-output subtree skipped */
   printf("  test_build_manifests_collected: ok\n");
}

/* R2: build manifests are collected via the GIT-TRACKED path too (the second
 * collection site), and a build/ manifest stays excluded there as well. */
static void test_build_manifests_collected_git(void)
{
   make_root("buildman_git");
   git("init -q -b main");
   git("config user.email t@t");
   git("config user.name t");
   write_file("CMakeLists.txt", "FetchContent_Declare(dep GIT_REPOSITORY x)");
   write_file("src/a.cpp", "int a(){return 0;}");
   /* recall §2.2 regression: a repo-root .gitmodules is a wanted manifest whose
    * filename starts with '.'. The git-tracked path must collect it (the worktree
    * path already does) — code_path_skipped must not dir-skip the FINAL component. */
   write_file(".gitmodules", "[submodule \"x\"]\n\turl = https://h/o/dep.git\n");
   write_file("build/CMakeLists.txt", "generated");
   /* a checked-in vendor/ tree is still dir-skipped on the git path. */
   write_file("vendor/dep/CMakeLists.txt", "FetchContent_Declare(y GIT_REPOSITORY z)");
   /* a leading-dot NON-final directory component is still dir-skipped: only the
    * trailing filename is exempt from code_dir_skip, not interior hidden dirs. */
   write_file(".config/dep.cmake", "find_package(q)");
   git("add -A -f"); /* -f: build/ may be gitignored in some setups; force-track for the test */
   git("commit -qm c");

   reset();
   code_collect_files_cb(g_root, rec_cb, NULL);
   assert(has("CMakeLists.txt"));
   assert(has("src/a.cpp"));
   assert(has(".gitmodules"));                /* dotfile manifest collected on the git path */
   assert(!has("build/CMakeLists.txt"));      /* build-output dir excluded on the git path too */
   assert(!has("vendor/dep/CMakeLists.txt")); /* vendor dir still dir-skipped */
   assert(!has(".config/dep.cmake")); /* interior hidden dir still dir-skipped (non-final) */
   printf("  test_build_manifests_collected_git: ok\n");
}

/* §6 live: the default-branch tree SHA tracks commits, and the pure change-gate
 * decides when a re-index is warranted. */
static void test_hidden_files_excluded(void)
{
   make_root("hidden-files");
   write_file("source.c", "int visible(void){return 0;}");
   write_file(".mcp.json", "{\"token\":\"fixture\"}");
   write_file("nested/.env.production.json", "{\"secret\":true}");
   write_file(".golangci.yml", "version: 2");
   write_file(".gitmodules", "[submodule \"x\"]");
   write_file("nested/.gitmodules", "[submodule \"y\"]");
   for (int tracked = 0; tracked < 2; ++tracked)
   {
      if (tracked)
      {
         git("init -q -b main");
         git("config user.email t@t");
         git("config user.name t");
         git("add -A");
         git("commit -qm fixture");
      }
      reset();
      code_collect_files_cb(g_root, rec_cb, NULL);
      assert(has("source.c"));
      assert(has(".gitmodules"));
      assert(has("nested/.gitmodules"));
      assert(!has(".mcp.json"));
      assert(!has("nested/.env.production.json"));
      assert(!has(".golangci.yml"));
   }
   printf("  test_hidden_files_excluded: ok\n");
}

static void test_default_branch_sha_tracks_commits(void)
{
   make_root("sha");
   git("init -q -b main");
   git("config user.email t@t");
   git("config user.name t");
   write_file("src/a.c", "int a(void){return 1;}");
   git("add -A");
   git("commit -qm c1");

   char sha1[128] = "", sha1b[128] = "";
   assert(git_resolve_default_sha(g_root, sha1, sizeof(sha1)) == 0 && sha1[0]);
   assert(git_resolve_default_sha(g_root, sha1b, sizeof(sha1b)) == 0);
   assert(strcmp(sha1, sha1b) == 0); /* stable when nothing moved */

   write_file("src/b.c", "int b(void){return 2;}");
   git("add -A");
   git("commit -qm c2");
   char sha2[128] = "";
   assert(git_resolve_default_sha(g_root, sha2, sizeof(sha2)) == 0);
   assert(strcmp(sha1, sha2) != 0); /* a commit moves the tree SHA */

   assert(code_default_branch_changed(sha1, sha2) == 1); /* moved -> reindex */
   assert(code_default_branch_changed(sha1, sha1) == 0); /* unchanged -> skip */
   assert(code_default_branch_changed("", sha1) == 1);   /* never indexed -> reindex */
   assert(code_default_branch_changed(sha1, "") == 0);   /* unresolved -> don't thrash */
   printf("  test_default_branch_sha_tracks_commits: ok\n");
}

/* Regression: a default branch whose NAME contains a single quote must resolve
 * correctly (and never break out of the shell) — the ref is shquoted, not hand-
 * wrapped. Set up via a clone so origin/HEAD points at the quote-named branch. */
static void test_default_branch_sha_quote_in_ref(void)
{
   make_root("qsha");
   char up[1200];
   snprintf(up, sizeof(up), "%s-rem", g_root);
   sh("rm -rf '%s' '%s'", up, g_root); /* clone needs a non-existent / empty target */
   sh("git init -q -b \"wip'x\" '%s'", up);
   sh("git -C '%s' config user.email t@t && git -C '%s' config user.name t", up, up);
   sh("printf 'int q(void){return 0;}' > '%s/q.c'", up);
   sh("git -C '%s' add -A && git -C '%s' commit -qm c", up, up);
   sh("git clone -q '%s' '%s'", up, g_root);

   char sha[128] = "";
   int rc = git_resolve_default_sha(g_root, sha, sizeof(sha));
   assert(rc == 0 && strlen(sha) >= 7); /* resolved despite the quote in the ref name */
   sh("rm -rf '%s'", up);
   printf("  test_default_branch_sha_quote_in_ref: ok\n");
}

/* §6 live: the post-merge hook installs, is executable, carries the marker + the
 * backgrounded scan command for this project, is idempotent, and won't clobber a
 * foreign hook. */
static void test_install_branch_hook(void)
{
   make_root("hook");
   git("init -q -b main");
   char hook[2048];
   snprintf(hook, sizeof(hook), "%s/.git/hooks/post-merge", g_root);

   int rc = code_index_install_branch_hook(g_root, "proj-alpha");
   assert(rc == 0);
   struct stat st;
   assert(stat(hook, &st) == 0);
   assert(st.st_mode & S_IXUSR); /* executable */

   char *body = read_file(hook);
   assert(body);
   assert(strstr(body, "installed by aimee"));
   assert(strstr(body, "aimee index scan 'proj-alpha'"));
   assert(strstr(body, "&")); /* backgrounded */
   free(body);

   /* post-checkout is installed too, gated so only a branch switch ($3 == 1) reindexes. */
   char co[2048];
   snprintf(co, sizeof(co), "%s/.git/hooks/post-checkout", g_root);
   struct stat cst;
   assert(stat(co, &cst) == 0);
   assert(cst.st_mode & S_IXUSR);
   char *cbody = read_file(co);
   assert(cbody);
   assert(strstr(cbody, "installed by aimee"));
   assert(strstr(cbody, "aimee index scan 'proj-alpha'"));
   assert(strstr(cbody, "\"$3\" = \"1\"")); /* branch-switch gate */
   free(cbody);

   /* idempotent: re-installing our own hooks succeeds. */
   assert(code_index_install_branch_hook(g_root, "proj-alpha") == 0);

   /* a foreign hook is not clobbered (-2). */
   FILE *f = fopen(hook, "w");
   assert(f);
   fputs("#!/bin/sh\necho not aimee\n", f);
   fclose(f);
   assert(code_index_install_branch_hook(g_root, "proj-alpha") == -2);
   char *foreign = read_file(hook);
   assert(foreign && strstr(foreign, "not aimee") && !strstr(foreign, "installed by aimee"));
   free(foreign);

   /* a non-git dir fails cleanly. */
   make_root("hook-nogit");
   assert(code_index_install_branch_hook(g_root, "p") == -1);
   printf("  test_install_branch_hook: ok\n");
}

/* A non-git dir has no default branch SHA; `out` is cleared and -1 returned. */
static void test_default_branch_sha_non_git(void)
{
   make_root("nogit-sha");
   write_file("a.c", "x");
   char sha[128] = "preset";
   assert(git_resolve_default_sha(g_root, sha, sizeof(sha)) == -1);
   assert(sha[0] == '\0');
   printf("  test_default_branch_sha_non_git: ok\n");
}

/* C++ public headers (.hpp/.hh/.hxx) are collected — they are the dominant C++
 * public-API extension; dropping them left a library's include/ tree (its class/
 * method symbols + the includes that form cross-repo routes) unindexed. */
static void test_cpp_headers_collected(void)
{
   make_root("cpphdr");
   write_file("include/lib/api.hpp", "namespace lib { class Api { void run(); }; }");
   write_file("src/impl.hh", "struct Impl {};");
   write_file("src/legacy.hxx", "struct Legacy {};");
   write_file("src/main.cpp", "int main(){return 0;}");
   write_file("src/c_api.h", "int c_api(void);");
   write_file("README.txt", "doc");

   reset();
   code_collect_files_cb(g_root, rec_cb, NULL);
   assert(has("include/lib/api.hpp")); /* the regression: .hpp under include/ collected */
   assert(has("src/impl.hh"));
   assert(has("src/legacy.hxx"));
   assert(has("src/main.cpp"));
   assert(has("src/c_api.h"));
   assert(!has("README.txt"));
   printf("  test_cpp_headers_collected: ok\n");
}

/* A detached checkout with no branch to call default is not indexed either:
 * nothing says which line of history it belongs to. */
static void test_detached_checkout_not_indexed(void)
{
   make_root("detached");
   git("init -q -b main");
   git("config user.email t@t");
   git("config user.name t");
   write_file("src/main.c", "int pinned(void){return 0;}");
   git("add -A");
   git("commit -qm init");
   /* Detach at the commit and remove the branch: no origin/HEAD, no main. */
   git("checkout -q --detach");
   git("branch -q -D main");

   reset();
   int n = code_collect_files_cb(g_root, rec_cb, NULL);
   assert(n == 0);
   printf("  test_detached_checkout_not_indexed: ok\n");
}

/* S1 unified extension table: every compiled tree-sitter extension (including
 * the 9 previously unreachable languages and .hxx) is collected, while lockfiles
 * and minified bundles are excluded by name before size caps. */
static void test_unified_lang_table_and_generated_exclusions(void)
{
   make_root("langs");
   for (size_t i = 0; i < CODE_LANG_EXT_COUNT; i++)
   {
      char rel[128];
      snprintf(rel, sizeof(rel), "src/sample_%zu%s", i, CODE_LANG_EXT_TABLE[i].ext);
      write_file(rel, "/* sample symbol payload */\n");
   }
   /* Lockfiles and minified bundles must be skipped even though .json/.yaml/.js/.css are
    * collected. */
   write_file("Makefile", "all:\n\techo ok\n");
   write_file("Dockerfile.server", "FROM scratch AS runtime\n");
   write_file("Containerfile", "FROM scratch AS base\n");
   write_file("package-lock.json", "{\"lockfileVersion\":3}\n");
   write_file("pnpm-lock.yaml", "lockfileVersion: 9.0\n");
   write_file("assets/app.min.js", "var a=1;\n");
   write_file("assets/site.min.css", "body{margin:0}\n");

   reset();
   code_collect_files_cb(g_root, rec_cb, NULL);

   for (size_t i = 0; i < CODE_LANG_EXT_COUNT; i++)
   {
      char rel[128];
      snprintf(rel, sizeof(rel), "src/sample_%zu%s", i, CODE_LANG_EXT_TABLE[i].ext);
      assert(has(rel));
   }
   assert(has("Makefile"));
   assert(has("Dockerfile.server"));
   assert(has("Containerfile"));
   assert(!has("package-lock.json"));
   assert(!has("pnpm-lock.yaml"));
   assert(!has("assets/app.min.js"));
   assert(!has("assets/site.min.css"));

   /* Ambiguous extension ownership is deterministic and explicit. */
   assert(code_lang_lookup_ext(".m") != NULL && code_lang_lookup_ext(".m")->lang == CODE_LANG_OBJC);
   assert(code_lang_lookup_ext(".sc") != NULL &&
          code_lang_lookup_ext(".sc")->lang == CODE_LANG_SCALA);
   assert(code_lang_lookup_ext(".hxx") != NULL &&
          code_lang_lookup_ext(".hxx")->lang == CODE_LANG_CPP);
   assert(code_lang_lookup_ext(".hxx")->has_treesitter == 1);
   printf("  test_unified_lang_table_and_generated_exclusions: ok\n");
}

int main(void)
{
   test_detached_checkout_not_indexed();
   printf("test_code_collect:\n");
   /* Skip gracefully if git is unavailable in the test environment. */
   if (system("git --version >/dev/null 2>&1") != 0)
   {
      printf("  (git unavailable; skipping)\nALL PASS\n");
      return 0;
   }
   test_hidden_files_excluded();
   test_default_branch_is_canonical();
   test_worktree_never_indexed();
   test_clone_resolves_origin_head();
   test_no_default_branch_not_indexed();
   test_non_git_uses_worktree();
   test_build_manifests_collected();
   test_build_manifests_collected_git();
   test_cpp_headers_collected();
   test_unified_lang_table_and_generated_exclusions();
   test_default_branch_sha_tracks_commits();
   test_default_branch_sha_quote_in_ref();
   test_install_branch_hook();
   test_default_branch_sha_non_git();
   sh("rm -rf '%s'", g_root);
   printf("ALL PASS\n");
   return 0;
}
