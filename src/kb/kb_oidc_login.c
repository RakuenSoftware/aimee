/* kb_oidc_login.c — OIDC relying-party core backed by ouroboros-connection oidc_login.h. */

#include "kb_oidc_login.h"

#include "kb_auth_oidc.h" /* kb_oidc_id_token_nonce */
#include "platform_random.h"
#include <ouroboros/connection/oidc_login.h>

#include <openssl/crypto.h> /* OPENSSL_cleanse */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(kb_oidc_login_config_t) == sizeof(ouro_oidc_login_config_t),
               "oidc_login_config layout");
_Static_assert(sizeof(kb_oidc_login_pending_t) == sizeof(ouro_oidc_login_pending_t),
               "oidc_login_pending layout");
_Static_assert(offsetof(kb_oidc_login_pending_t, target_server_id) ==
                   offsetof(ouro_oidc_login_pending_t, target_id),
               "oidc_login_pending target_id offset");
_Static_assert(offsetof(kb_oidc_login_pending_t, team_id) ==
                   offsetof(ouro_oidc_login_pending_t, scope_id),
               "oidc_login_pending scope_id offset");
_Static_assert(sizeof(kb_oidc_login_callback_t) == sizeof(ouro_oidc_login_callback_t),
               "oidc_login_callback layout");

int kb_oidc_login_config_valid(const kb_oidc_login_config_t *cfg)
{
   return ouro_oidc_login_config_valid((const ouro_oidc_login_config_t *)cfg);
}

kb_oidc_login_result_t kb_oidc_token_url_split(const char *url, char *host_out, size_t host_cap,
                                               char *path_out, size_t path_cap)
{
   return (kb_oidc_login_result_t)ouro_oidc_token_url_split(url, host_out, host_cap, path_out,
                                                            path_cap);
}

void kb_oidc_login_pending_clear(kb_oidc_login_pending_t *pending)
{
   ouro_oidc_login_pending_clear((ouro_oidc_login_pending_t *)pending);
}

void kb_oidc_login_callback_clear(kb_oidc_login_callback_t *cb)
{
   ouro_oidc_login_callback_clear((ouro_oidc_login_callback_t *)cb);
}

kb_oidc_login_result_t kb_oidc_login_callback_parse(const char *query_string,
                                                    kb_oidc_login_callback_t *out)
{
   return (kb_oidc_login_result_t)ouro_oidc_login_callback_parse(query_string,
                                                                 (ouro_oidc_login_callback_t *)out);
}

kb_oidc_login_result_t kb_oidc_login_start(const kb_oidc_login_config_t *cfg,
                                           const char *target_server_id, int64_t team_id,
                                           kb_oidc_login_pending_t *pending, char *url_out,
                                           size_t url_cap)
{
   if (url_out && url_cap)
      url_out[0] = '\0';
   if (pending)
      memset(pending, 0, sizeof(*pending));
   unsigned char rng_probe[32];
   if (platform_random_bytes(rng_probe, sizeof(rng_probe)) != 0)
   {
      OPENSSL_cleanse(rng_probe, sizeof(rng_probe));
      return KB_OIDC_LOGIN_UNAVAILABLE;
   }
   OPENSSL_cleanse(rng_probe, sizeof(rng_probe));
   return (kb_oidc_login_result_t)ouro_oidc_login_start(
       (const ouro_oidc_login_config_t *)cfg, target_server_id, team_id,
       (ouro_oidc_login_pending_t *)pending, url_out, url_cap);
}

kb_oidc_login_result_t kb_oidc_login_check_state(const kb_oidc_login_pending_t *pending,
                                                 const char *state_from_callback)
{
   return (kb_oidc_login_result_t)ouro_oidc_login_check_state(
       (const ouro_oidc_login_pending_t *)pending, state_from_callback);
}

kb_oidc_login_result_t kb_oidc_login_check_nonce(const kb_oidc_login_pending_t *pending,
                                                 const char *verified_id_token)
{
   if (!pending || !verified_id_token)
      return KB_OIDC_LOGIN_INVALID;
   if (strnlen(pending->nonce, sizeof(pending->nonce)) != KB_OIDC_LOGIN_SECRET_LEN)
      return KB_OIDC_LOGIN_INVALID;
   char claimed[KB_OIDC_LOGIN_NONCE_MAX] = "";
   if (kb_oidc_id_token_nonce(verified_id_token, claimed, sizeof(claimed)) != 0)
      return KB_OIDC_LOGIN_NONCE_MISMATCH;
   kb_oidc_login_result_t rc = (kb_oidc_login_result_t)ouro_oidc_login_check_nonce_value(
       (const ouro_oidc_login_pending_t *)pending, claimed);
   OPENSSL_cleanse(claimed, sizeof(claimed));
   return rc;
}

static int copy_env(char *dst, size_t cap, const char *value)
{
   if (!value)
      return 0;
   size_t n = strnlen(value, cap);
   if (n >= cap)
      return -1;
   memcpy(dst, value, n + 1);
   return 0;
}

kb_oidc_login_result_t kb_oidc_login_config_from_env(kb_oidc_login_config_t *out)
{
   if (!out)
      return KB_OIDC_LOGIN_INVALID;
   memset(out, 0, sizeof(*out));
   const char *client_id = getenv("AIMEE_KB_OIDC_LOGIN_CLIENT_ID");
   if (!client_id || !client_id[0])
      return KB_OIDC_LOGIN_DISABLED;

   if (copy_env(out->client_id, sizeof(out->client_id), client_id) ||
       copy_env(out->issuer, sizeof(out->issuer), getenv("AIMEE_KB_OIDC_ISSUER")) ||
       copy_env(out->authorize_url, sizeof(out->authorize_url),
                getenv("AIMEE_KB_OIDC_LOGIN_AUTHORIZE_URL")) ||
       copy_env(out->token_url, sizeof(out->token_url), getenv("AIMEE_KB_OIDC_LOGIN_TOKEN_URL")) ||
       copy_env(out->redirect_uri, sizeof(out->redirect_uri),
                getenv("AIMEE_KB_OIDC_LOGIN_REDIRECT_URI")) ||
       copy_env(out->scope, sizeof(out->scope), getenv("AIMEE_KB_OIDC_LOGIN_SCOPE")))
   {
      memset(out, 0, sizeof(*out));
      return KB_OIDC_LOGIN_INVALID;
   }
   if (!kb_oidc_login_config_valid(out))
   {
      memset(out, 0, sizeof(*out));
      return KB_OIDC_LOGIN_INVALID;
   }
   return KB_OIDC_LOGIN_OK;
}

kb_oidc_login_result_t kb_oidc_login_principal(const kb_oidc_login_config_t *cfg,
                                               const kb_verify_result_t *verified,
                                               kb_principal_t *out)
{
   if (out)
      memset(out, 0, sizeof(*out));
   if (!cfg || !verified || !out || !kb_oidc_login_config_valid(cfg) || !verified->subject[0])
      return KB_OIDC_LOGIN_INVALID;
   if (kb_principal_from_verify(verified, cfg->issuer, out) != 0)
      return KB_OIDC_LOGIN_INVALID;
   return KB_OIDC_LOGIN_OK;
}
