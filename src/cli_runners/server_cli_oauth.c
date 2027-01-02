/* server_cli_oauth.c — see server_cli_oauth.h. Server-hosted OAuth CLI agents.
 *
 * Security contract (roundtable R1): the only untrusted input is the vendor
 * string + (claude) the operator-pasted code; both are validated against closed
 * sets before any process runs. Every process is spawned argv-only via
 * safe_exec_capture_env (no shell, no interpolation). The login runs in a
 * private-socket tmux session; we scrape ONLY the URL + code from the pane and
 * never log raw pane contents. Tokens live in 0700 per-vendor dirs on the home
 * volume. A per-vendor lock serialises setups. */
#include "server_cli_oauth.h"
#include "cJSON.h"
#include "codex_client_version.h"
#include "aimee.h"
#include "util.h" /* safe_exec_capture_env */
#include "secure_zero.h"
#include "log.h"
#include "platform_path.h" /* platform_mkdir_p */
#include "vault_service.h" /* vault_service_set_server — OAuth token single source of truth */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h> /* flock */
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Wall-clock ceilings for every spawned process. None of these may run unbounded:
 * the client that drove the setup may have already disconnected (a cold install
 * can outlast its dispatch deadline), and the per-vendor lock held across the
 * login launch must never be wedged by a hung vendor CLI. A timed-out exec is
 * SIGKILLed and reaped, surfacing a real error instead of a frozen handler. */
#define OAUTH_NPM_INSTALL_TIMEOUT_MS  180000 /* cold `npm i -g` of one pinned package */
#define OAUTH_VIBE_INSTALL_TIMEOUT_MS 300000 /* cold `uv` + Python + mistral-vibe install */
#define OAUTH_PROBE_TIMEOUT_MS        30000  /* `<cli> --version` / `login status` */
#define OAUTH_TMUX_TIMEOUT_MS         8000   /* tmux control commands must return promptly */

/* --- vendor table (the one source of truth) ------------------------------- */

typedef struct
{
   const char *name;        /* canonical vendor name */
   const char *agent;       /* registered agent name */
   const char *npm_pkg;     /* pinned `npm i -g` target */
   const char *npm_ver;     /* exact pinned version */
   const char *exe;         /* installed executable, resolved from the npm prefix */
   const char *url_anchor;  /* substring that precedes the verification URL */
   const char *postinstall; /* package-relative .cjs to run post-install, or NULL */
} vendor_info_t;

static const vendor_info_t g_vendors[] = {
    /* claude-code ships its platform-native binary via a `postinstall` script
     * (`node install.cjs`) that downloads/links it. The global install runs with
     * --ignore-scripts (no transitive-dep lifecycle scripts run with server
     * privileges), so we must run this one pinned-vendor script explicitly or the
     * `claude` launcher aborts with "native binary not installed". */
    [CLI_OAUTH_CLAUDE] = {"claude", "claude", "@anthropic-ai/claude-code", "2.1.177", "claude",
                          "https://claude.com/", "install.cjs"},
    /* codex ships a plain-JS entrypoint (bin/codex.js) with no postinstall. */
    [CLI_OAUTH_CODEX] = {"codex", "codex", "@openai/codex", AIMEE_CODEX_CLIENT_VERSION, "codex",
                         "https://auth.openai.com/codex/device", NULL},
    /* Antigravity CLI (`agy`) is a standalone native binary with headless
     * `agy login --no-browser` Google OAuth. */
    [CLI_OAUTH_GEMINI] = {"gemini", "gemini", NULL, NULL, "agy", "https://accounts.google.com/",
                          NULL},
    /* Mistral Vibe CLI (`vibe`) uses uv-managed Python + Rust CLI with RFC 8628
     * OIDC device-code login against https://auth.mistral.ai. */
    [CLI_OAUTH_VIBE] = {"vibe", "vibe", NULL, NULL, "vibe", "VIBE_AUTH_URL=", NULL},
};

static int cli_oauth_vendor_valid(cli_oauth_vendor_t v)
{
   return v == CLI_OAUTH_CLAUDE || v == CLI_OAUTH_CODEX || v == CLI_OAUTH_GEMINI ||
          v == CLI_OAUTH_VIBE;
}

int cli_oauth_vendor_parse(const char *s, cli_oauth_vendor_t *out)
{
   if (!s || !out)
      return -1;
   if (strcmp(s, "claude") == 0 || strcmp(s, "claude-oauth") == 0)
   {
      *out = CLI_OAUTH_CLAUDE;
      return 0;
   }
   if (strcmp(s, "codex") == 0 || strcmp(s, "codex-oauth") == 0)
   {
      *out = CLI_OAUTH_CODEX;
      return 0;
   }
   if (strcmp(s, "gemini") == 0 || strcmp(s, "gemini-oauth") == 0)
   {
      *out = CLI_OAUTH_GEMINI;
      return 0;
   }
   if (strcmp(s, "vibe") == 0 || strcmp(s, "vibe-oauth") == 0 || strcmp(s, "mistral-vibe") == 0)
   {
      *out = CLI_OAUTH_VIBE;
      return 0;
   }
   return -1;
}

const char *cli_oauth_vendor_name(cli_oauth_vendor_t v)
{
   return cli_oauth_vendor_valid(v) ? g_vendors[v].name : "?";
}
const char *cli_oauth_agent_name(cli_oauth_vendor_t v)
{
   return cli_oauth_vendor_valid(v) ? g_vendors[v].agent : "?";
}

/* --- paths / environment -------------------------------------------------- */

static const char *home_dir(void)
{
   const char *h = getenv("AIMEE_HOME");
   return (h && h[0]) ? h : "/var/lib/aimee";
}

/* OAuth CLIs insist on writing their login result below HOME/CODEX_HOME. Keep
 * that vendor-controlled transport on the runtime tier, never AIMEE_HOME's
 * persistent volume. The file is sealed into Vault and removed before login is
 * reported complete. Container entrypoints provide AIMEE_RUNTIME_DIR=/run/aimee;
 * standalone processes fall back to their per-user runtime directory. */
static void oauth_runtime_home(cli_oauth_vendor_t v, char *out, size_t n)
{
   const char *base = getenv("AIMEE_OAUTH_RUNTIME_DIR");
   if (base && base[0] == '/')
   {
      snprintf(out, n, "%s/%s", base, g_vendors[v].name);
      return;
   }
   base = getenv("AIMEE_RUNTIME_DIR");
   if (base && base[0] == '/')
   {
      snprintf(out, n, "%s/oauth-login/%s", base, g_vendors[v].name);
      return;
   }
   base = getenv("XDG_RUNTIME_DIR");
   if (base && base[0] == '/')
   {
      snprintf(out, n, "%s/aimee/oauth-login/%s", base, g_vendors[v].name);
      return;
   }
   snprintf(out, n, "/tmp/aimee-runtime-%lu/oauth-login/%s", (unsigned long)getuid(),
            g_vendors[v].name);
}

static int oauth_runtime_prepare(cli_oauth_vendor_t v)
{
   char home[512];
   oauth_runtime_home(v, home, sizeof(home));
   if (platform_mkdir_p(home, 0700) != 0 && access(home, F_OK) != 0)
      return -1;
   return chmod(home, 0700);
}

/* The vendor CLI's on-disk OAuth token file, relative to the vendor HOME. */
static const char *oauth_token_relpath(cli_oauth_vendor_t v)
{
   if (v == CLI_OAUTH_CODEX)
      return ".codex/auth.json";
   if (v == CLI_OAUTH_GEMINI)
      return ".gemini/antigravity-cli/antigravity-oauth-token-unified";
   if (v == CLI_OAUTH_VIBE)
      return ".vibe/oidc_tokens.json";
   return ".claude/.credentials.json";
}

/* Resolve the on-disk token path for a vendor. `agy` >= 1.5 writes
 * `antigravity-oauth-token-unified`, while earlier versions wrote
 * `antigravity-oauth-token`; check the unified path first and fall back to the
 * legacy name if only the legacy file is present. */
static void oauth_resolve_token_path(cli_oauth_vendor_t v, const char *login_home, char *out,
                                     size_t cap)
{
   snprintf(out, cap, "%s/%s", login_home, oauth_token_relpath(v));
   if (v == CLI_OAUTH_GEMINI && access(out, R_OK) != 0)
   {
      char legacy[600];
      snprintf(legacy, sizeof(legacy), "%s/.gemini/antigravity-cli/antigravity-oauth-token",
               login_home);
      if (access(legacy, R_OK) == 0)
         snprintf(out, cap, "%s", legacy);
   }
}

static const char *oauth_config_subdir(cli_oauth_vendor_t v)
{
   if (v == CLI_OAUTH_CODEX)
      return ".codex";
   if (v == CLI_OAUTH_GEMINI)
      return ".gemini/antigravity-cli";
   if (v == CLI_OAUTH_VIBE)
      return ".vibe";
   return ".claude";
}

/* Read up to cap bytes of a small credential file into a fresh NUL-terminated
 * buffer (caller frees + scrubs), or NULL. The OAuth token files are tiny. */
static char *oauth_read_secret_file(const char *path)
{
   int fd = open(path, O_RDONLY | O_CLOEXEC);
   if (fd < 0)
      return NULL;
   enum
   {
      OAUTH_SECRET_CAP = 64 * 1024
   };
   char *buf = malloc(OAUTH_SECRET_CAP);
   if (!buf)
   {
      close(fd);
      return NULL;
   }
   size_t used = 0;
   ssize_t n;
   while (used < OAUTH_SECRET_CAP - 1 &&
          (n = read(fd, buf + used, OAUTH_SECRET_CAP - 1 - used)) > 0)
      used += (size_t)n;
   close(fd);
   if (n < 0 || used == 0)
   {
      memset(buf, 0, OAUTH_SECRET_CAP);
      free(buf);
      return NULL;
   }
   buf[used] = '\0';
   return buf;
}

/* Remove a legacy CLI credential after Vault has accepted it. The overwrite is
 * defense in depth for ordinary filesystems; unlink is the authoritative step
 * (copy-on-write media cannot promise physical overwrite). New login flows use
 * this file only as a short-lived vendor transport and may never retain it as a
 * fallback. */
static int oauth_remove_secret_file(const char *path)
{
   int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
   if (fd < 0)
      return errno == ENOENT ? 0 : -1;

   int ok = 1;
   struct stat st;
   if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || lseek(fd, 0, SEEK_SET) < 0)
      ok = 0;
   char zeroes[4096] = {0};
   off_t remaining = ok ? st.st_size : 0;
   while (remaining > 0)
   {
      size_t want = remaining > (off_t)sizeof(zeroes) ? sizeof(zeroes) : (size_t)remaining;
      ssize_t n = write(fd, zeroes, want);
      if (n <= 0)
      {
         ok = 0;
         break;
      }
      remaining -= n;
   }
   if (ok && (ftruncate(fd, 0) != 0 || fsync(fd) != 0))
      ok = 0;
   if (close(fd) != 0)
      ok = 0;
   if (!ok)
      return -1;
   return unlink(path) == 0 || errno == ENOENT ? 0 : -1;
}

/* claude's ~/.claude/.credentials.json records the token's absolute expiry as
 * "expiresAt":<epoch-ms>. A re-auth is only genuinely complete once a token with a
 * FUTURE expiry has been written: a pre-existing EXPIRED file left from an earlier
 * sign-in must NOT count as success, or the poll reports authenticated instantly against
 * the dead token — storing it to the vault and tearing the login session down before the
 * user ever finishes the browser flow. Returns 1 only for a present, parseable,
 * not-yet-expired token; 0 otherwise (absent / unreadable / no expiresAt / expired). */
int cli_oauth_claude_token_is_fresh(const char *path)
{
   char *buf = oauth_read_secret_file(path);
   if (!buf)
      return 0;
   int fresh = 0;
   const char *p = strstr(buf, "\"expiresAt\"");
   if (p)
   {
      p += strlen("\"expiresAt\"");
      while (*p == ':' || *p == ' ' || *p == '\t')
         p++;
      long long expires_ms = strtoll(p, NULL, 10);
      long long now_ms = (long long)time(NULL) * 1000LL;
      if (expires_ms > now_ms)
         fresh = 1;
   }
   memset(buf, 0, strlen(buf));
   free(buf);
   return fresh;
}

int cli_oauth_gemini_token_is_fresh(const char *path)
{
   char *buf = oauth_read_secret_file(path);
   if (!buf)
      return 0;
   int fresh = 0;
   const char *p = strstr(buf, "\"expiry_date\"");
   if (p)
   {
      p += strlen("\"expiry_date\"");
      while (*p == ':' || *p == ' ' || *p == '\t')
         p++;
      long long expires_ms = strtoll(p, NULL, 10);
      long long now_ms = (long long)time(NULL) * 1000LL;
      if (expires_ms > now_ms)
         fresh = 1;
   }
   else if (strstr(buf, "\"refresh_token\"") && strstr(buf, "\"access_token\""))
      fresh = 1;
   else if (strstr(buf, "\"refresh_token\"") || strstr(buf, "\"oauth_token\""))
      fresh = 1;
   memset(buf, 0, strlen(buf));
   free(buf);
   return fresh;
}

int cli_oauth_vibe_token_is_fresh(const char *path)
{
   char *buf = oauth_read_secret_file(path);
   if (!buf)
      return 0;
   int fresh = 0;
   cJSON *root = cJSON_Parse(buf);
   if (cJSON_IsObject(root))
   {
      cJSON *ver = cJSON_GetObjectItemCaseSensitive(root, "version");
      cJSON *entries = cJSON_GetObjectItemCaseSensitive(root, "entries");
      if (cJSON_IsNumber(ver) && (int)ver->valuedouble == 1 && cJSON_IsObject(entries))
      {
         cJSON *tok_str = cJSON_GetObjectItemCaseSensitive(entries, "cli-oidc:v1:tokens");
         if (cJSON_IsString(tok_str) && tok_str->valuestring && tok_str->valuestring[0])
         {
            cJSON *bundle = cJSON_Parse(tok_str->valuestring);
            if (cJSON_IsObject(bundle))
            {
               const char *rt =
                   cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(bundle, "refresh_token"));
               const char *idt =
                   cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(bundle, "id_token"));
               const char *at =
                   cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(bundle, "access_token"));
               if ((rt && rt[0]) || (idt && idt[0]) || (at && at[0]))
                  fresh = 1;
            }
            cJSON_Delete(bundle);
         }
      }
   }
   cJSON_Delete(root);
   aimee_secure_zero(buf, strlen(buf));
   free(buf);
   return fresh;
}

/* Persist the vendor's freshly-written OAuth token into the vault as the single
 * source of truth, keyed (agent=<vendor>, cred="oauth") under the server principal
 * (server-KEK wrapped, no unlock). Delegate launches materialize it from here, so a
 * re-auth is reflected everywhere without depending on a HOME-resolved plaintext
 * file. Fail closed: authentication is not complete until Vault accepted the token
 * and the vendor transport file has been scrubbed and removed. */
static int oauth_store_token_in_vault(cli_oauth_vendor_t v)
{
   char login_home[512], path[600];
   oauth_runtime_home(v, login_home, sizeof(login_home));
   oauth_resolve_token_path(v, login_home, path, sizeof(path));
   char *secret = oauth_read_secret_file(path);
   if (!secret)
   {
      aimee_log(LOG_WARN, "cli.oauth", "%s: could not read token file to vault it: %s",
                g_vendors[v].name, path);
      return -1;
   }
   if (vault_service_set_server(g_vendors[v].name, "oauth", secret) != VAULT_OK)
   {
      aimee_log(LOG_WARN, "cli.oauth",
                "%s OAuth token Vault store failed; login remains incomplete", g_vendors[v].name);
      aimee_secure_zero(secret, strlen(secret));
      free(secret);
      return -1;
   }
   aimee_secure_zero(secret, strlen(secret));
   free(secret);
   if (oauth_remove_secret_file(path) != 0)
   {
      aimee_log(LOG_WARN, "cli.oauth",
                "%s OAuth transport file could not be removed; login remains incomplete",
                g_vendors[v].name);
      return -1;
   }
   if (v == CLI_OAUTH_GEMINI)
   {
      char alt[600];
      snprintf(alt, sizeof(alt), "%s/.gemini/antigravity-cli/antigravity-oauth-token", login_home);
      if (strcmp(alt, path) != 0)
         (void)oauth_remove_secret_file(alt);
      snprintf(alt, sizeof(alt), "%s/.gemini/antigravity-cli/antigravity-oauth-token-unified",
               login_home);
      if (strcmp(alt, path) != 0)
         (void)oauth_remove_secret_file(alt);
   }
   if (v == CLI_OAUTH_VIBE)
   {
      char mech[600];
      snprintf(mech, sizeof(mech), "%s/.vibe/auth_mechanism.json", login_home);
      (void)oauth_remove_secret_file(mech);
   }
   aimee_log(LOG_INFO, "cli.oauth", "%s OAuth token sealed in Vault", g_vendors[v].name);
   return 0;
}

#define OAUTH_ENV_COUNT 14

/* Build the explicit child environment for a vendor command: HOME + per-vendor
 * config dirs on the runtime tier, with only the non-secret npm/uv installation
 * on the persistent volume. Fills `buf` (>= 15 slots) with "KEY=VALUE" strings
 * stored in `store` and NUL-terminates `buf`. Intentionally omits MISTRAL_API_KEY
 * so Vibe OIDC sign-in never falls back to API-key mode. */
static void build_env(cli_oauth_vendor_t v, char store[OAUTH_ENV_COUNT][512],
                      char *buf[OAUTH_ENV_COUNT + 1])
{
   char h[512];
   oauth_runtime_home(v, h, sizeof(h));
   snprintf(store[0], 512, "HOME=%s", h);
   snprintf(store[1], 512, "NPM_CONFIG_PREFIX=%s/.npm-global", home_dir());
   snprintf(store[2], 512, "PATH=%s/.local/bin:%s/.npm-global/bin:/usr/local/bin:/usr/bin:/bin",
            home_dir(), home_dir());
   snprintf(store[3], 512, "XDG_CONFIG_HOME=%s/.config", h);
   snprintf(store[4], 512, "CODEX_HOME=%s/.codex", h);
   /* A login that wants no pager/editor must not block; keep it headless. */
   snprintf(store[5], 512, "NO_COLOR=1");
   snprintf(store[6], 512, "CI=1");
   /* claude-code self-updates on launch; in this npm-global layout its updater
    * leaves an empty package + dangling launcher (see Dockerfile.server). aimee
    * owns the pinned install, so forbid the vendor auto-updater. This env array
    * does not inherit the process env, so set it explicitly for install/login. */
   snprintf(store[7], 512, "DISABLE_AUTOUPDATER=1");
   /* Keep Google OAuth headless and disable desktop D-Bus keyring lookups so
    * `agy` writes/reads its file-backed token under $HOME/.gemini/antigravity-cli/. */
   snprintf(store[8], 512, "NO_BROWSER=true");
   snprintf(store[9], 512, "DBUS_SESSION_BUS_ADDRESS=");
   /* Keep Mistral Vibe headless, file-backed, and strictly on OIDC subscription auth. */
   snprintf(store[10], 512, "VIBE_HOME=%s/.vibe", h);
   snprintf(store[11], 512, "VIBE_TOKEN_STORE=file");
   snprintf(store[12], 512, "VIBE_AUTH_MECHANISM=oidc");
   snprintf(store[13], 512, "VIBE_CLI_OIDC_FLOW=device");
   (void)v;
   for (int i = 0; i < OAUTH_ENV_COUNT; i++)
      buf[i] = store[i];
   buf[OAUTH_ENV_COUNT] = NULL;
}

/* Absolute path to the installed executable. For `agy` and `vibe`, check
 * $AIMEE_HOME/.local/bin/<exe>, $HOME/.local/bin/<exe>, /usr/local/bin/<exe>,
 * and fall back to <exe> on PATH; for npm-installed CLIs, resolve from the npm prefix. */
static void exe_path(cli_oauth_vendor_t v, char *out, size_t n)
{
   if (v == CLI_OAUTH_GEMINI || v == CLI_OAUTH_VIBE)
   {
      snprintf(out, n, "%s/.local/bin/%s", home_dir(), g_vendors[v].exe);
      if (access(out, X_OK) == 0)
         return;
      const char *proc_home = getenv("HOME");
      if (proc_home && proc_home[0])
      {
         snprintf(out, n, "%s/.local/bin/%s", proc_home, g_vendors[v].exe);
         if (access(out, X_OK) == 0)
            return;
      }
      snprintf(out, n, "/usr/local/bin/%s", g_vendors[v].exe);
      if (access(out, X_OK) == 0)
         return;
      snprintf(out, n, "%s", g_vendors[v].exe);
      return;
   }
   snprintf(out, n, "%s/.npm-global/bin/%s", home_dir(), g_vendors[v].exe);
}

/* Resolve the Python interpreter inside uv's mistral-vibe tool environment so
 * device-code OIDC login uses Vibe's own OidcService directly (no TUI scraping). */
static void vibe_python_path(char *out, size_t n)
{
   const char *xdg_data = getenv("XDG_DATA_HOME");
   if (xdg_data && xdg_data[0] == '/')
   {
      snprintf(out, n, "%s/uv/tools/mistral-vibe/bin/python", xdg_data);
      if (access(out, X_OK) == 0)
         return;
   }
   snprintf(out, n, "%s/.local/share/uv/tools/mistral-vibe/bin/python", home_dir());
   if (access(out, X_OK) == 0)
      return;
   const char *proc_home = getenv("HOME");
   if (proc_home && proc_home[0])
   {
      snprintf(out, n, "%s/.local/share/uv/tools/mistral-vibe/bin/python", proc_home);
      if (access(out, X_OK) == 0)
         return;
   }
   /* Inspect sibling `vibe-acp` shebang next to `vibe` for non-default uv layouts. */
   char vexe[600];
   exe_path(CLI_OAUTH_VIBE, vexe, sizeof(vexe));
   char *slash = strrchr(vexe, '/');
   if (slash)
   {
      *slash = '\0';
      char acp[640];
      snprintf(acp, sizeof(acp), "%s/vibe-acp", vexe);
      FILE *fp = fopen(acp, "r");
      if (fp)
      {
         char line[512] = "";
         if (fgets(line, sizeof(line), fp) && strncmp(line, "#!", 2) == 0)
         {
            char *p = line + 2;
            while (*p == ' ' || *p == '\t')
               p++;
            char *end = p;
            while (*end && *end != '\r' && *end != '\n' && *end != ' ' && *end != '\t')
               end++;
            *end = '\0';
            if (p[0] == '/' && access(p, X_OK) == 0)
            {
               snprintf(out, n, "%s", p);
               fclose(fp);
               return;
            }
         }
         fclose(fp);
      }
   }
   snprintf(out, n, "python3");
}

/* Absolute path to the installed package directory in the npm prefix. */
static void pkg_dir(cli_oauth_vendor_t v, char *out, size_t n)
{
   snprintf(out, n, "%s/.npm-global/lib/node_modules/%s", home_dir(), g_vendors[v].npm_pkg);
}

/* Copy a single-line, control-char-free snippet of process output into `out`
 * (for diagnostics). `--version`/launcher output carries no secrets, but keep it
 * short and one-line so it sits cleanly in an error string. */
static void diag_snippet(const char *src, char *out, size_t n)
{
   size_t o = 0;
   for (const char *p = src ? src : ""; *p && o + 1 < n; p++)
   {
      unsigned char c = (unsigned char)*p;
      if (c == '\n' || c == '\r' || c == '\t')
      {
         if (o > 0 && out[o - 1] != ' ')
            out[o++] = ' ';
         continue;
      }
      if (c < 0x20)
         continue;
      out[o++] = (char)c;
   }
   while (o > 0 && out[o - 1] == ' ')
      o--;
   out[o] = '\0';
}

/* --- install -------------------------------------------------------------- */

int cli_oauth_install(cli_oauth_vendor_t v, char *err, size_t errn)
{
   if (!cli_oauth_vendor_valid(v))
   {
      snprintf(err, errn, "unsupported vendor");
      return -1;
   }
   if (oauth_runtime_prepare(v) != 0)
   {
      snprintf(err, errn, "could not prepare the ephemeral %s login directory", g_vendors[v].name);
      return -1;
   }
   char store[OAUTH_ENV_COUNT][512];
   char *env[OAUTH_ENV_COUNT + 1];
   build_env(v, store, env);

   char exe[600];
   exe_path(v, exe, sizeof(exe));

   /* Idempotent: a real version probe (not mere file existence). Bounded so a
    * hung launcher can't stall the install (and, via the caller, the lock). */
   const char *probe[] = {exe, "--version", NULL};
   char *out = NULL;
   if (safe_exec_capture_cwd_env_timeout(probe, NULL, env, &out, 256, OAUTH_PROBE_TIMEOUT_MS) == 0)
   {
      free(out);
      return 0; /* already installed and runnable */
   }
   free(out);

   if (v == CLI_OAUTH_GEMINI || v == CLI_OAUTH_VIBE)
   {
      /* `agy` and `vibe` are installed via their official shell installers into
       * $AIMEE_HOME/.local/bin (persisting on the home volume). Download to a
       * private temp file and run with HOME=$AIMEE_HOME (argv-only). */
      const char *url = (v == CLI_OAUTH_VIBE) ? "https://mistral.ai/vibe/install.sh"
                                              : "https://antigravity.google/cli/install.sh";
      int timeout_ms =
          (v == CLI_OAUTH_VIBE) ? OAUTH_VIBE_INSTALL_TIMEOUT_MS : OAUTH_NPM_INSTALL_TIMEOUT_MS;
      char login_home[512], script_path[600];
      oauth_runtime_home(v, login_home, sizeof(login_home));
      snprintf(script_path, sizeof(script_path), "%s/%s-install.sh", login_home, g_vendors[v].exe);
      const char *dl[] = {"curl", "-fsSL", url, "-o", script_path, NULL};
      out = NULL;
      int rc =
          safe_exec_capture_cwd_env_timeout(dl, NULL, env, &out, 16 * 1024, OAUTH_PROBE_TIMEOUT_MS);
      free(out);
      if (rc == SAFE_EXEC_TIMEOUT)
      {
         unlink(script_path);
         snprintf(err, errn, "download of %s installer timed out after %ds", g_vendors[v].exe,
                  OAUTH_PROBE_TIMEOUT_MS / 1000);
         return -1;
      }
      if (rc != 0)
      {
         unlink(script_path);
         snprintf(err, errn, "download of %s installer failed (exit %d)", g_vendors[v].exe, rc);
         return -1;
      }
      char istore[OAUTH_ENV_COUNT][512];
      char *ienv[OAUTH_ENV_COUNT + 1];
      build_env(v, istore, ienv);
      snprintf(istore[0], 512, "HOME=%s", home_dir());
      const char *run[] = {"bash", script_path, NULL};
      out = NULL;
      rc = safe_exec_capture_cwd_env_timeout(run, NULL, ienv, &out, 64 * 1024, timeout_ms);
      free(out);
      unlink(script_path);
      if (rc == SAFE_EXEC_TIMEOUT)
      {
         snprintf(err, errn, "%s install timed out after %ds", g_vendors[v].exe, timeout_ms / 1000);
         return -1;
      }
      if (rc != 0)
      {
         snprintf(err, errn, "%s install failed (exit %d)", g_vendors[v].exe, rc);
         return -1;
      }
      exe_path(v, exe, sizeof(exe));
      const char *reprobe[] = {exe, "--version", NULL};
      out = NULL;
      rc = safe_exec_capture_cwd_env_timeout(reprobe, NULL, env, &out, 256, OAUTH_PROBE_TIMEOUT_MS);
      if (rc != 0)
      {
         char snip[200] = "";
         diag_snippet(out, snip, sizeof(snip));
         free(out);
         snprintf(err, errn, "%s installed but not runnable (exit %d)%s%s", g_vendors[v].exe, rc,
                  snip[0] ? ": " : "", snip);
         return -1;
      }
      free(out);
      return 0;
   }

   char pkgspec[256];
   snprintf(pkgspec, sizeof(pkgspec), "%s@%s", g_vendors[v].npm_pkg, g_vendors[v].npm_ver);
   /* --ignore-scripts: no package lifecycle scripts run with server privileges. */
   const char *install[] = {"npm", "install", "-g", "--ignore-scripts", pkgspec, NULL};
   out = NULL;
   int rc = safe_exec_capture_cwd_env_timeout(install, NULL, env, &out, 64 * 1024,
                                              OAUTH_NPM_INSTALL_TIMEOUT_MS);
   free(out); /* never surface raw npm output (may carry registry/token noise) */
   if (rc == SAFE_EXEC_TIMEOUT)
   {
      snprintf(err, errn, "npm install of %s timed out after %ds", g_vendors[v].npm_pkg,
               OAUTH_NPM_INSTALL_TIMEOUT_MS / 1000);
      return -1;
   }
   if (rc != 0)
   {
      snprintf(err, errn, "npm install of %s failed (exit %d)", g_vendors[v].npm_pkg, rc);
      return -1;
   }

   /* Run the pinned vendor's own postinstall (and only that package's — not the
    * transitive deps suppressed by --ignore-scripts). claude-code uses it to
    * fetch/link its platform-native binary; without it the launcher is inert. */
   if (g_vendors[v].postinstall)
   {
      char pkgdir[700];
      pkg_dir(v, pkgdir, sizeof(pkgdir));
      const char *post[] = {"node", g_vendors[v].postinstall, NULL};
      out = NULL;
      int prc = safe_exec_capture_cwd_env_timeout(post, pkgdir, env, &out, 64 * 1024, 120000);
      free(out); /* postinstall output may include registry/download noise */
      if (prc != 0)
      {
         snprintf(err, errn, "%s postinstall (%s) failed (exit %d)", g_vendors[v].npm_pkg,
                  g_vendors[v].postinstall, prc);
         return -1;
      }
   }

   /* Confirm it now runs. */
   out = NULL;
   rc = safe_exec_capture_cwd_env_timeout(probe, NULL, env, &out, 256, OAUTH_PROBE_TIMEOUT_MS);
   if (rc != 0)
   {
      char snip[200] = "";
      diag_snippet(out, snip, sizeof(snip));
      free(out);
      snprintf(err, errn, "%s installed but not runnable (exit %d)%s%s", g_vendors[v].exe, rc,
               snip[0] ? ": " : "", snip);
      return -1;
   }
   free(out);
   return 0;
}

/* --- tmux helpers (argv-only, private socket) ----------------------------- */

static void tmux_paths(cli_oauth_vendor_t v, char *sock, size_t sockn, char *sess, size_t sessn)
{
   char login_home[512];
   oauth_runtime_home(v, login_home, sizeof(login_home));
   snprintf(sock, sockn, "%s/.tmux/cli-oauth-%s.sock", login_home, g_vendors[v].name);
   /* One in-flight session per vendor (the lock guarantees it); the socket dir is
    * 0700 so no other local user can attach. */
   snprintf(sess, sessn, "cli-oauth-%s", g_vendors[v].name);
}

static int tmux_capture(cli_oauth_vendor_t v, const char *sock, const char *sess, char **out)
{
   char store[OAUTH_ENV_COUNT][512];
   char *env[OAUTH_ENV_COUNT + 1];
   build_env(v, store, env);
   /* -J joins wrapped lines so a verification URL wider than the pane is captured
    * as one logical line (paired with the wide pane in cli_oauth_start) — without
    * it the URL scrape stops at the wrap and yields a truncated, unusable link. */
   const char *argv[] = {"tmux", "-S", sock, "capture-pane", "-p", "-J", "-t", sess, NULL};
   *out = NULL;
   return safe_exec_capture_cwd_env_timeout(argv, NULL, env, out, 64 * 1024, OAUTH_TMUX_TIMEOUT_MS);
}

static void tmux_kill(cli_oauth_vendor_t v, const char *sock, const char *sess)
{
   char store[OAUTH_ENV_COUNT][512];
   char *env[OAUTH_ENV_COUNT + 1];
   build_env(v, store, env);
   const char *argv[] = {"tmux", "-S", sock, "kill-session", "-t", sess, NULL};
   char *out = NULL;
   safe_exec_capture_cwd_env_timeout(argv, NULL, env, &out, 256, OAUTH_TMUX_TIMEOUT_MS);
   free(out);
}

/* --- scraping (URL + code only; raw pane never leaves this function) ------- */

/* Copy the first https URL at/after `anchor` into out (up to whitespace). */
int cli_oauth_scrape_url(const char *pane, const char *anchor, char *out, size_t n)
{
   const char *p = strstr(pane, anchor);
   if (!p)
      return -1;
   /* anchor may be a prefix label; find the actual https:// from there. */
   const char *u = strstr(p, "https://");
   if (!u)
      u = p; /* anchor already is the URL */
   size_t i = 0;
   while (u[i] && !isspace((unsigned char)u[i]) && i < n - 1)
   {
      out[i] = u[i];
      i++;
   }
   out[i] = '\0';
   return i > 8 ? 0 : -1;
}

/* codex one-time code: a token shaped like XXXX-XXXXX (upper alnum + one dash). */
int cli_oauth_scrape_codex_code(const char *pane, char *out, size_t n)
{
   for (const char *p = pane; *p; p++)
   {
      if (!(isupper((unsigned char)*p) || isdigit((unsigned char)*p)))
         continue;
      const char *s = p;
      int dashes = 0, len = 0;
      while (s[len] && (isupper((unsigned char)s[len]) || isdigit((unsigned char)s[len]) ||
                        (s[len] == '-' && dashes == 0)))
      {
         if (s[len] == '-')
            dashes++;
         len++;
      }
      if (dashes == 1 && len >= 8 && len <= 20 && (size_t)len < n)
      {
         /* require a boundary before/after so we don't clip a longer token */
         char before = (p == pane) ? ' ' : p[-1];
         char after = s[len];
         if (!isalnum((unsigned char)before) && !isalnum((unsigned char)after))
         {
            memcpy(out, s, len);
            out[len] = '\0';
            return 0;
         }
      }
      p = s + len - 1;
   }
   return -1;
}

/* Mistral Vibe device user code printed after `VIBE_AUTH_CODE=`. */
int cli_oauth_scrape_vibe_code(const char *pane, char *out, size_t n)
{
   if (!pane || !out || n < 4)
      return -1;
   const char *p = strstr(pane, "VIBE_AUTH_CODE=");
   if (!p)
      return -1;
   p += strlen("VIBE_AUTH_CODE=");
   size_t i = 0;
   while (p[i] && !isspace((unsigned char)p[i]) && i < n - 1)
   {
      unsigned char c = (unsigned char)p[i];
      if (!(isalnum(c) || c == '-' || c == '_'))
         break;
      out[i] = (char)c;
      i++;
   }
   out[i] = '\0';
   return i >= 4 ? 0 : -1;
}

/* --- per-vendor lock ------------------------------------------------------ */

static int lock_acquire(cli_oauth_vendor_t v)
{
   char dir[512], path[600];
   snprintf(dir, sizeof(dir), "%s/lock", home_dir());
   platform_mkdir_p(dir, 0700);
   snprintf(path, sizeof(path), "%s/cli-oauth-%s.lock", dir, g_vendors[v].name);
   /* O_CLOEXEC is load-bearing: cli_oauth_start holds this fd across the
    * fork+exec that launches the login in a detached tmux session. tmux
    * daemonizes (re-parents to init) and would INHERIT a non-CLOEXEC lock fd,
    * keeping the flock held for the daemon's whole lifetime — long after
    * cli_oauth_start close()s its own copy. The result was a permanent "a setup
    * is already in progress" wedge after any abandoned login, clearable only by
    * killing the tmux server or restarting aimee-server. Closing the fd on exec
    * means only this process holds the lock, so close() here fully releases it. */
   int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
   if (fd < 0)
      return -1;
   if (flock(fd, LOCK_EX | LOCK_NB) != 0)
   {
      close(fd);
      return -1; /* setup already in progress */
   }
   return fd; /* caller closes to release */
}

/* --- start / submit / poll ------------------------------------------------ */

int cli_oauth_start(cli_oauth_vendor_t v, cli_oauth_start_t *out, char *err, size_t errn)
{
   if (!cli_oauth_vendor_valid(v) || !out)
   {
      snprintf(err, errn, "unsupported vendor");
      return -1;
   }
   memset(out, 0, sizeof(*out));

   int lock = lock_acquire(v);
   if (lock < 0)
   {
      snprintf(err, errn, "a %s setup is already in progress", g_vendors[v].name);
      return -1;
   }

   /* Per-vendor runtime config + socket dirs, 0700. */
   char login_home[512], cfgdir[512], tmuxdir[512];
   oauth_runtime_home(v, login_home, sizeof(login_home));
   if (oauth_runtime_prepare(v) != 0)
   {
      close(lock);
      snprintf(err, errn, "could not prepare the ephemeral %s login directory", g_vendors[v].name);
      return -1;
   }
   snprintf(cfgdir, sizeof(cfgdir), "%s/%s", login_home, oauth_config_subdir(v));
   platform_mkdir_p(cfgdir, 0700);
   chmod(cfgdir, 0700);
   snprintf(tmuxdir, sizeof(tmuxdir), "%s/.tmux", login_home);
   platform_mkdir_p(tmuxdir, 0700);
   chmod(tmuxdir, 0700);

   char sock[600], sess[128];
   tmux_paths(v, sock, sizeof(sock), sess, sizeof(sess));
   tmux_kill(v, sock, sess); /* clear any stale session before starting */

   char store[OAUTH_ENV_COUNT][512];
   char *env[OAUTH_ENV_COUNT + 1];
   build_env(v, store, env);

   /* Launch the login in a detached tmux session, argv-only. The vendor matrix:
    * claude -> `claude auth login --claudeai` (browser URL + paste-back code);
    * codex  -> `codex login --device-auth` (device URL + code);
    * gemini -> `agy login --no-browser` (Google OAuth URL + paste-back code/URL);
    * vibe   -> Vibe's own `OidcService.from_env().start(flow="device")` inside
    *           its uv tool Python (RFC 8628 device URL + user code, file store). */
   char exe[600];
   if (v == CLI_OAUTH_VIBE)
      vibe_python_path(exe, sizeof(exe));
   else
      exe_path(v, exe, sizeof(exe));
   static const char VIBE_DEVICE_LOGIN_PY[] =
       "import asyncio,sys;"
       "from vibe.setup.auth._oidc_service import OidcService\n"
       "async def main():\n"
       " svc=OidcService.from_env()\n"
       " att=await svc.start(flow='device')\n"
       " for _ in range(150):\n"
       "  if att.verification_uri_complete or att.verification_uri:\n"
       "   u=att.verification_uri_complete or att.verification_uri\n"
       "   print('VIBE_AUTH_URL='+u,flush=True)\n"
       "   if att.user_code: print('VIBE_AUTH_CODE='+att.user_code,flush=True)\n"
       "   break\n"
       "  if att.status=='failed':\n"
       "   sys.exit(1)\n"
       "  await asyncio.sleep(0.2)\n"
       " if att.task: await att.task\n"
       " if att.status!='completed': sys.exit(1)\n"
       "asyncio.run(main())\n";
   const char *argv[20];
   int ai = 0;
   argv[ai++] = "tmux";
   argv[ai++] = "-S";
   argv[ai++] = sock;
   argv[ai++] = "new-session";
   argv[ai++] = "-d";
   argv[ai++] = "-x";
   argv[ai++] = "1024";
   argv[ai++] = "-y";
   argv[ai++] = "50";
   argv[ai++] = "-s";
   argv[ai++] = sess;
   if (v == CLI_OAUTH_CLAUDE)
   {
      argv[ai++] = exe;
      argv[ai++] = "auth";
      argv[ai++] = "login";
      argv[ai++] = "--claudeai";
   }
   else if (v == CLI_OAUTH_CODEX)
   {
      argv[ai++] = exe;
      argv[ai++] = "login";
      argv[ai++] = "--device-auth";
   }
   else if (v == CLI_OAUTH_VIBE)
   {
      argv[ai++] = exe;
      argv[ai++] = "-c";
      argv[ai++] = VIBE_DEVICE_LOGIN_PY;
   }
   else
   {
      /* Multi-arg argv makes tmux execvp() directly, bypassing /usr/sbin/nologin. */
      argv[ai++] = exe;
      argv[ai++] = "login";
      argv[ai++] = "--no-browser";
   }
   argv[ai] = NULL;

   char *cap = NULL;
   if (safe_exec_capture_cwd_env_timeout(argv, NULL, env, &cap, 256, OAUTH_TMUX_TIMEOUT_MS) != 0)
   {
      free(cap);
      close(lock);
      snprintf(err, errn, "failed to launch %s login session", g_vendors[v].name);
      return -1;
   }
   free(cap);

   /* The CLI takes a moment to print the URL/code; poll the pane a few times. */
   int got = -1;
   int max_attempts = (v == CLI_OAUTH_GEMINI || v == CLI_OAUTH_VIBE) ? 20 : 12;
   for (int attempt = 0; attempt < max_attempts && got != 0; attempt++)
   {
      struct timespec ts = {1, 0};
      nanosleep(&ts, NULL);
      char *pane = NULL;
      if (tmux_capture(v, sock, sess, &pane) != 0 || !pane)
      {
         free(pane);
         continue;
      }
      if (cli_oauth_scrape_url(pane, g_vendors[v].url_anchor, out->url, sizeof(out->url)) == 0)
      {
         if (v == CLI_OAUTH_CODEX)
            got = cli_oauth_scrape_codex_code(pane, out->code, sizeof(out->code));
         else if (v == CLI_OAUTH_VIBE)
         {
            (void)cli_oauth_scrape_vibe_code(pane, out->code, sizeof(out->code));
            got = 0;
         }
         else
            got = 0; /* claude / gemini (agy): URL is enough; code is pasted back later */
      }
      free(pane); /* raw pane discarded — never logged or persisted */
   }
   if (got != 0)
   {
      tmux_kill(v, sock, sess);
      close(lock);
      snprintf(err, errn, "could not read the %s verification URL/code", g_vendors[v].name);
      return -1;
   }

   snprintf(out->session, sizeof(out->session), "%s", sess);
   out->needs_code_back = (v == CLI_OAUTH_CLAUDE || v == CLI_OAUTH_GEMINI) ? 1 : 0;
   /* Release the lock fd: the session persists; _submit/_poll re-acquire as a
    * best-effort guard. (The single fixed session name already serialises.) */
   close(lock);
   aimee_log(LOG_INFO, "cli.oauth", "%s login started; URL surfaced to operator",
             g_vendors[v].name);
   return 0;
}

/* code charset: the paste-back is an opaque authorization code or (for agy)
 * the full OAuth callback URL — allow URL-safe characters, bounded length;
 * reject control chars, whitespace, quotes, and shell separators. */
int cli_oauth_code_is_safe(const char *code)
{
   if (!code || !code[0])
      return 0;
   size_t n = strlen(code);
   if (n > 2048)
      return 0;
   for (size_t i = 0; i < n; i++)
   {
      char c = code[i];
      if (!(isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '/' || c == '+' ||
            c == '=' || c == '#' || c == ':' || c == '?' || c == '&' || c == '%'))
         return 0;
   }
   return 1;
}

int cli_oauth_submit_code(cli_oauth_vendor_t v, const char *session, const char *code, char *err,
                          size_t errn)
{
   if (v != CLI_OAUTH_CLAUDE && v != CLI_OAUTH_GEMINI)
   {
      snprintf(err, errn, "%s does not take a pasted code", cli_oauth_vendor_name(v));
      return -1;
   }
   if (!session || !session[0] || !cli_oauth_code_is_safe(code))
   {
      snprintf(err, errn, "invalid session or code");
      return -1;
   }
   char sock[600], sess[128];
   tmux_paths(v, sock, sizeof(sock), sess, sizeof(sess));
   if (strcmp(session, sess) != 0)
   {
      snprintf(err, errn, "unknown session");
      return -1;
   }
   char store[OAUTH_ENV_COUNT][512];
   char *env[OAUTH_ENV_COUNT + 1];
   build_env(v, store, env);
   /* send-keys -l is argv + literal: the code/URL is never shell-parsed or
    * interpreted as tmux key names. */
   const char *keys[] = {"tmux", "-S", sock, "send-keys", "-l", "-t", sess, code, NULL};
   char *out = NULL;
   int rc = safe_exec_capture_cwd_env_timeout(keys, NULL, env, &out, 256, OAUTH_TMUX_TIMEOUT_MS);
   free(out);
   if (rc != 0)
   {
      snprintf(err, errn, "failed to submit the code");
      return -1;
   }
   const char *enter[] = {"tmux", "-S", sock, "send-keys", "-t", sess, "Enter", NULL};
   out = NULL;
   rc = safe_exec_capture_cwd_env_timeout(enter, NULL, env, &out, 256, OAUTH_TMUX_TIMEOUT_MS);
   free(out);
   if (rc != 0)
   {
      snprintf(err, errn, "failed to submit the code");
      return -1;
   }
   return 0;
}

int cli_oauth_poll(cli_oauth_vendor_t v, const char *session, cli_oauth_state_t *state, char *err,
                   size_t errn)
{
   if (!cli_oauth_vendor_valid(v) || !state)
   {
      snprintf(err, errn, "unsupported vendor");
      return -1;
   }
   char sock[600], sess[128];
   tmux_paths(v, sock, sizeof(sock), sess, sizeof(sess));
   if (!session || strcmp(session, sess) != 0)
   {
      snprintf(err, errn, "unknown session");
      return -1;
   }
   *state = CLI_OAUTH_PENDING;

   /* Authoritative check: does the vendor now report a valid login? */
   char store[OAUTH_ENV_COUNT][512];
   char *env[OAUTH_ENV_COUNT + 1];
   build_env(v, store, env);
   char exe[600];
   exe_path(v, exe, sizeof(exe));
   int authed = 0;
   if (v == CLI_OAUTH_CODEX)
   {
      const char *st[] = {exe, "login", "status", NULL};
      char *o = NULL;
      authed =
          (safe_exec_capture_cwd_env_timeout(st, NULL, env, &o, 4096, OAUTH_PROBE_TIMEOUT_MS) == 0);
      free(o);
   }
   else if (v == CLI_OAUTH_GEMINI)
   {
      char login_home[512], tok[600];
      oauth_runtime_home(v, login_home, sizeof(login_home));
      oauth_resolve_token_path(v, login_home, tok, sizeof(tok));
      const char *st[] = {exe, "login", "--status", NULL};
      char *o = NULL;
      int status_ok =
          (safe_exec_capture_cwd_env_timeout(st, NULL, env, &o, 4096, OAUTH_PROBE_TIMEOUT_MS) == 0);
      free(o);
      if (status_ok && access(tok, R_OK) == 0)
         authed = 1;
      else if (cli_oauth_gemini_token_is_fresh(tok))
         authed = 1;
   }
   else if (v == CLI_OAUTH_VIBE)
   {
      char login_home[512], tok[600];
      oauth_runtime_home(v, login_home, sizeof(login_home));
      oauth_resolve_token_path(v, login_home, tok, sizeof(tok));
      authed = cli_oauth_vibe_token_is_fresh(tok);
   }
   else
   {
      /* claude: `auth login` writes ~/.claude/.credentials.json once sign-in
       * completes. Check ONLY that file — `.claude.json` is unconditional app
       * state created on first launch, so treating it as proof of auth was a false
       * positive that reported success (and tore the session down) before the real
       * credentials were written, leaving the CLI unauthenticated. And require the
       * token to be UNEXPIRED: an old expired .credentials.json from a prior sign-in
       * is present from the first byte, so a bare existence check reports success
       * instantly against the dead token and never captures the fresh one. */
      char login_home[512], tok[600];
      oauth_runtime_home(v, login_home, sizeof(login_home));
      snprintf(tok, sizeof(tok), "%s/.claude/.credentials.json", login_home);
      authed = cli_oauth_claude_token_is_fresh(tok);
   }
   if (authed)
   {
      /* Persist the token into the vault (single source of truth) before locking
       * down / tearing down: the delegate launch materializes it from the vault. */
      if (oauth_store_token_in_vault(v) != 0)
      {
         snprintf(err, errn, "%s login completed but its credential could not be sealed in Vault",
                  g_vendors[v].name);
         return -1;
      }
      /* Lock down the token files, then tear the session down. */
      char login_home[512], tokdir[600];
      oauth_runtime_home(v, login_home, sizeof(login_home));
      snprintf(tokdir, sizeof(tokdir), "%s/%s", login_home, oauth_config_subdir(v));
      chmod(tokdir, 0700);
      tmux_kill(v, sock, sess);
      *state = CLI_OAUTH_AUTHENTICATED;
      aimee_log(LOG_INFO, "cli.oauth", "%s login authenticated", g_vendors[v].name);
      return 0;
   }

   /* Still pending unless the session has died (CLI exited without auth). */
   char *pane = NULL;
   if (tmux_capture(v, sock, sess, &pane) != 0)
   {
      free(pane);
      *state = CLI_OAUTH_FAILED;
      snprintf(err, errn, "%s login session ended without authenticating", g_vendors[v].name);
      return 0;
   }
   free(pane);
   return 0;
}
