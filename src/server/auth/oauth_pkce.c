/* oauth_pkce.c: thin compatibility shim forwarding PKCE primitives to ouroboros-codec. */
#include "oauth_pkce.h"
#include "platform_random.h"

#include <ouroboros/codec/pkce.h>

int oauth_pkce_base64url_encode(const unsigned char *in, size_t inlen, char *out, size_t outlen)
{
   return ouro_pkce_base64url_encode(in, inlen, out, outlen);
}

int oauth_pkce_generate_verifier(char *out, size_t len)
{
   return ouro_pkce_generate_verifier(out, len, platform_random_bytes);
}

int oauth_pkce_s256_challenge(const char *verifier, char *out, size_t outlen)
{
   return ouro_pkce_s256_challenge(verifier, out, outlen);
}

int oauth_pkce_build_auth_url(const oauth_pkce_auth_request_t *req, char *out, size_t outlen)
{
   if (!req)
      return -1;
   ouro_pkce_auth_request_t mapped = {
       .authorize_url = req->authorize_url,
       .client_id = req->client_id,
       .redirect_uri = req->redirect_uri,
       .scope = req->scope,
       .state = req->state,
       .code_challenge = req->code_challenge,
       .nonce = req->nonce,
   };
   return ouro_pkce_build_auth_url(&mapped, out, outlen);
}
