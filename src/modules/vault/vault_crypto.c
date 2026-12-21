/* vault_crypto.c: vault AAD builders + envelope primitives forwarded to ouroboros-connection. */
#include "vault_crypto.h"

#include <ouroboros/connection/envelope.h>

#include <stdio.h>
#include <string.h>

static void put_u32be(uint8_t *out, uint32_t value)
{
   out[0] = (uint8_t)(value >> 24);
   out[1] = (uint8_t)(value >> 16);
   out[2] = (uint8_t)(value >> 8);
   out[3] = (uint8_t)value;
}

static void put_u64be(uint8_t *out, uint64_t value)
{
   for (unsigned i = 0; i < 8; i++)
      out[i] = (uint8_t)(value >> (56 - 8 * i));
}

int vault_aad_build_v2(const char *principal, const char *agent, const char *cred, int64_t version,
                       uint8_t *out, size_t cap, size_t *out_len)
{
   static const uint8_t domain[] = "kb.vault.envelope";
   if (!principal || !agent || !cred || !out || !out_len || version < 1)
      return -1;
   size_t pn = strlen(principal), an = strlen(agent), cn = strlen(cred);
   if (pn < 1 || pn > 600 || an > 255 || cn > 255)
      return -1;
   size_t need = sizeof(domain) + 1 + 4 + pn + 4 + an + 4 + cn + 8;
   if (need > cap)
      return -1;
   size_t off = 0;
   memcpy(out + off, domain, sizeof(domain));
   off += sizeof(domain);
   out[off++] = 2;
   put_u32be(out + off, (uint32_t)pn);
   off += 4;
   memcpy(out + off, principal, pn);
   off += pn;
   put_u32be(out + off, (uint32_t)an);
   off += 4;
   memcpy(out + off, agent, an);
   off += an;
   put_u32be(out + off, (uint32_t)cn);
   off += 4;
   memcpy(out + off, cred, cn);
   off += cn;
   put_u64be(out + off, (uint64_t)version);
   off += 8;
   *out_len = off;
   return 0;
}

int vault_aad_build_v1_safe(const char *principal, const char *agent, const char *cred,
                            int64_t version, uint8_t *out, size_t cap, size_t *out_len)
{
   if (!principal || !agent || !cred || !out || !out_len || version < 1 || strchr(principal, '|') ||
       strchr(agent, '|') || strchr(cred, '|'))
      return -1;
   int n = snprintf((char *)out, cap, "%s|%s|%s|%lld", principal, agent, cred, (long long)version);
   if (n < 0 || (size_t)n >= cap)
      return -1;
   *out_len = (size_t)n;
   return 0;
}

int vault_crypto_random(uint8_t *out, size_t n)
{
   return ouro_envelope_random(out, n);
}

int vault_kek_derive(const uint8_t *root_key, size_t root_key_len, const uint8_t *salt,
                     size_t salt_len, uint8_t kek[VAULT_KEK_LEN])
{
   if (root_key_len != VAULT_ROOT_KEY_LEN)
   {
      if (kek)
         memset(kek, 0, VAULT_KEK_LEN);
      return -1;
   }
   return ouro_envelope_hkdf_sha256(root_key, root_key_len, salt, salt_len,
                                    (const uint8_t *)VAULT_KEK_INFO, strlen(VAULT_KEK_INFO), kek);
}

int vault_kek_derive_scrypt(const uint8_t *password, size_t password_len, const uint8_t *salt,
                            size_t salt_len, uint8_t kek[VAULT_KEK_LEN])
{
   return ouro_envelope_scrypt(password, password_len, salt, salt_len, VAULT_SCRYPT_N,
                               VAULT_SCRYPT_R, VAULT_SCRYPT_P, VAULT_SCRYPT_MAXMEM, kek);
}

int vault_dek_wrap(const uint8_t kek[VAULT_KEK_LEN], const uint8_t dek[VAULT_DEK_LEN],
                   uint8_t wrapped[VAULT_WRAPPED_DEK_LEN])
{
   return ouro_envelope_dek_wrap(kek, dek, wrapped);
}

int vault_dek_unwrap(const uint8_t kek[VAULT_KEK_LEN], const uint8_t wrapped[VAULT_WRAPPED_DEK_LEN],
                     uint8_t dek[VAULT_DEK_LEN])
{
   return ouro_envelope_dek_unwrap(kek, wrapped, dek);
}

int vault_secret_encrypt(const uint8_t dek[VAULT_DEK_LEN], const uint8_t *aad, size_t aad_len,
                         const uint8_t *plaintext, size_t pt_len,
                         uint8_t nonce[VAULT_GCM_NONCE_LEN], uint8_t *ciphertext,
                         uint8_t tag[VAULT_GCM_TAG_LEN])
{
   return ouro_envelope_aead_encrypt(dek, aad, aad_len, plaintext, pt_len, nonce, ciphertext, tag);
}

int vault_secret_decrypt(const uint8_t dek[VAULT_DEK_LEN], const uint8_t *aad, size_t aad_len,
                         const uint8_t nonce[VAULT_GCM_NONCE_LEN], const uint8_t *ciphertext,
                         size_t ct_len, const uint8_t tag[VAULT_GCM_TAG_LEN], uint8_t *plaintext)
{
   return ouro_envelope_aead_decrypt(dek, aad, aad_len, nonce, ciphertext, ct_len, tag, plaintext);
}
