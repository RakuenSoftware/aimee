/* vault_witness_signer.c: thin shim delegating to ouroboros-connection witness_signer.h. */
#include "vault_witness_signer.h"
#include <ouroboros/connection/witness_signer.h>

int vault_witness_signer_identity_from_kek(const uint8_t kek[32], uint8_t pub[32],
                                           uint8_t key_id[16])
{
   return ouro_witness_signer_identity_from_kek(kek, VAULT_WITNESS_SIGNER_SEED_INFO,
                                                VAULT_WITNESS_SIGNER_ID_LABEL, pub, key_id);
}

int vault_witness_signer_sign_from_kek(const uint8_t kek[32], const uint8_t *msg, size_t msg_len,
                                       uint8_t sig[64])
{
   return ouro_witness_signer_sign_from_kek(kek, VAULT_WITNESS_SIGNER_SEED_INFO, msg, msg_len, sig);
}
