#ifndef AIMEE_VAULT_WITNESS_OFFLINE_H
#define AIMEE_VAULT_WITNESS_OFFLINE_H

#include "vault_witness_checkpoint.h"
#include "vault_witness_profile.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

   typedef struct
   {
      size_t frames, records, checkpoints, proofs, unknown_frames;
      size_t shards_ok, shards_broken;
      size_t records_duplicate;
      size_t records_conflict;
      size_t checkpoints_ok;
      size_t checkpoints_bad_sig;
      size_t checkpoints_unknown_key;
      size_t checkpoints_revoked;
      size_t checkpoints_duplicate;
      size_t checkpoints_conflict;
      vault_witness_continuity_t continuity;
      size_t proofs_ok, proofs_unmatched, proofs_bad;
      size_t snapshots;
      size_t snapshots_ok;
      size_t snapshots_unmatched;
      size_t snapshots_bad;
      size_t snapshots_root_mismatch;
      int malformed;
      int any_tamper;
   } vault_witness_offline_report_t;

   _Static_assert(sizeof(vault_witness_offline_report_t) == sizeof(ouro_witness_offline_report_t),
                  "vault_witness_offline_report_t layout must match ouro_witness_offline_report_t");

   static inline int vault_witness_offline_verify(const uint8_t *stream, size_t stream_len,
                                                  const vault_witness_anchor_t *anchors,
                                                  size_t n_anchors,
                                                  vault_witness_offline_report_t *report)
   {
      return ouro_witness_offline_verify(vault_witness_profile(), stream, stream_len,
                                         (const ouro_witness_anchor_t *)anchors, n_anchors,
                                         (ouro_witness_offline_report_t *)report);
   }

#ifdef __cplusplus
}
#endif

#endif /* AIMEE_VAULT_WITNESS_OFFLINE_H */
