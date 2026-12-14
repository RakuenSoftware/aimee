/* vault_service.c: credential-vault business logic + gating (WP-C.1). Bridges the
 * thin route handlers / delegate use-path to the crypto/cache/store primitives.
 * Free of cJSON + connection I/O so the security gates are unit-testable. See
 * vault_service.h. */
#include "vault_service.h"
#include "vault_content_privacy.h"
#include "vault_crypto.h"
#include "vault_kek_cache.h"
#include "vault_server_key.h"
#include "vault_store.h"
#include "vault_internal.h"
#include "log.h"
#include <openssl/crypto.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define VAULT_LEGACY_MIGRATE_MAX_ENTRIES 256
#define VAULT_LEGACY_SECRET_MAX          (64 * 1024)

const char *vault_status_str(vault_status_t s)
{
   switch (s)
   {
   case VAULT_OK:
      return "ok";
   case VAULT_NO_ENTRY:
      return "no_entry";
   case VAULT_ERR_UNATTESTED:
      return "unattested";
   case VAULT_ERR_TRANSPORT:
      return "transport_not_allowed";
   case VAULT_ERR_LOCKED:
      return "locked";
   case VAULT_ERR_BADARG:
      return "bad_argument";
   case VAULT_ERR_CRYPTO:
      return "crypto_error";
   case VAULT_ERR_IO:
      return "io_error";
   case VAULT_ERR_UNSUPPORTED_OP:
      return "unsupported_op";
   case VAULT_ERR_SEALED:
      return "sealed";
   case VAULT_ERR_GENERATION_MISMATCH:
      return "generation_mismatch";
   case VAULT_ERR_RETIRED:
      return "retired";
   }
   return "error";
}

/* The credential-access audit sink, installed once at startup (NULL = no audit).
 * A plain function pointer: set before serving begins, read on every access op;
 * no concurrent install path exists. */
static vault_audit_hook_fn g_audit_hook = NULL;

void vault_service_set_audit_hook(vault_audit_hook_fn fn)
{
   g_audit_hook = fn;
}

/* Notify the audit hook (if installed) of an access op's outcome, then return
 * `st` so a call site reads `return vaudit("vault.get", ..., st);` in one line.
 * Only NON-SECRET identity + outcome cross this boundary — never the plaintext.
 * agent/cred are "" for whole-vault ops (unlock). */
static vault_status_t vaudit(const char *op, const char *principal, const char *agent,
                             const char *cred, attested_transport_t transport, vault_status_t st)
{
   vault_audit_hook_fn h = g_audit_hook;
   if (h)
      h(op, principal ? principal : "", agent ? agent : "", cred ? cred : "", transport, st);
   return st;
}

/* Add the server wrap to any user-only credentials for `principal` using the live
 * user KEK (WP-C.4 dual-access backfill). Best-effort; logs on failure. */
static void vault_service_backfill_server_wraps(const char *principal,
                                                const uint8_t user_kek[VAULT_KEK_LEN])
{
   uint8_t server_kek[VAULT_KEK_LEN];
   if (vault_server_kek(server_kek) != 0)
      return;
   if (vault_store_add_server_wraps(principal, user_kek, server_kek) != 0)
      LOG_WARN("vault", "server-wrap backfill failed (creds remain user-only until next unlock)");
   OPENSSL_cleanse(server_kek, sizeof(server_kek));
}

/* The autonomous server use-path: decrypt (agent, cred) via the server wrap, no
 * client unlock / KEK cache. Returns VAULT_OK (plaintext written), VAULT_NO_ENTRY
 * (no such cred, or a legacy user-only entry — caller falls back to the user KEK
 * path), or VAULT_ERR_* (fail closed). */
vault_status_t vault_service_get_server_wrap(const char *principal, const char *agent,
                                             const char *cred, char *out, size_t out_len)
{
   if (out && out_len)
      out[0] = '\0';
   if (!principal || !principal[0])
      return VAULT_NO_ENTRY;
   if (!agent || !cred || !out || !out_len)
      return VAULT_ERR_BADARG;
   uint8_t server_kek[VAULT_KEK_LEN];
   if (vault_server_kek(server_kek) != 0)
      return vaudit("vault.get_server", principal, agent, cred, ATTEST_NONE, VAULT_ERR_CRYPTO);
   int rc = vault_store_get_server(principal, server_kek, agent, cred, out, out_len);
   OPENSSL_cleanse(server_kek, sizeof(server_kek));
   if (rc == 0)
      return vaudit("vault.get_server", principal, agent, cred, ATTEST_NONE, VAULT_OK);
   if (rc == VAULT_STORE_NO_ENTRY)
      return vaudit("vault.get_server", principal, agent, cred, ATTEST_NONE, VAULT_NO_ENTRY);
   return vaudit("vault.get_server", principal, agent, cred, ATTEST_NONE,
                 VAULT_ERR_CRYPTO); /* decrypt/tamper — fail closed */
}

int vault_service_get_private_content(const char *principal, const char *id, char *out,
                                      size_t out_len)
{
   if (out && out_len)
      out[0] = '\0';
   if (!principal || !principal[0] || !id || !id[0] || !out || !out_len)
      return VAULT_ERR_BADARG;
   uint8_t server_kek[VAULT_KEK_LEN];
   if (vault_server_kek(server_kek) != 0)
      return vaudit("vault.get_private_content", principal, "private-content", id, ATTEST_NONE,
                    VAULT_ERR_CRYPTO);
   int rc = vault_store_get_private_content(principal, server_kek, id, out, out_len);
   OPENSSL_cleanse(server_kek, sizeof(server_kek));
   if (rc == 0)
      return vaudit("vault.get_private_content", principal, "private-content", id, ATTEST_NONE,
                    VAULT_OK);
   if (rc == VAULT_STORE_NO_ENTRY)
      return vaudit("vault.get_private_content", principal, "private-content", id, ATTEST_NONE,
                    VAULT_NO_ENTRY);
   if (rc == VAULT_STORE_RETIRED)
      return vaudit("vault.get_private_content", principal, "private-content", id, ATTEST_NONE,
                    VAULT_ERR_RETIRED);
   return vaudit("vault.get_private_content", principal, "private-content", id, ATTEST_NONE,
                 VAULT_ERR_CRYPTO);
}

int vault_service_has_server_principal(const char *agent, const char *cred)
{
   if (!agent || !cred)
      return 0;
   /* vault_store_has_entry reads the store index only -- see vault_store.h: "no
    * decryption". Deliberately no vaudit() here: nothing was accessed. */
   return vault_store_has_entry(VAULT_SERVER_PRINCIPAL, agent, cred) == 1;
}

/* Read (agent, cred) from the SERVER principal's vault under the server master KEK
 * — no client, no unlock. VAULT_OK / VAULT_NO_ENTRY (no file or no entry) /
 * VAULT_ERR_* (fail closed). */
vault_status_t vault_service_read_server_snapshot(const char *agent, vault_store_read_t *reads,
                                                  size_t count)
{
   if (!reads || !count || count > 16)
      return VAULT_ERR_BADARG;
   int valid = agent && agent[0];
   for (size_t i = 0; i < count; i++)
   {
      reads[i].present = 0;
      if (reads[i].value && reads[i].capacity)
         OPENSSL_cleanse(reads[i].value, reads[i].capacity);
      else
         valid = 0;
      if (!reads[i].credential || !reads[i].credential[0])
         valid = 0;
   }
   if (!valid)
      return VAULT_ERR_BADARG;
   uint8_t kek[VAULT_KEK_LEN];
   if (vault_server_kek(kek) != 0)
   {
      OPENSSL_cleanse(kek, sizeof kek);
      return VAULT_ERR_CRYPTO;
   }
   int rc = vault_store_read_snapshot(VAULT_SERVER_PRINCIPAL, kek, agent, reads, count);
   OPENSSL_cleanse(kek, sizeof(kek));
   vault_status_t status = rc == 0                                  ? VAULT_OK
                           : rc == VAULT_STORE_SNAPSHOT_UNSUPPORTED ? VAULT_ERR_UNSUPPORTED_OP
                                                                    : VAULT_ERR_CRYPTO;
   for (size_t i = 0; i < count; i++)
      (void)vaudit("vault.get_server", VAULT_SERVER_PRINCIPAL, agent, reads[i].credential,
                   ATTEST_NONE, status == VAULT_OK && !reads[i].present ? VAULT_NO_ENTRY : status);
   return status;
}

vault_status_t vault_service_get_server_principal(const char *agent, const char *cred, char *out,
                                                  size_t out_len)
{
   if (out && out_len)
      out[0] = '\0';
   if (!agent || !cred || !out || !out_len)
      return VAULT_ERR_BADARG;
   uint8_t kek[VAULT_KEK_LEN];
   if (vault_server_kek(kek) != 0)
      return vaudit("vault.get_server", VAULT_SERVER_PRINCIPAL, agent, cred, ATTEST_NONE,
                    VAULT_ERR_CRYPTO);
   int rc = vault_store_get(VAULT_SERVER_PRINCIPAL, kek, agent, cred, out, out_len);
   OPENSSL_cleanse(kek, sizeof(kek));
   if (rc == 0)
      return vaudit("vault.get_server", VAULT_SERVER_PRINCIPAL, agent, cred, ATTEST_NONE, VAULT_OK);
   if (rc == VAULT_STORE_NO_ENTRY)
      return vaudit("vault.get_server", VAULT_SERVER_PRINCIPAL, agent, cred, ATTEST_NONE,
                    VAULT_NO_ENTRY);
   return vaudit("vault.get_server", VAULT_SERVER_PRINCIPAL, agent, cred, ATTEST_NONE,
                 VAULT_ERR_CRYPTO); /* decrypt/tamper — fail closed */
}

vault_status_t vault_service_set_server(const char *agent, const char *cred, const char *secret)
{
   if (!agent || !agent[0] || !cred || !cred[0] || !secret)
      return VAULT_ERR_BADARG;
   uint8_t kek[VAULT_KEK_LEN];
   if (vault_server_kek(kek) != 0)
      return VAULT_ERR_CRYPTO; /* fail-closed: no server KEK -> never store plaintext */

   /* The vault file must exist before set; create it (the stored salt is unused
    * for the server KEK, which is derived from the master key, not salt+root). */
   uint8_t salt[VAULT_SALT_LEN];
   vault_status_t st;
   if (vault_store_get_or_create_salt(VAULT_SERVER_PRINCIPAL, salt) != 0)
      st = VAULT_ERR_IO;
   else
      st = vault_store_set(VAULT_SERVER_PRINCIPAL, kek, agent, cred, secret) == 0 ? VAULT_OK
                                                                                  : VAULT_ERR_IO;
   OPENSSL_cleanse(kek, sizeof(kek));
   OPENSSL_cleanse(salt, sizeof(salt));
   return st;
}

vault_status_t vault_service_write_server_batch(const char *agent,
                                                const vault_store_write_t *writes, size_t count)
{
   if (!agent || !agent[0] || !writes || !count || count > 16)
      return VAULT_ERR_BADARG;
   for (size_t i = 0; i < count; i++)
   {
      if (!writes[i].credential || !writes[i].credential[0])
         return VAULT_ERR_BADARG;
      for (size_t j = 0; j < i; j++)
         if (!strcmp(writes[i].credential, writes[j].credential))
            return VAULT_ERR_BADARG;
   }
   uint8_t kek[VAULT_KEK_LEN] = {0}, salt[VAULT_SALT_LEN] = {0};
   vault_status_t status = VAULT_ERR_CRYPTO;
   if (vault_server_kek(kek))
      goto done;
   status = VAULT_ERR_IO;
   if (vault_store_get_or_create_salt(VAULT_SERVER_PRINCIPAL, salt))
      goto done;
   int rc = vault_store_write_batch(VAULT_SERVER_PRINCIPAL, kek, agent, writes, count);
   status = !rc                                   ? VAULT_OK
            : rc == VAULT_STORE_BATCH_UNSUPPORTED ? VAULT_ERR_UNSUPPORTED_OP
                                                  : VAULT_ERR_IO;
done:
   OPENSSL_cleanse(kek, sizeof kek);
   OPENSSL_cleanse(salt, sizeof salt);
   for (size_t i = 0; i < count; i++)
      (void)vaudit(writes[i].secret ? "vault.set" : "vault.delete", VAULT_SERVER_PRINCIPAL, agent,
                   writes[i].credential, ATTEST_NONE, status);
   return status;
}

/* Import autonomous server-wrapped credentials from a historical actor vault.
 * The shared server namespace is authoritative: an existing entry is never
 * overwritten. Conflicting legacy values remain encrypted in their original
 * vault and are logged for explicit operator resolution. */
static void vault_service_migrate_legacy_principal(const char *principal)
{
   if (!principal || !principal[0] || strcmp(principal, VAULT_SERVER_PRINCIPAL) == 0)
      return;
   vault_store_entry_t entries[VAULT_LEGACY_MIGRATE_MAX_ENTRIES];
   int n = vault_store_list(principal, entries, VAULT_LEGACY_MIGRATE_MAX_ENTRIES);
   if (n < 0)
   {
      LOG_WARN("vault", "could not inventory legacy principal for shared-vault migration");
      return;
   }
   if (n == VAULT_LEGACY_MIGRATE_MAX_ENTRIES)
      LOG_WARN("vault", "legacy principal migration reached the credential inventory limit");

   char *legacy = malloc(VAULT_LEGACY_SECRET_MAX);
   char *shared = malloc(VAULT_LEGACY_SECRET_MAX);
   if (!legacy || !shared)
   {
      free(legacy);
      free(shared);
      return;
   }
   for (int i = 0; i < n; i++)
   {
      vault_status_t ls = vault_service_get_server_wrap(
          principal, entries[i].agent, entries[i].cred, legacy, VAULT_LEGACY_SECRET_MAX);
      if (ls != VAULT_OK)
         continue; /* protected/retired entries refuse raw get; never migrate
                    * their value or incarnation into the shared namespace. */
      vault_status_t ss = vault_service_get_server_principal(entries[i].agent, entries[i].cred,
                                                             shared, VAULT_LEGACY_SECRET_MAX);
      if (ss == VAULT_NO_ENTRY)
      {
         if (vault_service_set_server(entries[i].agent, entries[i].cred, legacy) == VAULT_OK)
            LOG_INFO("vault", "migrated legacy credential into shared environment vault");
         else
            LOG_WARN("vault", "failed to migrate legacy credential into shared vault");
      }
      else if (ss == VAULT_OK && strcmp(shared, legacy) != 0)
         LOG_WARN("vault",
                  "legacy credential conflicts with shared environment vault; shared value kept "
                  "for agent=%s cred=%s",
                  entries[i].agent, entries[i].cred);
      OPENSSL_cleanse(legacy, VAULT_LEGACY_SECRET_MAX);
      OPENSSL_cleanse(shared, VAULT_LEGACY_SECRET_MAX);
   }
   OPENSSL_cleanse(legacy, VAULT_LEGACY_SECRET_MAX);
   OPENSSL_cleanse(shared, VAULT_LEGACY_SECRET_MAX);
   free(legacy);
   free(shared);
}

vault_create_once_result_t
vault_service_create_server_wrap_once(const char *principal, const char *agent, const char *cred,
                                      const char *secret, char *generation,
                                      size_t generation_capacity)
{
   if (generation && generation_capacity)
      OPENSSL_cleanse(generation, generation_capacity);
   if (!generation || generation_capacity < VAULT_IMMUTABLE_GENERATION_CAP || !principal ||
       !principal[0] || !agent || !agent[0] || !cred || !cred[0] || !secret)
      return VAULT_CREATE_ONCE_BADARG;
   if (!strcmp(principal, VAULT_SERVER_PRINCIPAL))
      return VAULT_CREATE_ONCE_UNSUPPORTED;
   uint8_t server_kek[VAULT_KEK_LEN];
   vault_create_once_result_t result;
   if (vault_server_kek(server_kek))
      result = VAULT_CREATE_ONCE_CRYPTO;
   else
      result = vault_store_create_server_once(principal, server_kek, agent, cred, secret,
                                              generation, generation_capacity);
   OPENSSL_cleanse(server_kek, sizeof(server_kek));
   const char *op = result == VAULT_CREATE_ONCE_CREATED    ? "vault.create_server_once.created"
                    : result == VAULT_CREATE_ONCE_REPLAY   ? "vault.create_server_once.replay"
                    : result == VAULT_CREATE_ONCE_CONFLICT ? "vault.create_server_once.conflict"
                    : result == VAULT_CREATE_ONCE_RETIRED  ? "vault.create_server_once.retired"
                                                           : "vault.create_server_once.refused";
   vault_status_t status = result == VAULT_CREATE_ONCE_CREATED || result == VAULT_CREATE_ONCE_REPLAY
                               ? VAULT_OK
                           : result == VAULT_CREATE_ONCE_RETIRED     ? VAULT_ERR_RETIRED
                           : result == VAULT_CREATE_ONCE_UNSUPPORTED ? VAULT_ERR_UNSUPPORTED_OP
                           : result == VAULT_CREATE_ONCE_CRYPTO      ? VAULT_ERR_CRYPTO
                           : result == VAULT_CREATE_ONCE_IO          ? VAULT_ERR_IO
                                                                     : VAULT_ERR_BADARG;
   (void)vaudit(op, principal, agent, cred, ATTEST_NONE, status);
   return result;
}

vault_status_t vault_service_use_server_wrap_generation(const char *principal, const char *agent,
                                                        const char *cred,
                                                        const char *expected_generation,
                                                        vault_secret_use_fn use, void *context)
{
   if (!principal || !principal[0] || !agent || !cred || !expected_generation || !use)
      return VAULT_ERR_BADARG;
   if (!strcmp(principal, VAULT_SERVER_PRINCIPAL))
      return VAULT_ERR_UNSUPPORTED_OP;
   enum
   {
      CAPACITY = 64 * 1024 + 1
   };
   char *secret = calloc(1, CAPACITY);
   if (!secret)
      return VAULT_ERR_IO;
   uint8_t kek[VAULT_KEK_LEN];
   vault_status_t status = VAULT_ERR_CRYPTO;
   if (!vault_server_kek(kek))
   {
      int rc = vault_store_get_server_generation(principal, kek, agent, cred, expected_generation,
                                                 secret, CAPACITY);
      status = rc == VAULT_STORE_GENERATION_UNSUPPORTED ? VAULT_ERR_UNSUPPORTED_OP
               : rc == VAULT_STORE_RETIRED              ? VAULT_ERR_RETIRED
               : rc == VAULT_STORE_GENERATION_MISMATCH  ? VAULT_ERR_GENERATION_MISMATCH
               : rc == VAULT_STORE_NO_ENTRY             ? VAULT_ERR_GENERATION_MISMATCH
               : rc                                     ? VAULT_ERR_CRYPTO
               : use(secret, strlen(secret), context)   ? VAULT_ERR_IO
                                                        : VAULT_OK;
   }
   OPENSSL_cleanse(kek, sizeof(kek));
   OPENSSL_cleanse(secret, CAPACITY);
   free(secret);
   return vaudit("vault.use_server_generation", principal, agent, cred, ATTEST_NONE, status);
}

__attribute__((used, externally_visible, retain)) vault_status_t
vault_service_use_server_wrap_generation_fenced(const char *principal, const char *agent,
                                                const char *cred, const char *expected_generation,
                                                vault_secret_use_fn use, void *context)
{
   if (!principal || !principal[0] || !agent || !agent[0] || !cred || !cred[0] ||
       !expected_generation || !use || vault_fenced_use_callback_active() ||
       strnlen(principal, VAULT_PRINCIPAL_MAX) >= VAULT_PRINCIPAL_MAX ||
       strnlen(agent, sizeof(((vault_store_entry_t *)0)->agent)) >=
           sizeof(((vault_store_entry_t *)0)->agent) ||
       strnlen(cred, sizeof(((vault_store_entry_t *)0)->cred)) >=
           sizeof(((vault_store_entry_t *)0)->cred))
      return VAULT_ERR_BADARG;
   if (!strcmp(principal, VAULT_SERVER_PRINCIPAL))
      return VAULT_ERR_UNSUPPORTED_OP;
   int previous_cancel;
   if (pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &previous_cancel))
      return VAULT_ERR_IO;
   uint8_t kek[VAULT_KEK_LEN];
   vault_status_t status = VAULT_ERR_CRYPTO;
   if (!vault_server_kek(kek))
   {
      int rc = vault_store_use_server_generation_fenced(principal, kek, agent, cred,
                                                        expected_generation, use, context);
      status = rc == VAULT_STORE_GENERATION_UNSUPPORTED ? VAULT_ERR_UNSUPPORTED_OP
               : rc == VAULT_STORE_RETIRED              ? VAULT_ERR_RETIRED
               : rc == VAULT_STORE_GENERATION_MISMATCH || rc == VAULT_STORE_NO_ENTRY
                   ? VAULT_ERR_GENERATION_MISMATCH
               : rc == VAULT_STORE_USE_FAILED ? VAULT_ERR_IO
               : rc                           ? VAULT_ERR_CRYPTO
                                              : VAULT_OK;
   }
   OPENSSL_cleanse(kek, sizeof(kek));
   status =
       vaudit("vault.use_server_generation_fenced", principal, agent, cred, ATTEST_NONE, status);
   (void)pthread_setcancelstate(previous_cancel, NULL);
   return status;
}

vault_status_t vault_service_set_server_wrap(const char *principal, const char *agent,
                                             const char *cred, const char *secret)
{
   if (!principal || !principal[0] || !agent || !agent[0] || !cred || !cred[0] || !secret)
      return VAULT_ERR_BADARG;
   uint8_t server_kek[VAULT_KEK_LEN];
   if (vault_server_kek(server_kek) != 0)
      return VAULT_ERR_CRYPTO; /* fail-closed: no server KEK -> never store plaintext */

   /* The principal's vault file must exist before set; create it (with its salt)
    * so a webuser who has never unlocked can still have a server-wrapped cred
    * sealed. The salt is unused for the server wrap (server KEK derives from the
    * master key), but a later unlock uses this same salt to derive the user KEK. */
   uint8_t salt[VAULT_SALT_LEN];
   vault_status_t st;
   if (vault_store_get_or_create_salt(principal, salt) != 0)
      st = VAULT_ERR_IO;
   else
      st = vault_store_set_server(principal, server_kek, agent, cred, secret) == 0 ? VAULT_OK
                                                                                   : VAULT_ERR_IO;
   OPENSSL_cleanse(server_kek, sizeof(server_kek));
   OPENSSL_cleanse(salt, sizeof(salt));
   return st;
}

vault_status_t vault_service_unlock(const char *principal, attested_transport_t transport,
                                    const uint8_t *root_key, size_t root_key_len, long now_epoch)
{
   /* Fail-closed identity gate: a blank principal is an un-attested conn (or a
    * missed WP-C.0 hop) — never act as uid:0. */
   if (!principal || !principal[0])
      return VAULT_ERR_UNATTESTED;
   /* The CLI root-key push is UDS-only (a kernel-attested local peer). Refuse it
    * over TCP and refuse a webuser principal here (its KEK comes from scrypt at
    * login, WP-C.2). */
   if (transport != ATTEST_UDS_PEERCRED)
      return vaudit("vault.unlock", principal, "", "", transport, VAULT_ERR_TRANSPORT);
   if (!root_key || root_key_len != VAULT_ROOT_KEY_LEN)
      return VAULT_ERR_BADARG;

   uint8_t salt[VAULT_SALT_LEN];
   if (vault_store_get_or_create_salt(principal, salt) != 0)
      return VAULT_ERR_IO;

   uint8_t kek[VAULT_KEK_LEN];
   vault_status_t st = VAULT_OK;
   if (vault_kek_derive(root_key, root_key_len, salt, sizeof(salt), kek) != 0)
      st = VAULT_ERR_CRYPTO;
   else if (vault_store_unlock_check(principal, kek) != 0)
      st = VAULT_ERR_CRYPTO; /* wrong root key — caught by the key-check verifier */
   else if (vault_kek_cache_put(principal, kek, now_epoch) != 0)
      st = VAULT_ERR_LOCKED; /* cache full of live principals — reject, don't evict */

   /* WP-C.4 dual-access backfill: now that we hold the user KEK, add the server
    * wrap to any credentials written before dual-wrap so the server can decrypt
    * them autonomously. Best-effort — never fail the unlock on a backfill error. */
   if (st == VAULT_OK)
   {
      vault_service_backfill_server_wraps(principal, kek);
      vault_service_migrate_legacy_principal(principal);
   }

   OPENSSL_cleanse(kek, sizeof(kek));
   OPENSSL_cleanse(salt, sizeof(salt));
   if (st == VAULT_OK)
      LOG_INFO("vault", "unlocked principal (cred count managed per-op)");
   return vaudit("vault.unlock", principal, "", "", transport, st);
}

vault_status_t vault_service_unlock_password(const char *principal, attested_transport_t transport,
                                             const uint8_t *password, size_t password_len,
                                             long now_epoch)
{
   if (!principal || !principal[0])
      return VAULT_ERR_UNATTESTED;
   /* The password unlock is for the webchat-asserted webuser principal only,
    * honored under the root-owned UDS trust boundary (ATTEST_WEBCHAT_TRUSTED). A
    * uid:/TCP conn must use the root-key unlock instead. */
   if (transport != ATTEST_WEBCHAT_TRUSTED)
      return vaudit("vault.unlock", principal, "", "", transport, VAULT_ERR_TRANSPORT);
   if (!password || password_len == 0)
      return VAULT_ERR_BADARG;

   uint8_t salt[VAULT_SALT_LEN];
   if (vault_store_get_or_create_salt(principal, salt) != 0)
      return VAULT_ERR_IO;

   uint8_t kek[VAULT_KEK_LEN];
   vault_status_t st = VAULT_OK;
   if (vault_kek_derive_scrypt(password, password_len, salt, sizeof(salt), kek) != 0)
      st = VAULT_ERR_CRYPTO;
   else if (vault_store_unlock_check(principal, kek) != 0)
      st = VAULT_ERR_CRYPTO; /* wrong password — caught by the key-check verifier */
   else if (vault_kek_cache_put(principal, kek, now_epoch) != 0)
      st = VAULT_ERR_LOCKED;

   /* WP-C.4 dual-access backfill (see vault_service_unlock). */
   if (st == VAULT_OK)
   {
      vault_service_backfill_server_wraps(principal, kek);
      vault_service_migrate_legacy_principal(principal);
   }

   OPENSSL_cleanse(kek, sizeof(kek));
   OPENSSL_cleanse(salt, sizeof(salt));
   if (st == VAULT_OK)
      LOG_INFO("vault", "legacy actor vault unlocked and imported");
   return vaudit("vault.unlock", principal, "", "", transport, st);
}

vault_status_t vault_service_rekey_password(const char *principal, attested_transport_t transport,
                                            const uint8_t *old_password, size_t old_len,
                                            const uint8_t *new_password, size_t new_len,
                                            long now_epoch)
{
   if (!principal || !principal[0])
      return VAULT_ERR_UNATTESTED;
   if (transport != ATTEST_WEBCHAT_TRUSTED)
      return VAULT_ERR_TRANSPORT;
   if (!old_password || old_len == 0 || !new_password || new_len == 0)
      return VAULT_ERR_BADARG;

   /* Read-only: a rekey against a non-existent principal must fail closed, never
    * materialize a vault an attacker could then own.
    *
    * It must also not report success. The old password is verified BELOW, by
    * deriving from this salt — so returning VAULT_OK here would make
    * handle_vault_rekey answer {"status":"ok"} to a password change that
    * verified no old password and re-wrapped nothing. The shared environment
    * vault being independent of PAM passwords is a reason there is nothing to
    * rekey, not a reason to call a no-op a success. */
   uint8_t salt[VAULT_SALT_LEN];
   if (vault_store_salt_readonly(principal, salt) != 0)
      return VAULT_ERR_CRYPTO;

   uint8_t old_kek[VAULT_KEK_LEN], new_kek[VAULT_KEK_LEN];
   vault_status_t st = VAULT_OK;
   if (vault_kek_derive_scrypt(old_password, old_len, salt, sizeof(salt), old_kek) != 0 ||
       vault_kek_derive_scrypt(new_password, new_len, salt, sizeof(salt), new_kek) != 0)
      st = VAULT_ERR_CRYPTO;
   else if (vault_store_rekey(principal, old_kek, new_kek) != 0)
      st = VAULT_ERR_CRYPTO; /* wrong old password / tamper -> fail closed, vault untouched */
   else if (vault_kek_cache_put(principal, new_kek, now_epoch) != 0)
      st = VAULT_ERR_LOCKED; /* re-wrap succeeded but cache full; caller can re-unlock */

   OPENSSL_cleanse(old_kek, sizeof(old_kek));
   OPENSSL_cleanse(new_kek, sizeof(new_kek));
   OPENSSL_cleanse(salt, sizeof(salt));
   if (st == VAULT_OK)
      LOG_INFO("vault", "webuser vault re-keyed (password change)");
   return st;
}

vault_status_t vault_service_set(const char *principal, const char *agent, const char *cred,
                                 const char *secret, long now_epoch)
{
   if (!principal || !principal[0])
      return VAULT_ERR_UNATTESTED;
   if (!agent || !agent[0] || !cred || !cred[0] || !secret)
      return VAULT_ERR_BADARG;

   uint8_t kek[VAULT_KEK_LEN];
   if (vault_kek_cache_get(principal, now_epoch, kek) != 0)
      return vaudit("vault.set", principal, agent, cred, ATTEST_NONE,
                    VAULT_ERR_LOCKED); /* must unlock first */

   /* WP-C.4 dual-access: wrap the DEK under BOTH the user KEK and the server KEK
    * so the server can decrypt this credential autonomously after a restart.
    * Fail-closed if the server KEK is unavailable — never store a user-only cred
    * the server cannot later read (that is the bug this whole change fixes). */
   uint8_t server_kek[VAULT_KEK_LEN];
   vault_status_t st;
   if (vault_server_kek(server_kek) != 0)
      st = VAULT_ERR_CRYPTO;
   else
      st = vault_store_set_dual(principal, kek, server_kek, agent, cred, secret) == 0
               ? VAULT_OK
               : VAULT_ERR_IO;
   OPENSSL_cleanse(kek, sizeof(kek));
   OPENSSL_cleanse(server_kek, sizeof(server_kek));
   return vaudit("vault.set", principal, agent, cred, ATTEST_NONE, st);
}

vault_status_t vault_service_get(const char *principal, const char *agent, const char *cred,
                                 char *out, size_t out_len, long now_epoch)
{
   if (out && out_len)
      out[0] = '\0';
   /* No attested principal => no vault for this caller; fall back silently. */
   if (!principal || !principal[0])
      return VAULT_NO_ENTRY;
   if (!agent || !cred || !out || !out_len)
      return VAULT_ERR_BADARG;

   /* Distinguish "no such credential" (fall back to env, D15) from "exists but
    * locked" (hard error). Check existence WITHOUT the KEK first. */
   if (!vault_store_has_entry(principal, agent, cred))
      return VAULT_NO_ENTRY;

   uint8_t kek[VAULT_KEK_LEN];
   if (vault_kek_cache_get(principal, now_epoch, kek) != 0)
   {
      /* The credential is vaulted but the KEK is gone (locked / TTL expired):
       * fail closed — never silently downgrade to an env credential. */
      LOG_WARN("vault", "credential present but vault locked for agent=%s cred=%s", agent, cred);
      return vaudit("vault.get", principal, agent, cred, ATTEST_NONE, VAULT_ERR_LOCKED);
   }

   int rc = vault_store_get(principal, kek, agent, cred, out, out_len);
   OPENSSL_cleanse(kek, sizeof(kek));
   if (rc == 0)
      return vaudit("vault.get", principal, agent, cred, ATTEST_NONE, VAULT_OK);
   if (rc == VAULT_STORE_NO_ENTRY)
      return vaudit("vault.get", principal, agent, cred, ATTEST_NONE,
                    VAULT_NO_ENTRY); /* raced with a delete */
   return vaudit("vault.get", principal, agent, cred, ATTEST_NONE,
                 VAULT_ERR_CRYPTO); /* decrypt/tamper — fail closed */
}

vault_status_t vault_service_list(const char *principal, vault_store_entry_t *out, int max,
                                  int *count)
{
   if (count)
      *count = 0;
   if (!principal || !principal[0])
      return VAULT_ERR_UNATTESTED;
   int n = vault_store_list(principal, out, max);
   if (n < 0)
      return VAULT_ERR_IO;
   if (count)
      *count = n;
   return VAULT_OK;
}

vault_status_t vault_service_delete(const char *principal, const char *agent, const char *cred)
{
   if (!principal || !principal[0])
      return VAULT_ERR_UNATTESTED;
   if (!agent || !agent[0] || !cred || !cred[0])
      return VAULT_ERR_BADARG;
   vault_status_t st = vault_store_delete(principal, agent, cred) == 0 ? VAULT_OK : VAULT_ERR_IO;
   return vaudit("vault.delete", principal, agent, cred, ATTEST_NONE, st);
}

vault_status_t vault_service_lock(const char *principal)
{
   if (!principal || !principal[0])
      return VAULT_ERR_UNATTESTED;
   vault_kek_cache_evict(principal);
   return VAULT_OK;
}

vault_status_t vault_service_inject_api_key(const char *principal, const char *agent, char *api_key,
                                            size_t api_key_len, long now_epoch)
{
   if (!api_key || !api_key_len)
      return VAULT_ERR_BADARG;
   char *tmp = malloc(api_key_len);
   if (!tmp)
      return VAULT_ERR_IO;
   (void)principal;
   (void)now_epoch;
   /* One environment has one credential namespace. Actor identity is audit and
    * authorization metadata and never selects a provider key. */
   vault_status_t st =
       vault_service_get_server_principal(agent, VAULT_API_KEY_CRED, tmp, api_key_len);
   if (st == VAULT_OK)
      snprintf(api_key, api_key_len, "%s", tmp); /* overwrite only on a real hit */
   OPENSSL_cleanse(tmp, api_key_len);
   free(tmp);
   return st;
}

__attribute__((used, externally_visible, retain)) vault_status_t
vault_service_retire_server_wrap_generation(const char *principal, const char *agent,
                                            const char *cred, const char *expected_generation)
{
   if (!principal || !principal[0])
      return VAULT_ERR_UNATTESTED;
   vault_retire_generation_result_t result =
       vault_store_retire_server_generation(principal, agent, cred, expected_generation);
   vault_status_t status =
       result == VAULT_RETIRE_GENERATION_CONFIRMED     ? VAULT_OK
       : result == VAULT_RETIRE_GENERATION_MISSING     ? VAULT_NO_ENTRY
       : result == VAULT_RETIRE_GENERATION_MISMATCH    ? VAULT_ERR_GENERATION_MISMATCH
       : result == VAULT_RETIRE_GENERATION_UNSUPPORTED ? VAULT_ERR_UNSUPPORTED_OP
       : result == VAULT_RETIRE_GENERATION_BADARG      ? VAULT_ERR_BADARG
                                                       : VAULT_ERR_IO;
   return vaudit("vault.retire_server_generation", principal, agent, cred, ATTEST_NONE, status);
}

__attribute__((used, externally_visible, retain)) vault_status_t
vault_service_close_server_wrap_slot_once(const char *principal, const char *agent,
                                          const char *cred, char *closed_generation,
                                          size_t generation_capacity)
{
   if (closed_generation && generation_capacity)
      closed_generation[0] = 0;
   if (!principal || !principal[0])
      return VAULT_ERR_UNATTESTED;
   vault_retire_generation_result_t result = vault_store_close_server_slot_once(
       principal, agent, cred, closed_generation, generation_capacity);
   vault_status_t status =
       result == VAULT_RETIRE_GENERATION_CONFIRMED     ? VAULT_OK
       : result == VAULT_RETIRE_GENERATION_MISMATCH    ? VAULT_ERR_GENERATION_MISMATCH
       : result == VAULT_RETIRE_GENERATION_UNSUPPORTED ? VAULT_ERR_UNSUPPORTED_OP
       : result == VAULT_RETIRE_GENERATION_BADARG      ? VAULT_ERR_BADARG
                                                       : VAULT_ERR_IO;
   return vaudit("vault.close_server_slot_once", principal, agent, cred, ATTEST_NONE, status);
}
