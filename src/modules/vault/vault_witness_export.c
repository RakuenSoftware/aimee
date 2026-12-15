/* vault_witness_export.c: forwarded to ouroboros-audit witness.h. */
#include "vault_witness_export.h"
#include "vault_witness_checkpoint.h"
#include "vault_witness_merkle.h"
#include "vault_witness_record.h"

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

int vault_witness_export_frame(vault_witness_export_kind_t kind, const uint8_t *payload,
                               size_t payload_len, uint8_t *out, size_t cap, size_t *out_len)
{
   return ouro_witness_export_frame(&g_vault_witness_profile, (ouro_witness_export_kind_t)kind,
                                    payload, payload_len, out, cap, out_len);
}

vault_witness_export_parse_t vault_witness_export_parse(const uint8_t *frame, size_t frame_len,
                                                        vault_witness_export_kind_t *kind,
                                                        const uint8_t **payload,
                                                        size_t *payload_len)
{
   ouro_witness_export_kind_t k = OURO_WITNESS_EXPORT_RECORD;
   ouro_witness_export_parse_t rc = ouro_witness_export_parse(
       &g_vault_witness_profile, frame, frame_len, kind ? &k : NULL, payload, payload_len);
   if (rc == OURO_WITNESS_EXPORT_PARSE_OK && kind)
      *kind = (vault_witness_export_kind_t)k;
   return (vault_witness_export_parse_t)rc;
}
