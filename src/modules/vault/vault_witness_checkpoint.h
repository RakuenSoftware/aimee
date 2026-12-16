#ifndef AIMEE_VAULT_WITNESS_CHECKPOINT_H
#define AIMEE_VAULT_WITNESS_CHECKPOINT_H

#include "vault_witness_profile.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define VAULT_WITNESS_CHECKPOINT_LABEL    "aimee-vault-witness-checkpoint-v1"
#define VAULT_WITNESS_SIGNER_KEY_ID_LEN   16
#define VAULT_WITNESS_ED25519_SIG_LEN     64
#define VAULT_WITNESS_ED25519_PUB_LEN     32
#define VAULT_WITNESS_ED25519_PRIV_LEN    32
#define VAULT_WITNESS_CP_CREATED_AT_MAX   40
#define VAULT_WITNESS_CHECKPOINT_WIRE_MAX 640

   typedef enum
   {
      VAULT_WITNESS_SIG_ED25519 = 1
   } vault_witness_sig_alg_t;

   typedef struct vault_witness_checkpoint
   {
      uint16_t version;
      uint64_t seq;
      uint8_t root[32];
      int has_predecessor;
      uint8_t predecessor_digest[32];
      uint64_t shard_count;
      uint8_t leaf_snapshot_digest[32];
      uint8_t signer_key_id[VAULT_WITNESS_SIGNER_KEY_ID_LEN];
      uint16_t sig_alg;
      uint16_t sig_version;
      char created_at[VAULT_WITNESS_CP_CREATED_AT_MAX + 1];
      uint8_t signature[VAULT_WITNESS_ED25519_SIG_LEN];
   } vault_witness_checkpoint_t;

   typedef struct vault_witness_anchor
   {
      uint8_t key_id[VAULT_WITNESS_SIGNER_KEY_ID_LEN];
      uint8_t ed25519_pub[VAULT_WITNESS_ED25519_PUB_LEN];
      int revoked;
   } vault_witness_anchor_t;

   typedef enum
   {
      VAULT_WITNESS_CP_OK = 0,
      VAULT_WITNESS_CP_MALFORMED,
      VAULT_WITNESS_CP_UNKNOWN_KEY,
      VAULT_WITNESS_CP_REVOKED_KEY,
      VAULT_WITNESS_CP_BAD_SIG
   } vault_witness_cp_verdict_t;

   typedef enum
   {
      VAULT_WITNESS_CONTINUITY_OK = 0,
      VAULT_WITNESS_CONTINUITY_UNPROVEN,
      VAULT_WITNESS_CONTINUITY_BROKEN
   } vault_witness_continuity_t;

   _Static_assert(sizeof(vault_witness_checkpoint_t) == sizeof(ouro_witness_checkpoint_t),
                  "vault_witness_checkpoint_t layout must match ouro_witness_checkpoint_t");
   _Static_assert(sizeof(vault_witness_anchor_t) == sizeof(ouro_witness_anchor_t),
                  "vault_witness_anchor_t layout must match ouro_witness_anchor_t");

   static inline int vault_witness_checkpoint_signable(const vault_witness_checkpoint_t *cp,
                                                       uint8_t *out, size_t cap, size_t *out_len)
   {
      return ouro_witness_checkpoint_signable(
          vault_witness_profile(), (const ouro_witness_checkpoint_t *)cp, out, cap, out_len);
   }

   static inline int vault_witness_checkpoint_digest(const vault_witness_checkpoint_t *cp,
                                                     uint8_t digest[32])
   {
      return ouro_witness_checkpoint_digest(vault_witness_profile(),
                                            (const ouro_witness_checkpoint_t *)cp, digest);
   }

   static inline int vault_witness_checkpoint_encode(const vault_witness_checkpoint_t *cp,
                                                     uint8_t *out, size_t cap, size_t *out_len)
   {
      return ouro_witness_checkpoint_encode(
          vault_witness_profile(), (const ouro_witness_checkpoint_t *)cp, out, cap, out_len);
   }

   static inline int vault_witness_checkpoint_decode(const uint8_t *wire, size_t wire_len,
                                                     vault_witness_checkpoint_t *cp)
   {
      return ouro_witness_checkpoint_decode(vault_witness_profile(), wire, wire_len,
                                            (ouro_witness_checkpoint_t *)cp);
   }

   static inline int
   vault_witness_checkpoint_sign_ed25519(vault_witness_checkpoint_t *cp,
                                         const uint8_t priv[VAULT_WITNESS_ED25519_PRIV_LEN])
   {
      return ouro_witness_checkpoint_sign_ed25519(vault_witness_profile(),
                                                  (ouro_witness_checkpoint_t *)cp, priv);
   }

   static inline vault_witness_cp_verdict_t
   vault_witness_checkpoint_verify(const vault_witness_checkpoint_t *cp,
                                   const vault_witness_anchor_t *anchors, size_t n_anchors)
   {
      return (vault_witness_cp_verdict_t)ouro_witness_checkpoint_verify(
          vault_witness_profile(), (const ouro_witness_checkpoint_t *)cp,
          (const ouro_witness_anchor_t *)anchors, n_anchors);
   }

   static inline vault_witness_continuity_t
   vault_witness_checkpoint_continuity(const vault_witness_checkpoint_t *cp,
                                       const uint8_t *expected_predecessor)
   {
      return (vault_witness_continuity_t)ouro_witness_checkpoint_continuity(
          (const ouro_witness_checkpoint_t *)cp, expected_predecessor);
   }

#ifdef __cplusplus
}
#endif

#endif /* AIMEE_VAULT_WITNESS_CHECKPOINT_H */
