/* vault_witness_checkpoint.c: forwarded to ouroboros-audit witness.h. */
#include "vault_witness_checkpoint.h"
#include "vault_witness_merkle.h"
#include "vault_witness_record.h"

#include <ouroboros/audit/witness.h>

_Static_assert(sizeof(vault_witness_checkpoint_t) == sizeof(ouro_witness_checkpoint_t),
               "vault_witness_checkpoint_t layout must match ouro_witness_checkpoint_t");
_Static_assert(sizeof(vault_witness_anchor_t) == sizeof(ouro_witness_anchor_t),
               "vault_witness_anchor_t layout must match ouro_witness_anchor_t");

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

int vault_witness_checkpoint_signable(const vault_witness_checkpoint_t *cp, uint8_t *out,
                                      size_t cap, size_t *out_len)
{
   return ouro_witness_checkpoint_signable(
       &g_vault_witness_profile, (const ouro_witness_checkpoint_t *)cp, out, cap, out_len);
}

int vault_witness_checkpoint_digest(const vault_witness_checkpoint_t *cp, uint8_t digest[32])
{
   return ouro_witness_checkpoint_digest(&g_vault_witness_profile,
                                         (const ouro_witness_checkpoint_t *)cp, digest);
}

int vault_witness_checkpoint_encode(const vault_witness_checkpoint_t *cp, uint8_t *out, size_t cap,
                                    size_t *out_len)
{
   return ouro_witness_checkpoint_encode(&g_vault_witness_profile,
                                         (const ouro_witness_checkpoint_t *)cp, out, cap, out_len);
}

int vault_witness_checkpoint_decode(const uint8_t *wire, size_t wire_len,
                                    vault_witness_checkpoint_t *cp)
{
   return ouro_witness_checkpoint_decode(&g_vault_witness_profile, wire, wire_len,
                                         (ouro_witness_checkpoint_t *)cp);
}

int vault_witness_checkpoint_sign_ed25519(vault_witness_checkpoint_t *cp,
                                          const uint8_t priv[VAULT_WITNESS_ED25519_PRIV_LEN])
{
   return ouro_witness_checkpoint_sign_ed25519(&g_vault_witness_profile,
                                               (ouro_witness_checkpoint_t *)cp, priv);
}

vault_witness_cp_verdict_t vault_witness_checkpoint_verify(const vault_witness_checkpoint_t *cp,
                                                           const vault_witness_anchor_t *anchors,
                                                           size_t n_anchors)
{
   return (vault_witness_cp_verdict_t)ouro_witness_checkpoint_verify(
       &g_vault_witness_profile, (const ouro_witness_checkpoint_t *)cp,
       (const ouro_witness_anchor_t *)anchors, n_anchors);
}

vault_witness_continuity_t vault_witness_checkpoint_continuity(const vault_witness_checkpoint_t *cp,
                                                               const uint8_t *expected_predecessor)
{
   return (vault_witness_continuity_t)ouro_witness_checkpoint_continuity(
       (const ouro_witness_checkpoint_t *)cp, expected_predecessor);
}
