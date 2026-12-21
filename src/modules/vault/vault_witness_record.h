#ifndef AIMEE_VAULT_WITNESS_RECORD_H
#define AIMEE_VAULT_WITNESS_RECORD_H

#include "vault_witness_profile.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

   typedef enum
   {
      VAULT_WITNESS_SRC_AUDIT = 0,
      VAULT_WITNESS_SRC_REWRAP = 1,
      VAULT_WITNESS_SRC_OPEN = 2
   } vault_witness_source_t;

#define VAULT_WITNESS_TENANT_MAX        128
#define VAULT_WITNESS_PROVIDER_MAX      128
#define VAULT_WITNESS_SOURCE_ID_MAX     256
#define VAULT_WITNESS_REQUEST_ID_MAX    200
#define VAULT_WITNESS_PRINCIPAL_MAX     575
#define VAULT_WITNESS_PROVIDER_CRED_MAX 256
#define VAULT_WITNESS_GROUP_ID_MAX      256
#define VAULT_WITNESS_TIMESTAMP_MAX     40
#define VAULT_WITNESS_RECORD_MAX        2048
#define VAULT_WITNESS_DIGEST_LABEL      "aimee-vault-witness-v1"
#define VAULT_WITNESS_GENESIS_LABEL     "aimee-vault-witness-genesis-v1"

   typedef struct vault_witness_record
   {
      vault_witness_source_t source;
      uint64_t seal_epoch;
      uint64_t fencing_token;
      uint64_t shard_seq;
      int has_source_pred;
      int is_first_in_shard;
      uint8_t source_hash[32];
      uint8_t source_pred_hash[32];
      uint8_t witness_pred_hash[32];
      char source_id[VAULT_WITNESS_SOURCE_ID_MAX + 1];
      char tenant[VAULT_WITNESS_TENANT_MAX + 1];
      char provider[VAULT_WITNESS_PROVIDER_MAX + 1];
      char request_id[VAULT_WITNESS_REQUEST_ID_MAX + 1];
      char principal[VAULT_WITNESS_PRINCIPAL_MAX + 1];
      char provider_cred[VAULT_WITNESS_PROVIDER_CRED_MAX + 1];
      char group_id[VAULT_WITNESS_GROUP_ID_MAX + 1];
      char timestamp[VAULT_WITNESS_TIMESTAMP_MAX + 1];
   } vault_witness_record_t;

   _Static_assert(sizeof(vault_witness_record_t) == sizeof(ouro_witness_record_t),
                  "vault_witness_record_t layout must match ouro_witness_record_t");

   static inline int vault_witness_genesis_sentinel(const char *tenant, const char *provider,
                                                    uint8_t out[32])
   {
      return ouro_witness_genesis_sentinel(vault_witness_profile(), tenant, provider, out);
   }

   static inline int vault_witness_shard_key_hash(const char *tenant, const char *provider,
                                                  uint8_t out[8])
   {
      return ouro_witness_shard_key_hash(tenant, provider, out);
   }

   static inline int vault_witness_record_digest(const vault_witness_record_t *r,
                                                 uint8_t digest[32])
   {
      return ouro_witness_record_digest(vault_witness_profile(), (const ouro_witness_record_t *)r,
                                        digest);
   }

   static inline int vault_witness_record_encode(const vault_witness_record_t *r, uint8_t *out,
                                                 size_t cap, size_t *out_len)
   {
      return ouro_witness_record_encode(vault_witness_profile(), (const ouro_witness_record_t *)r,
                                        out, cap, out_len);
   }

   static inline int vault_witness_record_decode(const uint8_t *wire, size_t wire_len,
                                                 vault_witness_record_t *r)
   {
      return ouro_witness_record_decode(vault_witness_profile(), wire, wire_len,
                                        (ouro_witness_record_t *)r);
   }

   static inline int vault_witness_record_equal(const vault_witness_record_t *a,
                                                const vault_witness_record_t *b)
   {
      return ouro_witness_record_equal(vault_witness_profile(), (const ouro_witness_record_t *)a,
                                       (const ouro_witness_record_t *)b);
   }

#ifdef __cplusplus
}
#endif

#endif /* AIMEE_VAULT_WITNESS_RECORD_H */
