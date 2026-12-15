/* rrf.c: shim over ouroboros/codec/rrf.h. */
#include "kb_rrf.h"
#include <ouroboros/codec/rrf.h>

_Static_assert(sizeof(kb_rrf_item_t) == sizeof(ouro_rrf_item_t), "kb_rrf_item_t mismatch");
_Static_assert(sizeof(kb_rrf_signal_t) == sizeof(ouro_rrf_signal_t), "kb_rrf_signal_t mismatch");
_Static_assert(sizeof(kb_rrf_result_t) == sizeof(ouro_rrf_result_t), "kb_rrf_result_t mismatch");
_Static_assert(sizeof(kb_rrf_trust_t) == sizeof(ouro_rrf_trust_t), "kb_rrf_trust_t mismatch");

int kb_rrf_fuse_trust(const kb_rrf_signal_t *signals, int n, double k, const kb_rrf_trust_t *trust,
                      int n_trust, kb_rrf_result_t *out, int max)
{
   return ouro_rrf_fuse_trust((const ouro_rrf_signal_t *)signals, n, k,
                              (const ouro_rrf_trust_t *)trust, n_trust, (ouro_rrf_result_t *)out,
                              max);
}

int kb_rrf_fuse(const kb_rrf_signal_t *signals, int n, double k, kb_rrf_result_t *out, int max)
{
   return ouro_rrf_fuse((const ouro_rrf_signal_t *)signals, n, k, (ouro_rrf_result_t *)out, max);
}
