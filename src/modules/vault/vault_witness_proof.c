/* vault_witness_proof.c: forwarded to ouroboros-audit witness.h. */
#include "vault_witness_proof.h"
#include "vault_witness_checkpoint.h"

#include <ouroboros/audit/witness.h>

_Static_assert(sizeof(vault_witness_proof_t) == sizeof(ouro_witness_proof_t),
               "vault_witness_proof_t layout must match ouro_witness_proof_t");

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

int vault_witness_proof_encode(const vault_witness_proof_t *p, uint8_t *out, size_t cap,
                               size_t *out_len)
{
   return ouro_witness_proof_encode(&g_vault_witness_profile, (const ouro_witness_proof_t *)p, out,
                                    cap, out_len);
}

int vault_witness_proof_decode(const uint8_t *wire, size_t wire_len, vault_witness_proof_t *p)
{
   return ouro_witness_proof_decode(&g_vault_witness_profile, wire, wire_len,
                                    (ouro_witness_proof_t *)p);
}

int vault_witness_proof_verify(const vault_witness_proof_t *p, const uint8_t root[32])
{
   return ouro_witness_proof_verify(&g_vault_witness_profile, (const ouro_witness_proof_t *)p,
                                    root);
}
