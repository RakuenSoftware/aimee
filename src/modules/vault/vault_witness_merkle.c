/* vault_witness_merkle.c: vault shard leaf hashing + SMT forwarded to ouroboros-codec. */
#include "vault_witness_merkle.h"

#include <ouroboros/codec/merkle.h>
#include <ouroboros/codec/sha256.h>

#include <openssl/crypto.h>
#include <string.h>

static const ouro_smt_labels_t g_vault_smt_labels = {
    .node_label = VAULT_WITNESS_SMT_NODE_LABEL,
    .empty_label = VAULT_WITNESS_SMT_EMPTY_LABEL,
};

static void put_u32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24);
   p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >> 8);
   p[3] = (uint8_t)v;
}

static void put_u64(uint8_t *p, uint64_t v)
{
   for (unsigned i = 0; i < 8; i++)
      p[i] = (uint8_t)(v >> (56U - 8U * i));
}

int vault_witness_leaf_hash(const char *tenant, const char *provider, uint64_t sequence,
                            const uint8_t head_hash[32], uint8_t out[32])
{
   if (!out)
      return -1;
   OPENSSL_cleanse(out, 32);
   if (!tenant || !provider || !head_hash)
      return -1;
   size_t tl = strlen(tenant), pl = strlen(provider);
   if (tl == 0 || pl == 0 || tl > 128 || pl > 128)
      return -1;
   size_t label_len = strlen(VAULT_WITNESS_SMT_LEAF_LABEL);
   uint8_t buf[sizeof(VAULT_WITNESS_SMT_LEAF_LABEL) + 4 + 128 + 4 + 128 + 8 + 32];
   size_t off = 0;
   memcpy(buf, VAULT_WITNESS_SMT_LEAF_LABEL, label_len);
   off = label_len;
   put_u32(buf + off, (uint32_t)tl);
   off += 4;
   memcpy(buf + off, tenant, tl);
   off += tl;
   put_u32(buf + off, (uint32_t)pl);
   off += 4;
   memcpy(buf + off, provider, pl);
   off += pl;
   put_u64(buf + off, sequence);
   off += 8;
   memcpy(buf + off, head_hash, 32);
   off += 32;
   return ouro_sha256_raw(buf, off, out);
}

_Static_assert(sizeof(vault_witness_leaf_t) == sizeof(ouro_smt_leaf_t),
               "vault_witness_leaf_t must match ouro_smt_leaf_t layout");

int vault_witness_merkle_root(const vault_witness_leaf_t *leaves, size_t n, uint8_t root[32])
{
   return ouro_smt_root(&g_vault_smt_labels, (const ouro_smt_leaf_t *)leaves, n, root);
}

int vault_witness_merkle_proof(const vault_witness_leaf_t *leaves, size_t n, size_t index,
                               uint8_t proof[VAULT_WITNESS_SMT_DEPTH][32])
{
   return ouro_smt_proof(&g_vault_smt_labels, (const ouro_smt_leaf_t *)leaves, n, index, proof);
}

int vault_witness_merkle_verify(const uint8_t key[8], const uint8_t leaf_hash[32],
                                const uint8_t proof[VAULT_WITNESS_SMT_DEPTH][32],
                                const uint8_t root[32])
{
   return ouro_smt_verify(&g_vault_smt_labels, key, leaf_hash, proof, root);
}
