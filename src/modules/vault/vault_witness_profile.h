#ifndef AIMEE_VAULT_WITNESS_PROFILE_H
#define AIMEE_VAULT_WITNESS_PROFILE_H

#include <ouroboros/audit/witness.h>

static inline const ouro_witness_profile_t *vault_witness_profile(void)
{
   static const ouro_witness_profile_t profile = {
       .record_magic = {'A', 'I', 'M', 'W', 'T', 'N', 'S', '1'},
       .proof_magic = {'A', 'I', 'M', 'W', 'P', 'R', 'F', '1'},
       .export_magic = {'A', 'I', 'M', 'W', 'E', 'X', 'P', '1'},
       .digest_label = "aimee-vault-witness-v1",
       .genesis_label = "aimee-vault-witness-genesis-v1",
       .checkpoint_label = "aimee-vault-witness-checkpoint-v1",
       .smt_leaf_label = "aimee-vault-witness-smt-leaf-v1",
       .smt_node_label = "aimee-vault-witness-smt-node-v1",
       .smt_empty_label = "aimee-vault-witness-smt-empty-v1",
       .shard_ceiling = (1u << 20),
   };
   return &profile;
}

#endif /* AIMEE_VAULT_WITNESS_PROFILE_H */
