/* vault_witness_verify.c: forwarded to ouroboros-audit witness.h. */
#include "vault_witness_verify.h"

#include <ouroboros/audit/witness.h>

static const ouro_witness_profile_t g_vault_witness_profile = {
    .record_magic = {'A', 'I', 'M', 'W', 'T', 'N', 'S', '1'},
    .proof_magic = {'A', 'I', 'M', 'W', 'P', 'R', 'F', '1'},
    .export_magic = {'A', 'I', 'M', 'W', 'E', 'X', 'P', '1'},
    .digest_label = VAULT_WITNESS_DIGEST_LABEL,
    .genesis_label = VAULT_WITNESS_GENESIS_LABEL,
    .checkpoint_label = VAULT_WITNESS_CHECKPOINT_LABEL,
    .smt_leaf_label = VAULT_WITNESS_SMT_LEAF_LABEL,
    .smt_node_label = VAULT_WITNESS_SMT_NODE_LABEL,
    .smt_empty_label = VAULT_WITNESS_SMT_EMPTY_LABEL,
    .shard_ceiling = VAULT_WITNESS_SHARD_CEILING,
};

vault_witness_chain_result_t vault_witness_verify_chain(const vault_witness_record_t *records,
                                                        size_t n, size_t *break_index)
{
   return (vault_witness_chain_result_t)ouro_witness_verify_chain(
       &g_vault_witness_profile, (const ouro_witness_record_t *)records, n, break_index);
}

int vault_witness_verify_inclusion(const char *tenant, const char *provider, uint64_t sequence,
                                   const uint8_t head_hash[32],
                                   const uint8_t proof[VAULT_WITNESS_SMT_DEPTH][32],
                                   const uint8_t root[32])
{
   return ouro_witness_verify_inclusion(&g_vault_witness_profile, tenant, provider, sequence,
                                        head_hash, proof, root);
}

vault_witness_continuity_t
vault_witness_verify_checkpoint_run(const vault_witness_checkpoint_t *checkpoints, size_t n,
                                    size_t *gap_after_index)
{
   return (vault_witness_continuity_t)ouro_witness_verify_checkpoint_run(
       &g_vault_witness_profile, (const ouro_witness_checkpoint_t *)checkpoints, n,
       gap_after_index);
}
