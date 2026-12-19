#ifndef AIMEE_VAULT_WITNESS_EXPORT_H
#define AIMEE_VAULT_WITNESS_EXPORT_H

#include "vault_witness_profile.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define VAULT_WITNESS_EXPORT_LABEL      "aimee-vault-witness-export-v1"
#define VAULT_WITNESS_EXPORT_VERSION    1
#define VAULT_WITNESS_EXPORT_HEADER_LEN 16

   typedef enum
   {
      VAULT_WITNESS_EXPORT_RECORD = 0,
      VAULT_WITNESS_EXPORT_CHECKPOINT = 1,
      VAULT_WITNESS_EXPORT_PROOF = 2,
      VAULT_WITNESS_EXPORT_SNAPSHOT = 3
   } vault_witness_export_kind_t;

   typedef enum
   {
      VAULT_WITNESS_EXPORT_PARSE_OK = 0,
      VAULT_WITNESS_EXPORT_PARSE_MALFORMED,
      VAULT_WITNESS_EXPORT_PARSE_VERSION_MISMATCH
   } vault_witness_export_parse_t;

   static inline int vault_witness_export_frame(vault_witness_export_kind_t kind,
                                                const uint8_t *payload, size_t payload_len,
                                                uint8_t *out, size_t cap, size_t *out_len)
   {
      return ouro_witness_export_frame(vault_witness_profile(), (ouro_witness_export_kind_t)kind,
                                       payload, payload_len, out, cap, out_len);
   }

   static inline vault_witness_export_parse_t
   vault_witness_export_parse(const uint8_t *frame, size_t frame_len,
                              vault_witness_export_kind_t *kind, const uint8_t **payload,
                              size_t *payload_len)
   {
      ouro_witness_export_kind_t k = OURO_WITNESS_EXPORT_RECORD;
      ouro_witness_export_parse_t rc = ouro_witness_export_parse(
          vault_witness_profile(), frame, frame_len, kind ? &k : NULL, payload, payload_len);
      if (rc == OURO_WITNESS_EXPORT_PARSE_OK && kind)
         *kind = (vault_witness_export_kind_t)k;
      return (vault_witness_export_parse_t)rc;
   }

#ifdef __cplusplus
}
#endif

#endif /* AIMEE_VAULT_WITNESS_EXPORT_H */
