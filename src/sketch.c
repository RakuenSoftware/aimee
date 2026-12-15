/* sketch.c: thin compatibility shim delegating to ouroboros-codec sketch.h. */
#include "sketch.h"
#include <ouroboros/codec/sketch.h>

_Static_assert(sizeof(sketch_bloom_t) == sizeof(ouro_sketch_bloom_t), "bloom layout");
_Static_assert(sizeof(sketch_minhash_t) == sizeof(ouro_sketch_minhash_t), "minhash layout");
_Static_assert(sizeof(sketch_count_min_t) == sizeof(ouro_sketch_count_min_t), "count_min layout");
_Static_assert(sizeof(sketch_hll_t) == sizeof(ouro_sketch_hll_t), "hll layout");

uint64_t sketch_fnv1a(const void *data, size_t len)
{
   return ouro_sketch_fnv1a(data, len);
}

uint64_t sketch_fnv1a_seeded(const void *data, size_t len, uint64_t seed)
{
   return ouro_sketch_fnv1a_seeded(data, len, seed);
}

void sketch_bloom_init(sketch_bloom_t *b)
{
   ouro_sketch_bloom_init((ouro_sketch_bloom_t *)b);
}

void sketch_bloom_add_hash(sketch_bloom_t *b, uint64_t h)
{
   ouro_sketch_bloom_add_hash((ouro_sketch_bloom_t *)b, h);
}

int sketch_bloom_test_hash(const sketch_bloom_t *b, uint64_t h)
{
   return ouro_sketch_bloom_test_hash((const ouro_sketch_bloom_t *)b, h);
}

void sketch_minhash_init(sketch_minhash_t *sig)
{
   ouro_sketch_minhash_init((ouro_sketch_minhash_t *)sig);
}

void sketch_minhash_add_hash(sketch_minhash_t *sig, uint64_t h)
{
   ouro_sketch_minhash_add_hash((ouro_sketch_minhash_t *)sig, h);
}

void sketch_minhash_add_text(sketch_minhash_t *sig, const char *text, size_t shingle_len)
{
   ouro_sketch_minhash_add_text((ouro_sketch_minhash_t *)sig, text, shingle_len);
}

double sketch_minhash_jaccard(const sketch_minhash_t *a, const sketch_minhash_t *b)
{
   return ouro_sketch_minhash_jaccard((const ouro_sketch_minhash_t *)a,
                                      (const ouro_sketch_minhash_t *)b);
}

uint64_t sketch_lsh_band_hash(const sketch_minhash_t *sig, int band)
{
   return ouro_sketch_lsh_band_hash((const ouro_sketch_minhash_t *)sig, band);
}

void sketch_count_min_init(sketch_count_min_t *cm)
{
   ouro_sketch_count_min_init((ouro_sketch_count_min_t *)cm);
}

void sketch_count_min_add_hash(sketch_count_min_t *cm, uint64_t h, uint32_t count)
{
   ouro_sketch_count_min_add_hash((ouro_sketch_count_min_t *)cm, h, count);
}

uint32_t sketch_count_min_estimate_hash(const sketch_count_min_t *cm, uint64_t h)
{
   return ouro_sketch_count_min_estimate_hash((const ouro_sketch_count_min_t *)cm, h);
}

void sketch_hll_init(sketch_hll_t *hll)
{
   ouro_sketch_hll_init((ouro_sketch_hll_t *)hll);
}

void sketch_hll_add_hash(sketch_hll_t *hll, uint64_t h)
{
   ouro_sketch_hll_add_hash((ouro_sketch_hll_t *)hll, h);
}

double sketch_hll_estimate(const sketch_hll_t *hll)
{
   return ouro_sketch_hll_estimate((const ouro_sketch_hll_t *)hll);
}
