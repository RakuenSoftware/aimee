#ifndef AIMEE_VAULT_WITNESS_SIGNER_H
#define AIMEE_VAULT_WITNESS_SIGNER_H

#include "vault_witness_checkpoint.h"
#include <ouroboros/connection/witness_signer.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define VAULT_WITNESS_SIGNER_SEED_INFO "aimee-vault-witness-signing-ed25519-v1"
#define VAULT_WITNESS_SIGNER_ID_LABEL  "aimee-vault-witness-signer-id-v1"

   static inline int
   vault_witness_signer_identity_from_kek(const uint8_t kek[32],
                                          uint8_t pub[VAULT_WITNESS_ED25519_PUB_LEN],
                                          uint8_t key_id[VAULT_WITNESS_SIGNER_KEY_ID_LEN])
   {
      return ouro_witness_signer_identity_from_kek(kek, VAULT_WITNESS_SIGNER_SEED_INFO,
                                                   VAULT_WITNESS_SIGNER_ID_LABEL, pub, key_id);
   }

   static inline int vault_witness_signer_sign_from_kek(const uint8_t kek[32], const uint8_t *msg,
                                                        size_t msg_len,
                                                        uint8_t sig[VAULT_WITNESS_ED25519_SIG_LEN])
   {
      return ouro_witness_signer_sign_from_kek(kek, VAULT_WITNESS_SIGNER_SEED_INFO, msg, msg_len,
                                               sig);
   }

   int vault_witness_signer_identity(uint8_t pub[VAULT_WITNESS_ED25519_PUB_LEN],
                                     uint8_t key_id[VAULT_WITNESS_SIGNER_KEY_ID_LEN]);

   int vault_witness_checkpoint_sign(vault_witness_checkpoint_t *cp);

#ifdef __cplusplus
}
#endif

#endif /* AIMEE_VAULT_WITNESS_SIGNER_H */
