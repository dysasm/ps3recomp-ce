#ifndef PS3RECOMP_SPU_AVX2_ESTIMATES_H
#define PS3RECOMP_SPU_AVX2_ESTIMATES_H
#include <immintrin.h>
#include <stdint.h>

static inline __m128i spu_avx2_scalar_lut(const uint32_t* table, __m128i idx)
{
    return _mm_setr_epi32((int)table[(unsigned)_mm_cvtsi128_si32(idx)],
        (int)table[(unsigned)_mm_extract_epi32(idx, 1)],
        (int)table[(unsigned)_mm_extract_epi32(idx, 2)],
        (int)table[(unsigned)_mm_extract_epi32(idx, 3)]);
}
/* Indices are bounded to 0..31/63 before the loads. FREST uses four
 * scalar loads to avoid gather latency on dependent chains; FRSQEST
 * uses a gather instead of eight row permutes. The measured hardware
 * fraction tables remain the single source of truth. */
static inline __m128i spu_avx2_frest(__m128i x, const uint32_t* table)
{
    const __m128i exp = _mm_and_si128(_mm_srli_epi32(x, 23), _mm_set1_epi32(255));
    const __m128i idx = _mm_and_si128(_mm_srli_epi32(x, 18), _mm_set1_epi32(31));
    const __m128i frac = _mm_and_si128(spu_avx2_scalar_lut(table, idx), _mm_set1_epi32(0x7fffff));
    const __m128i e = _mm_max_epi32(_mm_sub_epi32(_mm_set1_epi32(253), exp), _mm_setzero_si128());
    const __m128i rexp = _mm_or_si128(e, _mm_and_si128(_mm_cmpeq_epi32(exp, _mm_setzero_si128()), _mm_set1_epi32(255)));
    return _mm_or_si128(_mm_and_si128(x, _mm_set1_epi32((int)0x80000000u)), _mm_or_si128(_mm_slli_epi32(rexp, 23), frac));
}
static inline __m128i spu_avx2_frsqest(__m128i x, const uint32_t* table)
{
    const __m128i exp = _mm_and_si128(_mm_srli_epi32(x, 23), _mm_set1_epi32(255));
    const __m128i idx = _mm_and_si128(_mm_srli_epi32(x, 18), _mm_set1_epi32(63));
    const __m128i frac = _mm_and_si128(_mm_i32gather_epi32((const int*)table, idx, 4), _mm_set1_epi32(0x7fffff));
    const __m128i e = _mm_sub_epi32(_mm_set1_epi32(190), _mm_srli_epi32(_mm_add_epi32(exp, _mm_set1_epi32(1)), 1));
    const __m128i rexp = _mm_or_si128(e, _mm_and_si128(_mm_cmpeq_epi32(exp, _mm_setzero_si128()), _mm_set1_epi32(255)));
    return _mm_or_si128(_mm_slli_epi32(rexp, 23), frac);
}
#endif
