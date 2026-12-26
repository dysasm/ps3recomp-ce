#ifndef PS3RECOMP_SPU_AVX2_FLOAT_TO_INT_H
#define PS3RECOMP_SPU_AVX2_FLOAT_TO_INT_H
#include <immintrin.h>

/* Direct helper semantics only. Callers retain the existing
 * spu_cfl_unmodelled_lane check for console-unmodelled low RI8 scales.
 * The largest non-saturating shift is 7 signed / 8 unsigned. Shift
 * the 24-bit significand left by that constant (it still fits in 32
 * bits), then right by max_shift - sh. VPSRLVD zeroes counts >= 32.
 * Larger sh is replaced by saturation below, independent of v. */
static inline __m128i spu_avx2_cfl(__m128i x, int i8, int is_unsigned)
{
    const int scale = i8 & 255;
    const __m128i zero = _mm_setzero_si128();
    const __m128i be = _mm_and_si128(_mm_srli_epi32(x, 23), _mm_set1_epi32(255));
    const __m128i sh = _mm_add_epi32(be, _mm_set1_epi32(23 - scale));
    __m128i m = _mm_or_si128(_mm_and_si128(x, _mm_set1_epi32(0x7fffff)), _mm_set1_epi32(0x800000));
    /* Exponent-zero lanes still saturate on sufficiently large shift
     * counts in this instruction family. For scale >= 47 their shifts
     * discard the entire 24-bit significand; for sufficiently small
     * scales saturation overrides it. Only the intermediate scales
     * need to explicitly zero their significand. RI8 is constant in
     * lifted code, so the condition folds away. */
    if (scale < 47 && scale > (is_unsigned ? 14 : 15))
        m = _mm_andnot_si128(_mm_cmpeq_epi32(be, zero), m);
    const int max_shift = is_unsigned ? 8 : 7;
    __m128i v = _mm_srlv_epi32(_mm_slli_epi32(m, max_shift),
                               _mm_sub_epi32(_mm_set1_epi32(max_shift), sh));
    const __m128i neg = _mm_srai_epi32(x, 31);
    if (is_unsigned) {
        v = _mm_or_si128(v, _mm_cmpgt_epi32(sh, _mm_set1_epi32(8)));
        return _mm_andnot_si128(neg, v);
    }
    v = _mm_sub_epi32(_mm_xor_si128(v, neg), neg);
    const __m128i sat = _mm_xor_si128(_mm_set1_epi32(0x7fffffff), neg);
    return _mm_blendv_epi8(v, sat, _mm_cmpgt_epi32(sh, _mm_set1_epi32(7)));
}
#endif
