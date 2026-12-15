/* vault_witness_record.c: forwarded to ouroboros-audit witness.h. */
#include "vault_witness_record.h"
#include "vault_witness_checkpoint.h"
#include "vault_witness_merkle.h"

#include <ouroboros/audit/witness.h>

_Static_assert(sizeof(vault_witness_record_t) == sizeof(ouro_witness_record_t),
               "vault_witness_record_t layout must match ouro_witness_record_t");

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

int vault_witness_shard_key_hash(const char *tenant, const char *provider, uint8_t out[8])
{
   return ouro_witness_shard_key_hash(tenant, provider, out);
}

int vault_witness_genesis_sentinel(const char *tenant, const char *provider, uint8_t out[32])
{
   return ouro_witness_genesis_sentinel(&g_vault_witness_profile, tenant, provider, out);
}

int vault_witness_record_digest(const vault_witness_record_t *r, uint8_t digest[32])
{
   return ouro_witness_record_digest(&g_vault_witness_profile, (const ouro_witness_record_t *)r,
                                     digest);
}

int vault_witness_record_encode(const vault_witness_record_t *r, uint8_t *out, size_t cap,
                                size_t *out_len)
{
   return ouro_witness_record_encode(&g_vault_witness_profile, (const ouro_witness_record_t *)r,
                                     out, cap, out_len);
}

int vault_witness_record_decode(const uint8_t *wire, size_t wire_len, vault_witness_record_t *r)
{
   return ouro_witness_record_decode(&g_vault_witness_profile, wire, wire_len,
                                     (ouro_witness_record_t *)r);
}

int vault_witness_record_equal(const vault_witness_record_t *a, const vault_witness_record_t *b)
{
   return ouro_witness_record_equal(&g_vault_witness_profile, (const ouro_witness_record_t *)a,
                                    (const ouro_witness_record_t *)b);
}
