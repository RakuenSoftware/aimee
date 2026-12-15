/* vault_witness_offline.c: forwarded to ouroboros-audit witness.h. */
#include "vault_witness_offline.h"
#include "vault_witness_merkle.h"
#include "vault_witness_record.h"

#include <ouroboros/audit/witness.h>

_Static_assert(sizeof(vault_witness_offline_report_t) == sizeof(ouro_witness_offline_report_t),
               "vault_witness_offline_report_t layout must match ouro_witness_offline_report_t");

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

int vault_witness_offline_verify(const uint8_t *stream, size_t stream_len,
                                 const vault_witness_anchor_t *anchors, size_t n_anchors,
                                 vault_witness_offline_report_t *report)
{
   return ouro_witness_offline_verify(&g_vault_witness_profile, stream, stream_len,
                                      (const ouro_witness_anchor_t *)anchors, n_anchors,
                                      (ouro_witness_offline_report_t *)report);
}
