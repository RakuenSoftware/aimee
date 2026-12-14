#ifndef AIMEE_VAULT_CONTENT_PRIVACY_H
#define AIMEE_VAULT_CONTENT_PRIVACY_H
#include <stddef.h>
#include <stdint.h>
/* Trusted host intake only. Locators convey no read/use authority and are not
 * Native protected-source proofs. No plaintext is sent to a module bus. */
int vault_content_privacy_ready(void);
int vault_content_protect_text(const char *text, char **safe);
int vault_content_protect_json(const char *json, char **safe);
/* Resolve [[vault:v1:...]] locators back to plaintext only for the
 * authenticated owner principal that stored them. Returns 0 with *resolved=NULL
 * when nothing resolved or the caller is not the owner. */
int vault_content_resolve_text(const char *text, char **resolved);
int vault_content_resolve_json(const char *json, char **resolved);
/* Internal vault private-content lookup (live entries only, owner-scoped). */
int vault_store_get_private_content(const char *principal, const uint8_t server_kek[32],
                                    const char *id, char *out, size_t out_len);
int vault_service_get_private_content(const char *principal, const char *id, char *out,
                                      size_t out_len);
/* Store-owned, fixed-purpose key; no caller-controlled credential locator. */
int vault_store_content_index_key(const uint8_t *server_kek, char *out, size_t cap);
#endif
