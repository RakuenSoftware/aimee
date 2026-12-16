#ifndef AIMEE_VAULT_WITNESS_VERIFY_H
#define AIMEE_VAULT_WITNESS_VERIFY_H

#include "vault_witness_checkpoint.h"
#include "vault_witness_merkle.h"
#include "vault_witness_profile.h"
#include "vault_witness_record.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

   typedef enum
   {
      VAULT_WITNESS_CHAIN_OK = 0,
      VAULT_WITNESS_CHAIN_EMPTY,
      VAULT_WITNESS_CHAIN_BAD_RECORD,
      VAULT_WITNESS_CHAIN_BAD_GENESIS,
      VAULT_WITNESS_CHAIN_SEQ_GAP,
      VAULT_WITNESS_CHAIN_SHARD_MISMATCH,
      VAULT_WITNESS_CHAIN_BROKEN_LINK
   } vault_witness_chain_result_t;

   static inline vault_witness_chain_result_t
   vault_witness_verify_chain(const vault_witness_record_t *records, size_t n, size_t *break_index)
   {
      return (vault_witness_chain_result_t)ouro_witness_verify_chain(
          vault_witness_profile(), (const ouro_witness_record_t *)records, n, break_index);
   }

   static inline int vault_witness_verify_inclusion(
       const char *tenant, const char *provider, uint64_t sequence, const uint8_t head_hash[32],
       const uint8_t proof[VAULT_WITNESS_SMT_DEPTH][32], const uint8_t root[32])
   {
      return ouro_witness_verify_inclusion(vault_witness_profile(), tenant, provider, sequence,
                                           head_hash, proof, root);
   }

   static inline vault_witness_continuity_t
   vault_witness_verify_checkpoint_run(const vault_witness_checkpoint_t *checkpoints, size_t n,
                                       size_t *gap_after_index)
   {
      return (vault_witness_continuity_t)ouro_witness_verify_checkpoint_run(
          vault_witness_profile(), (const ouro_witness_checkpoint_t *)checkpoints, n,
          gap_after_index);
   }

#ifdef __cplusplus
}
#endif

#endif /* AIMEE_VAULT_WITNESS_VERIFY_H */
