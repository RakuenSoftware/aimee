#ifndef AIMEE_VAULT_WITNESS_PROOF_H
#define AIMEE_VAULT_WITNESS_PROOF_H

#include "vault_witness_merkle.h"
#include "vault_witness_profile.h"
#include "vault_witness_record.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define VAULT_WITNESS_PROOF_WIRE_MAX                                                               \
   (32 + 2 + VAULT_WITNESS_TENANT_MAX + 2 + VAULT_WITNESS_PROVIDER_MAX + 8 + 32 +                  \
    VAULT_WITNESS_SMT_DEPTH * 32)

   typedef struct
   {
      uint64_t checkpoint_seq;
      char tenant[VAULT_WITNESS_TENANT_MAX + 1];
      char provider[VAULT_WITNESS_PROVIDER_MAX + 1];
      uint64_t sequence;
      uint8_t head_hash[32];
      uint8_t path[VAULT_WITNESS_SMT_DEPTH][32];
   } vault_witness_proof_t;

   _Static_assert(sizeof(vault_witness_proof_t) == sizeof(ouro_witness_proof_t),
                  "vault_witness_proof_t layout must match ouro_witness_proof_t");

   static inline int vault_witness_proof_encode(const vault_witness_proof_t *p, uint8_t *out,
                                                size_t cap, size_t *out_len)
   {
      return ouro_witness_proof_encode(vault_witness_profile(), (const ouro_witness_proof_t *)p,
                                       out, cap, out_len);
   }

   static inline int vault_witness_proof_decode(const uint8_t *wire, size_t wire_len,
                                                vault_witness_proof_t *p)
   {
      return ouro_witness_proof_decode(vault_witness_profile(), wire, wire_len,
                                       (ouro_witness_proof_t *)p);
   }

   static inline int vault_witness_proof_verify(const vault_witness_proof_t *p,
                                                const uint8_t root[32])
   {
      return ouro_witness_proof_verify(vault_witness_profile(), (const ouro_witness_proof_t *)p,
                                       root);
   }

#ifdef __cplusplus
}
#endif

#endif /* AIMEE_VAULT_WITNESS_PROOF_H */
