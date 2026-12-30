/* vault_env_bootstrap.c — first-boot env transport into encrypted Vault. */
#include "oauth_flow.h"
#include "vault_env_bootstrap.h"
#include "codex_client_version.h"
#include "runtime_secret.h"
#include "vault_service.h"
#include "vault_store.h"
#include "vault_crypto.h"
#include "config.h"
#include "agent_config.h"
#include "platform_path.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "log.h"
#include "cJSON.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#if defined(__linux__)
#include <sys/prctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#define ENV_AGENT             "environment"
#define ENV_NAME_MAX          128
#define ENV_BOOTSTRAP_MAX     1024
#define ENV_VAULT_ENTRY_MAX   1024
#define ENV_SECRET_VALUE_MAX  4096
#define ENV_STREAM_RECORD_MAX (WEBCHAT_SECRET_MAX + ENV_NAME_MAX + 2)
#define ENV_OVERWRITE_CONTROL "AIMEE_VAULT_ENV_OVERWRITE"
#define WEBCHAT_SECRET_MAX    (64 * 1024)
#define WEBCHAT_AGENT         "webchat-login"
/* Mirrors GIT_FORGE_VAULT_AGENT. Spelled out rather than included so this
 * first-boot module keeps no link dependency on the git modules. */
#define GIT_FORGE_AGENT "git"

static int span_has_suffix(const char *name, size_t name_len, const char *suffix)
{
   size_t sl = suffix ? strlen(suffix) : 0;
   return name && name_len >= sl && memcmp(name + name_len - sl, suffix, sl) == 0;
}

static int span_contains(const char *name, size_t name_len, const char *needle)
{
   size_t nl = needle ? strlen(needle) : 0;
   if (!name || !nl || name_len < nl)
      return 0;
   for (size_t i = 0; i + nl <= name_len; i++)
      if (memcmp(name + i, needle, nl) == 0)
         return 1;
   return 0;
}

static int name_span_is_credential(const char *name, size_t len, int include_delegate)
{
   if (!name || !len)
      return 0;
   /* File-path pointers for host reverse-proxy verification are non-secret
    * runtime configuration consumed by aimee-runtime-web, never Vault values. */
   if (len == strlen("AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE") &&
       memcmp(name, "AIMEE_WEB_TRUSTED_PROXY_SECRET_FILE", len) == 0)
      return 0;
   /* Delegate keys have an agent-aware canonical bootstrap of their own. */
   if (len >= 19 && memcmp(name, "AIMEE_DELEGATE_KEY_", 19) == 0)
      return include_delegate;
   if ((len == strlen("AIMEE_STORE_URL") && memcmp(name, "AIMEE_STORE_URL", len) == 0) ||
       (len == strlen("AIMEE_STORE_MIGRATION_URL") &&
        memcmp(name, "AIMEE_STORE_MIGRATION_URL", len) == 0) ||
       (len == strlen("AIMEE_DB2_URL") && memcmp(name, "AIMEE_DB2_URL", len) == 0) ||
       (len == strlen("AIMEE_VAULT_PKCS11_PIN") &&
        memcmp(name, "AIMEE_VAULT_PKCS11_PIN", len) == 0) ||
       (len == strlen("AIMEE_WEBCHAT_USER") && memcmp(name, "AIMEE_WEBCHAT_USER", len) == 0) ||
       (len == strlen("AIMEE_WEBCHAT_USERS") && memcmp(name, "AIMEE_WEBCHAT_USERS", len) == 0) ||
       (len == strlen("AIMEE_KB_CONN") && memcmp(name, "AIMEE_KB_CONN", len) == 0) ||
       (len == strlen("AIMEE_KB_CLIENT_PAM_USERNAME") &&
        memcmp(name, "AIMEE_KB_CLIENT_PAM_USERNAME", len) == 0) ||
       (len == strlen("AIMEE_GIT_AUTHOR_NAME") &&
        memcmp(name, "AIMEE_GIT_AUTHOR_NAME", len) == 0) ||
       (len == strlen("AIMEE_GIT_AUTHOR_EMAIL") &&
        memcmp(name, "AIMEE_GIT_AUTHOR_EMAIL", len) == 0) ||
       (len == strlen("DATABASE_URL") && memcmp(name, "DATABASE_URL", len) == 0) ||
       (len == strlen("AIMEE_MANAGED_LLM_AUTH_TOKEN_OVERRIDE") &&
        memcmp(name, "AIMEE_MANAGED_LLM_AUTH_TOKEN_OVERRIDE", len) == 0))
      return 1;
   return span_has_suffix(name, len, "_TOKEN") || span_has_suffix(name, len, "_SECRET") ||
          span_has_suffix(name, len, "_PASSWORD") || span_has_suffix(name, len, "_PRIVATE_KEY") ||
          span_has_suffix(name, len, "_API_KEY") || span_has_suffix(name, len, "_DSN") ||
          span_has_suffix(name, len, "_BEARER") || span_has_suffix(name, len, "_PASS") ||
          span_has_suffix(name, len, "_CREDENTIAL") || span_has_suffix(name, len, "_CREDENTIALS") ||
          span_contains(name, len, "_SECRET_");
}

int vault_env_name_is_credential(const char *name)
{
   return name_span_is_credential(name, name ? strlen(name) : 0, 0);
}

int vault_env_has_credential_environment(void)
{
   extern char **environ;
   for (char **entry = environ; *entry; entry++)
   {
      const char *eq = strchr(*entry, '=');
      if (!eq || eq == *entry)
         continue;
      size_t len = (size_t)(eq - *entry);
      if (!name_span_is_credential(*entry, len, 1))
         continue;
      /* The commit identity is SEALED like a credential but is not one: a name
       * and an email are published in every commit this server makes. Leave them
       * in the environment so the Go WFE, which the entrypoint starts as a
       * sibling AFTER this scrub, can author its commits with them. The vault
       * copy stays the store of record for the C paths. */
      if ((len == strlen("AIMEE_GIT_AUTHOR_NAME") &&
           memcmp(*entry, "AIMEE_GIT_AUTHOR_NAME", len) == 0) ||
          (len == strlen("AIMEE_GIT_AUTHOR_EMAIL") &&
           memcmp(*entry, "AIMEE_GIT_AUTHOR_EMAIL", len) == 0))
         continue;
      return len < ENV_NAME_MAX ? 1 : -1;
   }
   return 0;
}

int vault_env_print_credential_names(void)
{
   extern char **environ;
   for (char **entry = environ; *entry; entry++)
   {
      const char *eq = strchr(*entry, '=');
      if (!eq || eq == *entry)
         continue;
      size_t len = (size_t)(eq - *entry);
      if (!name_span_is_credential(*entry, len, 1))
         continue;
      int valid = ((*entry)[0] == '_' || ((*entry)[0] >= 'A' && (*entry)[0] <= 'Z') ||
                   ((*entry)[0] >= 'a' && (*entry)[0] <= 'z'));
      for (size_t i = 1; valid && i < len; i++)
         valid = (*entry)[i] == '_' || ((*entry)[i] >= 'A' && (*entry)[i] <= 'Z') ||
                 ((*entry)[i] >= 'a' && (*entry)[i] <= 'z') ||
                 ((*entry)[i] >= '0' && (*entry)[i] <= '9');
      if (!valid || fwrite(*entry, 1, len, stdout) != len || putchar('\n') == EOF)
         return -1;
   }
   return fflush(stdout) == 0 ? 0 : -1;
}

static int env_name_is_identifier(const char *name, size_t len)
{
   if (!name || !len ||
       !(name[0] == '_' || (name[0] >= 'A' && name[0] <= 'Z') ||
         (name[0] >= 'a' && name[0] <= 'z')))
      return 0;
   for (size_t i = 1; i < len; i++)
      if (!(name[i] == '_' || (name[i] >= 'A' && name[i] <= 'Z') ||
            (name[i] >= 'a' && name[i] <= 'z') || (name[i] >= '0' && name[i] <= '9')))
         return 0;
   return 1;
}

int vault_env_import_stream(FILE *input)
{
   if (!input)
      return -1;

   char *record = calloc(1, ENV_STREAM_RECORD_MAX);
   char(*imported)[ENV_NAME_MAX] = calloc(ENV_BOOTSTRAP_MAX, sizeof(*imported));
   if (!record || !imported)
   {
      free(record);
      free(imported);
      return -1;
   }

   size_t used = 0;
   int imported_count = 0;
   int failed = 0;
   for (;;)
   {
      int ch = fgetc(input);
      if (ch == EOF)
      {
         if (ferror(input) || used != 0)
            failed = 1; /* every record must be NUL terminated */
         break;
      }
      if (ch != '\0')
      {
         if (used + 1 >= ENV_STREAM_RECORD_MAX)
         {
            failed = 1;
            break;
         }
         record[used++] = (char)ch;
         continue;
      }
      if (used == 0)
         continue;

      char *eq = memchr(record, '=', used);
      size_t name_len = eq ? (size_t)(eq - record) : used;
      if (!eq)
      {
         failed = 1;
         break;
      }
      if (eq && name_span_is_credential(record, name_len, 1))
      {
         if (name_len == 0 || name_len >= ENV_NAME_MAX ||
             !env_name_is_identifier(record, name_len) || imported_count >= ENV_BOOTSTRAP_MAX)
         {
            failed = 1;
            break;
         }
         record[name_len] = '\0';
         /* Do not overwrite a credential inherited by the helper. The caller
          * must ingest its own environment first; accepting a duplicate here
          * would make the stream's precedence ambiguous. */
         if (getenv(record) != NULL)
         {
            failed = 1;
            break;
         }
         size_t value_len = used - name_len - 1;
         record[used] = '\0';
         if (setenv(record, eq + 1, 1) != 0)
         {
            failed = 1;
            break;
         }
         memcpy(imported[imported_count], record, name_len + 1);
         imported_count++;
         OPENSSL_cleanse(eq + 1, value_len);
      }
      OPENSSL_cleanse(record, used + 1);
      used = 0;
   }

   if (failed)
   {
      for (int i = 0; i < imported_count; i++)
         unsetenv(imported[i]);
      imported_count = -1;
   }
   OPENSSL_cleanse(record, ENV_STREAM_RECORD_MAX);
   OPENSSL_cleanse(imported, ENV_BOOTSTRAP_MAX * sizeof(*imported));
   free(record);
   free(imported);
   return imported_count;
}

typedef struct
{
   const char *label;
   const char *agent;
   const char *cred;
} webchat_export_t;

static int print_vault_record_base64(const webchat_export_t *record)
{
   char *value = calloc(1, WEBCHAT_SECRET_MAX + 1);
   if (!value)
      return -1;
   vault_status_t st = vault_service_get_server_principal(record->agent, record->cred, value,
                                                          WEBCHAT_SECRET_MAX + 1);
   if (st == VAULT_NO_ENTRY)
   {
      free(value);
      return 0;
   }
   size_t len = strlen(value);
   if (st != VAULT_OK || len == 0 || len > WEBCHAT_SECRET_MAX)
   {
      OPENSSL_cleanse(value, WEBCHAT_SECRET_MAX + 1);
      free(value);
      return -1;
   }
   size_t encoded_cap = 4 * ((len + 2) / 3) + 1;
   unsigned char *encoded = malloc(encoded_cap);
   if (!encoded)
   {
      OPENSSL_cleanse(value, WEBCHAT_SECRET_MAX + 1);
      free(value);
      return -1;
   }
   int encoded_len = EVP_EncodeBlock(encoded, (const unsigned char *)value, (int)len);
   int rc =
       encoded_len > 0 && printf("%s\t%.*s\n", record->label, encoded_len, encoded) > 0 ? 0 : -1;
   OPENSSL_cleanse(encoded, encoded_cap);
   OPENSSL_cleanse(value, WEBCHAT_SECRET_MAX + 1);
   free(encoded);
   free(value);
   return rc;
}

int vault_env_print_webchat_bootstrap(void)
{
   static const webchat_export_t records[] = {
       {"user", ENV_AGENT, "AIMEE_WEBCHAT_USER"},
       {"password", ENV_AGENT, "AIMEE_WEBCHAT_PASSWORD"},
       {"users", ENV_AGENT, "AIMEE_WEBCHAT_USERS"},
       {"legacy_primary", WEBCHAT_AGENT, "legacy_primary"},
       {"legacy_hashes", WEBCHAT_AGENT, "legacy_hashes"},
       {"accounts", WEBCHAT_AGENT, "accounts"},
       {"session_hmac", WEBCHAT_AGENT, "session_hmac"},
       {"tls_key", WEBCHAT_AGENT, "tls_key"},
   };
   for (size_t i = 0; i < sizeof(records) / sizeof(records[0]); i++)
      if (print_vault_record_base64(&records[i]) != 0)
         return -1;
   return fflush(stdout) == 0 ? 0 : -1;
}

static int vault_record_nonempty(const char *agent, const char *cred)
{
   char *value = calloc(1, WEBCHAT_SECRET_MAX + 1);
   if (!value)
      return -1;
   vault_status_t st =
       vault_service_get_server_principal(agent, cred, value, WEBCHAT_SECRET_MAX + 1);
   int present = st == VAULT_OK && value[0] != '\0';
   if (st != VAULT_OK && st != VAULT_NO_ENTRY)
      present = -1;
   OPENSSL_cleanse(value, WEBCHAT_SECRET_MAX + 1);
   free(value);
   return present;
}

int vault_env_check_webchat_bootstrap(void)
{
   int user = vault_record_nonempty(ENV_AGENT, "AIMEE_WEBCHAT_USER");
   int password = vault_record_nonempty(ENV_AGENT, "AIMEE_WEBCHAT_PASSWORD");
   int legacy_primary = vault_record_nonempty(WEBCHAT_AGENT, "legacy_primary");
   int legacy_hashes = vault_record_nonempty(WEBCHAT_AGENT, "legacy_hashes");
   int accounts = vault_record_nonempty(WEBCHAT_AGENT, "accounts");
   if (user < 0 || password < 0 || legacy_primary < 0 || legacy_hashes < 0 || accounts < 0)
      return -1;
   if (user != password)
      return -1;
   return (user && password) || legacy_primary || legacy_hashes || accounts ? 0 : -1;
}

int vault_env_seal_webchat_record(const char *record_name)
{
   if (!record_name ||
       (strcmp(record_name, "legacy_primary") != 0 && strcmp(record_name, "legacy_hashes") != 0 &&
        strcmp(record_name, "accounts") != 0 && strcmp(record_name, "session_hmac") != 0 &&
        strcmp(record_name, "tls_key") != 0))
      return -1;

   char *value = calloc(1, WEBCHAT_SECRET_MAX + 1);
   if (!value)
      return -1;
   size_t len = fread(value, 1, WEBCHAT_SECRET_MAX + 1, stdin);
   int rc = -1;
   if (len > 0 && len <= WEBCHAT_SECRET_MAX && feof(stdin))
   {
      value[len] = '\0';
      rc = vault_service_set_server(WEBCHAT_AGENT, record_name, value) == VAULT_OK ? 0 : -1;
   }
   OPENSSL_cleanse(value, WEBCHAT_SECRET_MAX + 1);
   free(value);
   return rc;
}

int vault_env_seal_forge_credential(const char *cred_name)
{
   /* Closed allowlist, like the webchat seal. These are exactly the two
    * credentials git_forge_vault.c reads back out of the server principal. */
   if (!cred_name || (strcmp(cred_name, "forge_token") != 0 && strcmp(cred_name, "ssh_key") != 0))
      return -1;

   char *value = calloc(1, WEBCHAT_SECRET_MAX + 1);
   if (!value)
      return -1;
   size_t len = fread(value, 1, WEBCHAT_SECRET_MAX + 1, stdin);
   int rc = -1;
   if (len > 0 && len <= WEBCHAT_SECRET_MAX && feof(stdin))
   {
      value[len] = '\0';
      /* A token is a single line, and `echo $TOK |` appends a newline that would
       * otherwise be sealed verbatim and corrupt every Authorization header
       * built from it. Trailing whitespace is never part of a forge token, so
       * strip it here rather than making every caller remember -n. An SSH key
       * keeps its interior newlines; only the trailing ones go. */
      while (len > 0 && (value[len - 1] == '\n' || value[len - 1] == '\r' ||
                         value[len - 1] == ' ' || value[len - 1] == '\t'))
         value[--len] = '\0';
      if (len > 0)
         rc = vault_service_set_server(GIT_FORGE_AGENT, cred_name, value) == VAULT_OK ? 0 : -1;
   }
   OPENSSL_cleanse(value, WEBCHAT_SECRET_MAX + 1);
   free(value);
   return rc;
}

static int installed_module_path_ok(const char *path, const char *name)
{
   if (!path || !name)
      return 0;
   char p1[256], p2[256];
   snprintf(p1, sizeof(p1), "/usr/local/libexec/aimee-modules/%s", name);
   snprintf(p2, sizeof(p2), "/usr/libexec/aimee-modules/%s", name);
   return strcmp(path, p1) == 0 || strcmp(path, p2) == 0;
}

int vault_env_egress_parent_path_ok(const char *path)
{
   return path && (strcmp(path, "/usr/local/libexec/aimee-modules/aimee-module-egress") == 0 ||
                   strcmp(path, "/usr/libexec/aimee-modules/aimee-module-egress") == 0);
}

int vault_env_egress_parent_attest(void)
{
#if defined(__linux__)
   char proc_path[64], executable[4096];
   int n = snprintf(proc_path, sizeof(proc_path), "/proc/%ld/exe", (long)getppid());
   if (n <= 0 || (size_t)n >= sizeof(proc_path))
      return -1;
   ssize_t got = readlink(proc_path, executable, sizeof(executable) - 1);
   if (got <= 0 || (size_t)got >= sizeof(executable))
      return -1;
   executable[got] = '\0';
   if (!vault_env_egress_parent_path_ok(executable) || prctl(PR_SET_DUMPABLE, 0) != 0)
      return -1;
   return 0;
#else
   return -1;
#endif
}

static int mcp_egress_credential_name_ok(const char *name)
{
   if (name && strcmp(name, "AIMEE_MEMORY_BACKEND_TOKEN") == 0)
      return 1;
   static const char prefix[] = "AIMEE_MCP_";
   static const char suffix[] = "_TOKEN";
   if (!name || strncmp(name, prefix, sizeof(prefix) - 1) != 0)
      return 0;
   const char *digits = name + sizeof(prefix) - 1;
   unsigned long ref = 0;
   const char *p = digits;
   while (*p >= '0' && *p <= '9')
   {
      ref = ref * 10 + (unsigned long)(*p - '0');
      p++;
   }
   return p != digits && strcmp(p, suffix) == 0 && ref >= 712 && ref < 968;
}

int vault_env_print_egress_credential(const char *env_name)
{
   if (vault_env_egress_parent_attest() != 0 || !mcp_egress_credential_name_ok(env_name))
      return -1;
   char value[ENV_SECRET_VALUE_MAX + 1];
   memset(value, 0, sizeof(value));
   int present = runtime_secret_get(env_name, value, sizeof(value));
   size_t len = present ? strlen(value) : 0;
   int rc = present && len > 0 && len <= ENV_SECRET_VALUE_MAX && !memchr(value, '\n', len) &&
                    !memchr(value, '\r', len) && fwrite(value, 1, len, stdout) == len &&
                    fflush(stdout) == 0
                ? 0
                : -1;
   OPENSSL_cleanse(value, sizeof(value));
   return rc;
}

/* The owner authenticates this pipe before disabling dumpability. No credential
 * is read until it sends a request after bus attachment and hardening. Each
 * lookup reads the current encrypted Vault, preserving rotation and revocation. */
int vault_env_egress_resource(void)
{
#if defined(__linux__)
   /* A persistent stdio buffer must not retain a flushed credential copy. */
   if (vault_env_egress_parent_attest() != 0 || setvbuf(stdout, NULL, _IONBF, 0) != 0)
      return -1;
   if (fwrite("EVR1", 1, 4, stdout) != 4 || fflush(stdout) != 0)
      return -1;
   for (;;)
   {
      unsigned char size[4];
      size_t got = fread(size, 1, sizeof(size), stdin);
      if (got == 0 && feof(stdin))
         return 0;
      if (got != sizeof(size))
         return -1;
      unsigned long n = (unsigned long)size[0] | ((unsigned long)size[1] << 8) |
                        ((unsigned long)size[2] << 16) | ((unsigned long)size[3] << 24);
      char name[ENV_NAME_MAX + 1];
      if (n == 0 || n > ENV_NAME_MAX || fread(name, 1, n, stdin) != n || memchr(name, 0, n))
         return -1;
      name[n] = 0;
      if (!mcp_egress_credential_name_ok(name))
         return -1;
      char value[ENV_SECRET_VALUE_MAX + 1] = {0};
      if (mlock(value, sizeof(value)) != 0)
         return -1;
      vault_status_t st = vault_service_get_server_principal(ENV_AGENT, name, value, sizeof(value));
      size_t len = st == VAULT_OK ? strlen(value) : 0;
      if (len > ENV_SECRET_VALUE_MAX || memchr(value, '\n', len) || memchr(value, '\r', len))
         len = 0;
      for (int i = 0; i < 4; i++)
         size[i] = (unsigned char)(len >> (8 * i));
      int rc = fwrite(size, 1, sizeof(size), stdout) == sizeof(size) &&
                       fwrite(value, 1, len, stdout) == len && fflush(stdout) == 0
                   ? 0
                   : -1;
      OPENSSL_cleanse(value, sizeof(value));
      (void)munlock(value, sizeof(value));
      if (rc != 0)
         return -1;
   }
#else
   return -1;
#endif
}

static int env_flag(const char *name)
{
   const char *value = getenv(name);
   return value && value[0] && strcmp(value, "0") != 0 && strcasecmp(value, "false") != 0 &&
          strcasecmp(value, "no") != 0;
}

static void slot_for_env(const char *name, const char **agent, const char **cred)
{
   if (strcmp(name, "AIMEE_SERVER_TLS_PRIVATE_KEY") == 0)
   {
      *agent = "__pki_server__";
      *cred = VAULT_API_KEY_CRED;
      return;
   }
   if (strcmp(name, "AIMEE_FORGE_TOKEN") == 0)
   {
      *agent = "git";
      *cred = "forge_token";
      return;
   }
   /* The commit identity lives beside the forge token: same agent, same
    * first-boot transport. aimee cannot read the machine's git config (git_ops
    * points GIT_CONFIG_GLOBAL/SYSTEM at /dev/null), so a commit uses this or it
    * has no author at all. */
   if (strcmp(name, "AIMEE_GIT_AUTHOR_NAME") == 0)
   {
      *agent = "git";
      *cred = "author_name";
      return;
   }
   if (strcmp(name, "AIMEE_GIT_AUTHOR_EMAIL") == 0)
   {
      *agent = "git";
      *cred = "author_email";
      return;
   }
   *agent = ENV_AGENT;
   *cred = name;
}

static int cache_slot(const char *name, const char *agent, const char *cred)
{
   char value[ENV_SECRET_VALUE_MAX];
   vault_status_t st = vault_service_get_server_principal(agent, cred, value, sizeof(value));
   if (st == VAULT_NO_ENTRY)
      return 0;
   if (st != VAULT_OK || !value[0])
   {
      OPENSSL_cleanse(value, sizeof(value));
      return -1;
   }
   int rc = runtime_secret_store(name, value);
   OPENSSL_cleanse(value, sizeof(value));
   return rc == 0 ? 1 : -1;
}

static int env_name_is_webchat_bootstrap(const char *name)
{
   return name &&
          (strcmp(name, "AIMEE_WEBCHAT_USER") == 0 || strcmp(name, "AIMEE_WEBCHAT_PASSWORD") == 0 ||
           strcmp(name, "AIMEE_WEBCHAT_USERS") == 0);
}

static int preload_vault(int include_delegate)
{
   vault_store_entry_t entries[ENV_VAULT_ENTRY_MAX];
   int count = vault_store_list(VAULT_SERVER_PRINCIPAL, entries, ENV_VAULT_ENTRY_MAX);
   if (count < 0)
      return -1;
   for (int i = 0; i < count; i++)
   {
      if (strcmp(entries[i].agent, ENV_AGENT) == 0)
      {
         if (name_span_is_credential(entries[i].cred, strlen(entries[i].cred), include_delegate) &&
             !env_name_is_webchat_bootstrap(entries[i].cred) &&
             cache_slot(entries[i].cred, entries[i].agent, entries[i].cred) < 0)
            return -1;
      }
      else if (strcmp(entries[i].agent, "git") == 0 && strcmp(entries[i].cred, "forge_token") == 0)
      {
         if (cache_slot("AIMEE_FORGE_TOKEN", entries[i].agent, entries[i].cred) < 0)
            return -1;
      }
   }
   return 0;
}

static int vault_env_bootstrap_init_mode(int include_delegate)
{
   extern char **environ;
   int overwrite = env_flag(ENV_OVERWRITE_CONTROL);
   int migrate_store = env_flag("AIMEE_VAULT_STORE_MIGRATION");
   int provisioned = 0;
   int failed = 0;
   int processed = 0;
   for (; processed < ENV_BOOTSTRAP_MAX; processed++)
   {
      char name[ENV_NAME_MAX] = "";
      for (char **entry = environ; *entry; entry++)
      {
         const char *eq = strchr(*entry, '=');
         if (!eq)
            continue;
         size_t len = (size_t)(eq - *entry);
         if (len == 0)
            continue;
         if (len >= sizeof(name))
         {
            if (name_span_is_credential(*entry, len, include_delegate))
               failed = 1;
            continue;
         }
         memcpy(name, *entry, len);
         name[len] = '\0';
         if (name_span_is_credential(name, len, include_delegate))
            break;
         name[0] = '\0';
      }
      if (failed)
         break;
      if (!name[0])
         break;

      const char *value = getenv(name);
      const char *agent = NULL;
      const char *cred = NULL;
      slot_for_env(name, &agent, &cred);
      if (strcmp(name, "AIMEE_DB2_URL") != 0 && value && value[0] &&
          (overwrite ||
           (migrate_store && (strcmp(name, "AIMEE_STORE_URL") == 0 ||
                              strcmp(name, "AIMEE_STORE_MIGRATION_URL") == 0)) ||
           !vault_store_has_entry(VAULT_SERVER_PRINCIPAL, agent, cred)))
      {
         if (vault_service_set_server(agent, cred, value) == VAULT_OK)
            provisioned++;
         else
         {
            failed++;
            break; /* preserve the source env in this short-lived failed process */
         }
      }
      unsetenv(name);
   }

   /* A bounded loop is a denial-of-service guard, never a truncation policy:
    * reaching it means at least one credential may remain unsealed, so fail the
    * one-shot helper and do not launch any normal service process. */
   if (processed == ENV_BOOTSTRAP_MAX)
      failed++;

   if (failed || preload_vault(include_delegate) != 0)
   {
      LOG_ERROR("vault.env", "credential environment bootstrap failed closed");
      runtime_secret_clear();
      return -1;
   }
   if (provisioned)
      LOG_INFO("vault.env", "sealed %d first-boot credential environment value(s)", provisioned);
   return provisioned;
}

int vault_env_bootstrap_init(void)
{
   return vault_env_bootstrap_init_mode(0);
}

int vault_env_bootstrap_init_all(void)
{
   return vault_env_bootstrap_init_mode(1);
}

/* Core storage transport for attested Go module processes. This bridge exposes
 * Vault primitives only; provider/model decisions remain in the Go owner.
 * The wire uses pipes, never secret argv, environment or temporary files. */
int vault_env_module_resource(void)
{
#if defined(__linux__)
   char path[64], executable[4096];
   snprintf(path, sizeof(path), "/proc/%ld/exe", (long)getppid());
   ssize_t n = readlink(path, executable, sizeof(executable) - 1);
   if (n <= 0 || (size_t)n >= sizeof(executable))
      return -1;
   executable[n] = '\0';
   int writer = installed_module_path_ok(executable, "aimee-module-providers");
   int reader = installed_module_path_ok(executable, "aimee-module-egress");
   if ((!writer && !reader) || prctl(PR_SET_DUMPABLE, 0) != 0)
      return -1;
   char wire[8193] = {0}, value[8192] = {0};
   size_t len = fread(wire, 1, sizeof(wire) - 1, stdin);
   if (!feof(stdin) || len == 0)
   {
      OPENSSL_cleanse(wire, sizeof(wire));
      return -1;
   }
   cJSON *req = cJSON_ParseWithLength(wire, len);
   OPENSSL_cleanse(wire, sizeof(wire));
   if (!req)
      return -1;
   const char *op = cJSON_GetStringValue(cJSON_GetObjectItem(req, "operation"));
   const char *agent = cJSON_GetStringValue(cJSON_GetObjectItem(req, "agent"));
   const char *cred = cJSON_GetStringValue(cJSON_GetObjectItem(req, "credential"));
   char *secret = (char *)cJSON_GetStringValue(cJSON_GetObjectItem(req, "secret"));
   vault_status_t st = VAULT_ERR_BADARG;
   /* Why a request failed, when that is known and safe to say. Without it every
    * failure reached the operator as "credential storage unavailable", including
    * the common one: a Codex refresh token the provider has rejected. */
   char reason[160] = "";
   /* Serving and diagnostics share one selected connection snapshot. This
    * computed credential travels only on the attested private helper pipes. */
   if (op && !strcmp(op, "get") && agent && agent[0] && strlen(agent) < 64 && cred &&
       !strcmp(cred, "codex_oauth_credentials"))
   {
      agent_codex_credentials_t pair;
      if (!agent_codex_connection_credentials(agent, &pair))
      {
         cJSON *json = cJSON_CreateObject();
         if (json && cJSON_AddStringToObject(json, "token", pair.token) &&
             cJSON_AddStringToObject(json, "account_id", pair.account_id) &&
             cJSON_AddStringToObject(json, "source_digest", pair.source_digest) &&
             cJSON_AddStringToObject(json, "client_version", AIMEE_CODEX_CLIENT_VERSION) &&
             cJSON_PrintPreallocated(json, value, sizeof value, 0))
            st = VAULT_OK;
         for (cJSON *field = json ? json->child : NULL; field; field = field->next)
            if (field->valuestring)
               OPENSSL_cleanse(field->valuestring, strlen(field->valuestring));
         cJSON_Delete(json);
      }
      else
         snprintf(reason, sizeof reason, "%s",
                  oauth_token_reauth_required(agent)
                      ? "Codex refresh was rejected; re-authenticate with `aimee codex reauth`"
                      : "no usable Codex credential is stored for this connection");
      OPENSSL_cleanse(&pair, sizeof pair);
   }
   else if (op && agent && agent[0] && strlen(agent) < 64 && cred &&
            (strcmp(cred, "api_key") == 0 || strcmp(cred, "codex_oauth_token") == 0 ||
             strcmp(cred, "codex_account_id") == 0 || strcmp(cred, "oauth") == 0 ||
             (strcmp(agent, "environment") == 0 && vault_env_name_is_credential(cred))))
   {
      if (strcmp(op, "get") == 0)
         st = vault_service_get_server_principal(agent, cred, value, sizeof(value));
      else if (writer && strcmp(op, "set") == 0 && secret && strlen(secret) < sizeof(value))
         st = vault_service_set_server(agent, cred, secret);
      else if (writer && strcmp(op, "delete") == 0)
         st = vault_service_delete(VAULT_SERVER_PRINCIPAL, agent, cred);
      else if (strcmp(op, "has") == 0)
      {
         snprintf(value, sizeof(value), "%d", vault_service_has_server_principal(agent, cred));
         st = VAULT_OK;
      }
   }
   if (secret)
      OPENSSL_cleanse(secret, strlen(secret));
   cJSON_Delete(req);
   cJSON *reply = cJSON_CreateObject();
   cJSON_AddStringToObject(reply, "status",
                           st == VAULT_OK || st == VAULT_NO_ENTRY ? "ok" : "error");
   cJSON_AddStringToObject(reply, "value", value);
   if (reason[0] && st != VAULT_OK && st != VAULT_NO_ENTRY)
      cJSON_AddStringToObject(reply, "reason", reason);
   OPENSSL_cleanse(value, sizeof(value));
   char *printed = cJSON_PrintUnformatted(reply);
   cJSON *jvalue = cJSON_GetObjectItem(reply, "value");
   if (jvalue && jvalue->valuestring)
      OPENSSL_cleanse(jvalue->valuestring, strlen(jvalue->valuestring));
   cJSON_Delete(reply);
   if (!printed)
      return -1;
   int rc = fputs(printed, stdout) >= 0 && fflush(stdout) == 0 ? 0 : -1;
   OPENSSL_cleanse(printed, strlen(printed));
   free(printed);
   return rc;
#else
   return -1;
#endif
}

/* The PostgreSQL owner can retrieve only its one volume-bound LUKS credential.
 * It cannot enumerate Vault, choose a credential name or rotate an existing key.
 * The normal local Vault backend is available before PostgreSQL startup. */
static int postgres_volume_id_valid(const char *id)
{
   if (!id || strlen(id) != 36)
      return 0;
   for (size_t i = 0; i < 36; i++)
   {
      if (i == 8 || i == 13 || i == 18 || i == 23)
      {
         if (id[i] != '-')
            return 0;
      }
      else if (!((id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f')))
         return 0;
   }
   return 1;
}

int vault_postgres_key(const char *volume, int initialize, unsigned char out[32])
{
   if (!out)
      return -1;
   OPENSSL_cleanse(out, 32);
   if (!postgres_volume_id_valid(volume) || (initialize != 0 && initialize != 1))
      return -1;
   char dir[1024], path[1280], record[102] = {0};
   const char *home = config_default_dir();
   if (!home || (size_t)snprintf(dir, sizeof(dir), "%s/.vault", home) >= sizeof(dir) ||
       platform_mkdir_p(dir, 0700) != 0 ||
       (size_t)snprintf(path, sizeof(path), "%s/.postgres-luks.lock", dir) >= sizeof(path))
      return -1;
   int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
   struct stat st;
   if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
       (st.st_mode & 0077) != 0 || flock(fd, LOCK_EX) != 0)
   {
      if (fd >= 0)
         close(fd);
      return -1;
   }
   int rc = -1;
   vault_status_t status =
       vault_service_get_server_principal("postgres", "luks", record, sizeof(record));
   if (status == VAULT_NO_ENTRY && initialize)
   {
      if (vault_crypto_random(out, 32) != 0)
         goto done;
      memcpy(record, volume, 36);
      record[36] = ':';
      for (size_t i = 0; i < 32; i++)
         snprintf(record + 37 + i * 2, 3, "%02x", out[i]);
      if (vault_service_set_server("postgres", "luks", record) != VAULT_OK)
         goto done;
      status = VAULT_OK;
   }
   if (status != VAULT_OK || strlen(record) != 101 || record[36] != ':' ||
       memcmp(volume, record, 36) != 0)
      goto done;
   for (size_t i = 0; i < 32; i++)
   {
      unsigned byte = 0;
      for (size_t j = 0; j < 2; j++)
      {
         char c = record[37 + i * 2 + j];
         if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            goto done;
         byte = byte * 16 + (unsigned)(c <= '9' ? c - '0' : c - 'a' + 10);
      }
      out[i] = (unsigned char)byte;
   }
   rc = 0;
done:
   OPENSSL_cleanse(record, sizeof(record));
   if (rc != 0)
      OPENSSL_cleanse(out, 32);
   close(fd);
   return rc;
}

int vault_env_postgres_resource(void)
{
#if defined(__linux__)
   char path[64], executable[4096];
   snprintf(path, sizeof(path), "/proc/%ld/exe", (long)getppid());
   ssize_t n = readlink(path, executable, sizeof(executable) - 1);
   if (n <= 0 || (size_t)n >= sizeof(executable))
      return -1;
   executable[n] = '\0';
   struct rlimit no_core = {0, 0};
   if (!installed_module_path_ok(executable, "aimee-module-postgres"))
   {
      fprintf(stderr, "postgres Vault: unauthorized resource caller\n");
      return -1;
   }
   if (setrlimit(RLIMIT_CORE, &no_core) != 0 || prctl(PR_SET_DUMPABLE, 0) != 0 ||
       /* The core host has large sparse static arenas unrelated to Vault. Lock
        * pages on fault so this one-shot protects every secret allocation
        * without materializing those unused arenas. */
       mlockall(MCL_CURRENT | MCL_FUTURE | MCL_ONFAULT) != 0)
   {
      fprintf(stderr, "postgres Vault: protected memory unavailable (%s)\n", strerror(errno));
      return -1;
   }
   /* Fixed binary request: initialize byte + canonical UUID, followed by EOF.
    * Fixed binary response: exactly 32 bytes. No JSON/stdio secret copies. */
   unsigned char request[38] = {0}, key[32] = {0};
   size_t len = fread(request, 1, sizeof(request), stdin);
   int rc = -1;
   if (len == 37 && feof(stdin) && request[0] <= 1 &&
       vault_postgres_key((char *)request + 1, request[0], key) == 0)
   {
      ssize_t written;
      do
         written = write(STDOUT_FILENO, key, sizeof(key));
      while (written < 0 && errno == EINTR);
      rc = written == sizeof(key) ? 0 : -1;
   }
   /* Separate fixed read-only operations for SQL pools. These cannot read the
    * LUKS slot or arbitrary credentials and retain the same parent attestation. */
   if (len == 1 && feof(stdin) && (request[0] == 2 || request[0] == 3))
   {
      char dsn[ENV_SECRET_VALUE_MAX] = {0};
      const char *name = request[0] == 2 ? "AIMEE_STORE_URL" : "AIMEE_STORE_MIGRATION_URL";
      if (vault_service_get_server_principal(ENV_AGENT, name, dsn, sizeof(dsn)) == VAULT_OK &&
          dsn[0])
      {
         size_t count = strlen(dsn);
         ssize_t written;
         do
            written = write(STDOUT_FILENO, dsn, count);
         while (written < 0 && errno == EINTR);
         rc = written == (ssize_t)count ? 0 : -1;
      }
      OPENSSL_cleanse(dsn, sizeof(dsn));
   }
   OPENSSL_cleanse(key, sizeof(key));
   OPENSSL_cleanse(request, sizeof(request));
   return rc;
#else
   return -1;
#endif
}
