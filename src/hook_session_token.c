/* Session-scoped hook identity forwarded to ouroboros-platform. */
#include "hook_session_token.h"

#include <ouroboros/platform/hook_token.h>

_Static_assert(HOOK_SESSION_TOKEN_HEX_LEN == OURO_HOOK_TOKEN_HEX_LEN,
               "hook token hex length must match ouroboros-platform");

int hook_session_token_mint(const char *session_id, const char *client, const char *principal,
                            char out[HOOK_SESSION_TOKEN_CAP], time_t *expires_at)
{
   return ouro_hook_token_mint(session_id, client, principal, out, expires_at);
}

int hook_session_token_verify(const char *session_id, const char *client, const char *principal,
                              const char *token)
{
   return ouro_hook_token_verify(session_id, client, principal, token);
}

void hook_session_token_revoke(const char *session_id, const char *client, const char *principal)
{
   ouro_hook_token_revoke(session_id, client, principal);
}

void hook_session_token_registry_reset(void)
{
   ouro_hook_token_registry_reset();
}

int hook_session_token_store(const char *home, const char *session_id, const char *client,
                             const char *token)
{
   return ouro_hook_token_store(home, session_id, client, token);
}

int hook_session_token_load(const char *home, const char *session_id, const char *client,
                            char out[HOOK_SESSION_TOKEN_CAP])
{
   return ouro_hook_token_load(home, session_id, client, out);
}

int hook_session_token_delete(const char *home, const char *session_id, const char *client)
{
   return ouro_hook_token_delete(home, session_id, client);
}
