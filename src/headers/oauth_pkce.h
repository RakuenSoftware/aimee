/* oauth_pkce.h: PKCE (RFC 7636) primitives forwarded to ouroboros-codec. */
#ifndef DEC_OAUTH_PKCE_H
#define DEC_OAUTH_PKCE_H 1

#include "platform_random.h"
#include <ouroboros/codec/pkce.h>
#include <stddef.h>

#define OAUTH_PKCE_VERIFIER_MIN  43
#define OAUTH_PKCE_VERIFIER_MAX  128
#define OAUTH_PKCE_CHALLENGE_LEN 43

typedef struct
{
   const char *authorize_url;
   const char *client_id;
   const char *redirect_uri;
   const char *scope;
   const char *state;
   const char *code_challenge;
   const char *nonce;
} oauth_pkce_auth_request_t;

static inline int oauth_pkce_base64url_encode(const unsigned char *in, size_t inlen, char *out,
                                              size_t outlen)
{
   return ouro_pkce_base64url_encode(in, inlen, out, outlen);
}

static inline int oauth_pkce_generate_verifier(char *out, size_t len)
{
   return ouro_pkce_generate_verifier(out, len, platform_random_bytes);
}

static inline int oauth_pkce_s256_challenge(const char *verifier, char *out, size_t outlen)
{
   return ouro_pkce_s256_challenge(verifier, out, outlen);
}

static inline int oauth_pkce_build_auth_url(const oauth_pkce_auth_request_t *req, char *out,
                                            size_t outlen)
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

#endif /* DEC_OAUTH_PKCE_H */
