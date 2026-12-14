#ifndef DEC_VAULT_SERVICE_H
#define DEC_VAULT_SERVICE_H 1

#include <stddef.h>
#include <stdint.h>
#include "vault_principal.h" /* attested_transport_t */
#include "vault_store.h"     /* vault_store_entry_t */

/* vault_service: the credential-vault business logic — gating + unlock/set/get/
 * list/delete — sitting between the thin server route handlers / delegate
 * use-path and the crypto/cache/store primitives (WP-C.1). Kept free of cJSON
 * and connection I/O so the security gates (fail-closed on un-attested or locked
 * vaults, locked-vs-missing per D15) are unit-testable directly.
 *
 * The PRINCIPAL is the only identity key — supplied by the caller from the
 * attested conn (WP-C.0), never a client-controlled value. */

typedef enum
{
   VAULT_OK = 0,
   VAULT_NO_ENTRY,       /* no such credential — caller falls back to env/agents.json (D15) */
   VAULT_ERR_UNATTESTED, /* empty principal / un-attested conn — refuse (no uid:0) */
   VAULT_ERR_TRANSPORT,  /* operation not permitted on this transport (e.g. root-key over TCP) */
   VAULT_ERR_LOCKED,     /* entry exists but the KEK is not cached/expired — HARD error (D15) */
   VAULT_ERR_BADARG,     /* missing/oversize argument */
   VAULT_ERR_CRYPTO,     /* KDF/decrypt/entropy failure — fail closed */
   VAULT_ERR_IO,         /* vault file read/write failure */
   VAULT_ERR_UNSUPPORTED_OP,      /* op not supported by the active store backend (e.g. the
                                     server-autonomous dual-wrap ops on the kb pg backend) */
   VAULT_ERR_SEALED,              /* the custody provider is SEALED — the server KEK is
                                     unavailable until an out-of-band unseal (P7 §3). Only an
                                     external-anchor custody returns this; the file provider
                                     (server profile) never seals, so never yields it. */
   VAULT_ERR_GENERATION_MISMATCH, /* expected immutable generation no longer exists */
   VAULT_ERR_RETIRED,             /* immutable slot permanently retired, no value */
} vault_status_t;

/* A short human-readable label for a status (for error responses/logging). */
const char *vault_status_str(vault_status_t s);

/* Audit hook: a sink notified after each credential-access op with NON-SECRET
 * fields only — the operation ("vault.get" / "vault.get_server" / "vault.set" /
 * "vault.delete" / "vault.unlock"), the principal (WHO — VAULT_SERVER_PRINCIPAL
 * for the server's own autonomous reads), the (agent, cred) identity (WHICH
 * credential — never its value), the transport, and the outcome status. The
 * secret plaintext is NEVER passed. This is the security audit trail for "who
 * read/mutated which credential, over what channel, with what outcome" — the
 * denials (locked/unattested/wrong-transport) are as important as the successes.
 *
 * Installed once at startup by a server-only bridge that forwards to the
 * audit/event-bus ledger; vault_service itself has NO event-bus dependency, so it
 * stays linkable into every binary (the bus is D7-confined to aimee-server). NULL
 * by default — an offline CLI/test context with no bridge simply records nothing.
 * Set once before serving; not re-entrant with concurrent installs. */
typedef void (*vault_audit_hook_fn)(const char *op, const char *principal, const char *agent,
                                    const char *cred, attested_transport_t transport,
                                    vault_status_t status);
void vault_service_set_audit_hook(vault_audit_hook_fn fn);

/* Unlock the `uid:` vault: derive the KEK from the client root key + the
 * principal's stored salt and cache it (TTL'd). Requires an attested UDS peer
 * (ATTEST_UDS_PEERCRED) with a non-empty principal and a 32-byte root key — a
 * root key over any other transport is refused (VAULT_ERR_TRANSPORT). The caller
 * must OPENSSL_cleanse `root_key`. (The webuser: KEK is derived from the login
 * password at requireAuth in WP-C.2, not here.) */
vault_status_t vault_service_unlock(const char *principal, attested_transport_t transport,
                                    const uint8_t *root_key, size_t root_key_len, long now_epoch);

/* Unlock the `webuser:` vault (WP-C.2): derive the KEK from the login password
 * via scrypt and cache it. Requires an ATTEST_WEBCHAT_TRUSTED principal (the
 * webchat backend's root-UDS-gated assertion) with a non-empty principal and
 * password — refused on any other transport (VAULT_ERR_TRANSPORT). The caller
 * must OPENSSL_cleanse `password`. */
vault_status_t vault_service_unlock_password(const char *principal, attested_transport_t transport,
                                             const uint8_t *password, size_t password_len,
                                             long now_epoch);

/* Re-wrap a webuser vault on a login-password change (WP-C.2): derive the old +
 * new KEKs (scrypt over the principal's stored salt) and re-wrap every DEK; the
 * stored credentials are NOT re-encrypted. On success the new KEK is cached (the
 * vault stays unlocked under the new password). Requires ATTEST_WEBCHAT_TRUSTED.
 * Fail-closed: a wrong old password (KEK can't unwrap) leaves the vault
 * untouched. The caller OPENSSL_cleanse's both passwords. */
vault_status_t vault_service_rekey_password(const char *principal, attested_transport_t transport,
                                            const uint8_t *old_password, size_t old_len,
                                            const uint8_t *new_password, size_t new_len,
                                            long now_epoch);

/* Store `secret` for (agent, cred) under the principal's cached KEK. Requires an
 * unlocked vault (VAULT_ERR_LOCKED otherwise). */
vault_status_t vault_service_set(const char *principal, const char *agent, const char *cred,
                                 const char *secret, long now_epoch);

/* The SERVER-owned principal (WP-C.4): a vault whose KEK is the server master key
 * (vault_server_key), needing no client root key / login / unlock. This is where
 * delegate credentials pushed from a remote (TCP) thin client live, so the server
 * can read them autonomously over any transport. Encrypted at rest like any other
 * vault; the server-key trust boundary applies (see vault_server_key.h).
 *
 * TENANCY: this is the one deployment-wide namespace. PAM/UDS/TLS principals are
 * actors used for authentication, authorization, and audit; they never select a
 * credential namespace. */
#define VAULT_SERVER_PRINCIPAL "server"

/* Store `secret` for (agent, cred) under the server principal, encrypted under the
 * server master KEK. No unlock required — usable from a TCP client. Returns
 * VAULT_OK, or VAULT_ERR_CRYPTO/IO on a fail-closed error. */
vault_status_t vault_service_set_server(const char *agent, const char *cred, const char *secret);
/* Atomic server-credential update; all fields commit together or none do. NULL
 * values remove fields. Unsupported storage refuses without sequential fallback. */
vault_status_t vault_service_write_server_batch(const char *agent,
                                                const vault_store_write_t *writes, size_t count);

/* Read (agent, cred) from the server principal's vault under the server master KEK
 * — no client, no unlock. VAULT_OK (plaintext written), VAULT_NO_ENTRY (no file or
 * no such entry), or VAULT_ERR_* (fail closed). `out` is cleansed on non-OK. */
/* Does the SERVER principal hold (agent, cred)? 1 if present, 0 otherwise.
 *
 * PRESENCE, not access: no KEK is derived, nothing is decrypted, no plaintext is
 * produced, and NO AUDIT ROW IS EMITTED. That last part is the point. Routing asks
 * "is this agent usable?" on every agent, on every /v1/agent/list -- and answering
 * it through vault_service_get_server_principal() made a read-only availability
 * probe look identical, in the audit ledger, to a real credential access. Measured
 * on CT 403: 50 requests to /v1/agent/list produced exactly 50 vault.get_server
 * rows, and the ledger had accumulated 3669 of them. Those rows are the key
 * operators correlate a credential incident by; filling them with probe traffic
 * costs the ledger its meaning.
 *
 * Use this to decide availability. Use vault_service_get_server_principal() when
 * you actually intend to USE the credential -- that one audits, correctly. */
int vault_service_has_server_principal(const char *agent, const char *cred);

/* Resolve all requested fields from one immutable server-credential snapshot.
 * Missing fields have present=0; any failure clears every output. A backend
 * without snapshot support returns VAULT_ERR_UNSUPPORTED_OP, never torn pairs. */
vault_status_t vault_service_read_server_snapshot(const char *agent, vault_store_read_t *reads,
                                                  size_t count);
vault_status_t vault_service_get_server_principal(const char *agent, const char *cred, char *out,
                                                  size_t out_len);

/* Store `secret` for (agent, cred) under `principal`, wrapped ONLY with the server
 * master KEK — NO user unlock required, yet read back autonomously via
 * vault_service_get_server_wrap. The write-side counterpart of that read: lets the
 * browser set a per-webuser credential the server must load without the user's
 * session KEK (e.g. a git SSH key), keeping the secret under the owner's own
 * principal (not the shared "server" namespace). The principal's vault file is
 * created if absent. VAULT_OK, or VAULT_ERR_BADARG/CRYPTO/IO (fail closed). */
vault_status_t vault_service_set_server_wrap(const char *principal, const char *agent,
                                             const char *cred, const char *secret);

/* Trusted host facade: derive principal from actual verified transport, never
 * request JSON. Creates/reconciles only; returns NO plaintext or value hash.
 * Optional provider support is mandatory. Existing mutable setters are unchanged.
 * Slot names should be opaque IDs if their labels would disclose private data. */
vault_create_once_result_t
vault_service_create_server_wrap_once(const char *principal, const char *agent, const char *cred,
                                      const char *secret, char *generation,
                                      size_t generation_capacity);
/* Trusted bounded-use callback only: no CLI/model route and no read capability
 * implied by a locator. Caller must authenticate/authorize principal and purpose.
 * A missing/deleted incarnation is a hard generation refusal, not the legacy
 * VAULT_NO_ENTRY/environment-fallback result.
 * Exact generation and authenticated marker are checked before invoking use;
 * the temporary plaintext is cleansed afterward. Snapshot use is not a durable
 * external guard spanning later effects. Callback must not retain secret bytes.
 * It is invoked at most once: its failure may follow consumption or effects;
 * an error is NOT proof of non-use and must never cause automatic replay. */
typedef int (*vault_secret_use_fn)(const char *secret, size_t length, void *context);
vault_status_t vault_service_use_server_wrap_generation(const char *principal, const char *agent,
                                                        const char *cred,
                                                        const char *expected_generation,
                                                        vault_secret_use_fn use, void *context);
/* Same trusted principal/purpose boundary, with a provider entry-retirement/
 * write fence held THROUGH the callback. No snapshot fallback. No raw output,
 * native authorization or seal-epoch authorization is implied. The callback
 * must be bounded synchronous work and MUST NOT call Vault/key/native APIs or
 * retain secret bytes. A non-OK return after callback entry is an unknown effect,
 * not permission to retry. Existing snapshot API above remains unchanged. */
vault_status_t vault_service_use_server_wrap_generation_fenced(const char *principal,
                                                               const char *agent, const char *cred,
                                                               const char *expected_generation,
                                                               vault_secret_use_fn use,
                                                               void *context);

/* Autonomous per-principal read via the server wrap of a dual-wrapped credential
 * (vault_service_set stores both a user-KEK and a server-KEK wrap). Resolves
 * (agent, cred) for ANY `principal` (e.g. a `webuser:` git credential) using the
 * server master KEK only — NO client unlock / KEK cache, so it works for
 * background and code-server git operations after the user's session KEK has
 * expired. VAULT_OK (plaintext written), VAULT_NO_ENTRY (no such cred, or a
 * legacy user-only entry — caller falls back), or VAULT_ERR_* (fail closed).
 * `out` is cleansed on non-OK. */
vault_status_t vault_service_get_server_wrap(const char *principal, const char *agent,
                                             const char *cred, char *out, size_t out_len);
vault_status_t vault_service_get_private_content(const char *principal, const char *id, char *out,
                                                 size_t out_len);

/* The use-path: resolve (agent, cred) for `principal` into `out`. Returns:
 *   VAULT_OK         + plaintext written;
 *   VAULT_NO_ENTRY   when there is no such credential (or no/blank principal) —
 *                    the caller falls back to env/agents.json;
 *   VAULT_ERR_LOCKED when the credential EXISTS but the vault is locked/expired
 *                    — a HARD error, never a silent downgrade (D15);
 *   VAULT_ERR_*      on a crypto/IO failure (fail closed).
 * `out` is cleansed on every non-OK return. */
vault_status_t vault_service_get(const char *principal, const char *agent, const char *cred,
                                 char *out, size_t out_len, long now_epoch);

/* List the principal's (agent, cred) pairs (no secrets). Returns VAULT_OK with
 * *count set, or an error. Does not require an unlocked vault. */
vault_status_t vault_service_list(const char *principal, vault_store_entry_t *out, int max,
                                  int *count);

/* Delete (agent, cred) from the principal's vault. Does not require unlock. */
vault_status_t vault_service_delete(const char *principal, const char *agent, const char *cred);

/* Lock the principal's vault: evict its cached KEK (the `vault lock` path). */
vault_status_t vault_service_lock(const char *principal);

/* The canonical credential name for an agent's primary key in the vault store
 * and in the delegate-credential cooldown pool (WP-C.3). */
#define VAULT_API_KEY_CRED "api_key"

/* WP-C.3 codex-oauth: a principal may vault their Codex OAuth token + account id
 * under these names; a vaulted token overrides the on-disk/session token. */
#define VAULT_CODEX_TOKEN_CRED   "codex_oauth_token"
#define VAULT_CODEX_ACCOUNT_CRED "codex_account_id"

/* Delegate use-path helper: read the environment's vaulted "api_key" credential
 * for `agent` and overwrite `api_key` (capacity api_key_len). `principal` is
 * retained for API compatibility but does not scope state. On any
 * non-OK status `api_key` is left UNTOUCHED (so a config/env key survives a
 * miss). Returns VAULT_OK (injected), VAULT_NO_ENTRY (use env), VAULT_ERR_LOCKED
 * (caller must fail the delegate), or an error. The transient plaintext lives
 * only inside this call and is OPENSSL_cleanse'd. */
vault_status_t vault_service_inject_api_key(const char *principal, const char *agent, char *api_key,
                                            size_t api_key_len, long now_epoch);

/* Trusted attested-principal adapter only. Missing never attests erasure. */
vault_status_t vault_service_retire_server_wrap_generation(const char *principal, const char *agent,
                                                           const char *cred,
                                                           const char *expected_generation);
/* Trusted attested-principal adapter only; authorize permanent SLOT closure.
 * Absence is closed durably rather than reported as erasure of a known value.
 * Never infers caller permission or exposes plaintext. No CLI/model route. */
vault_status_t vault_service_close_server_wrap_slot_once(const char *principal, const char *agent,
                                                         const char *cred, char *closed_generation,
                                                         size_t generation_capacity);
#endif /* DEC_VAULT_SERVICE_H */
