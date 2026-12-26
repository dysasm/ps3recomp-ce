#ifndef PS3RECOMP_SPU_AVX2_INT_TO_FLOAT_H
#define PS3RECOMP_SPU_AVX2_INT_TO_FLOAT_H

#include <immintrin.h>

/* Convert four integer magnitudes to the SPU single format, without a
 * double-width temporary or rounding the significand. Select either the
 * low byte (for x < 256) or the upper 24 bits. Both convert exactly to an
 * IEEE float in every MXCSR rounding mode. Its exponent yields floor(log2
 * x); the original magnitude supplies the truncated 23 fraction bits.
 * Exponent 255 remains a normal SPU binade; zero/underflow become +0. */
static inline __m128i spu_avx2_cxflt_magnitude(__m128i x, __m128i sign, int i8)
{
    const int scale = i8 & 255;
    const __m128i zero = _mm_setzero_si128();
    const __m128i hi = _mm_srli_epi32(x, 8);
    const __m128i small = _mm_cmpeq_epi32(hi, zero);
    const __m128i exact = _mm_blendv_epi8(hi, x, small);
    const __m128i exp = _mm_add_epi32(
        _mm_srli_epi32(_mm_castps_si128(_mm_cvtepi32_ps(exact)), 23),
        _mm_andnot_si128(small, _mm_set1_epi32(8)));
    /* For nonzero x, exp = 127 + top, top in [0,31]. Normalize
     * to bit 31 with a variable logical shift, then truncate. */
    const __m128i normalized = _mm_sllv_epi32(x,
        _mm_sub_epi32(_mm_set1_epi32(158), exp));
    const __m128i frac = _mm_and_si128(_mm_srli_epi32(normalized, 8),
        _mm_set1_epi32(0x7fffff));
    const __m128i biased = _mm_add_epi32(exp, _mm_set1_epi32(scale - 155));
    __m128i result = _mm_or_si128(sign, _mm_or_si128(
        _mm_slli_epi32(biased, 23), frac));
    /* Nonzero biased exponents range from scale-28 to scale+3. */
    if (scale > 252)
        result = _mm_blendv_epi8(result,
            _mm_or_si128(sign, _mm_set1_epi32(0x7fffffff)),
            _mm_cmpgt_epi32(biased, _mm_set1_epi32(255)));
    __m128i clear = _mm_cmpeq_epi32(x, zero);
    if (scale < 29)
        clear = _mm_or_si128(clear, _mm_cmpgt_epi32(_mm_set1_epi32(1), biased));
    return _mm_andnot_si128(clear, result);
}

static inline __m128i spu_avx2_csflt(__m128i x, int i8)
{
    const __m128i negative = _mm_srai_epi32(x, 31);
    /* pabsd's INT_MIN result is the correct unsigned magnitude. */
    return spu_avx2_cxflt_magnitude(_mm_abs_epi32(x),
        _mm_slli_epi32(negative, 31), i8);
}

static inline __m128i spu_avx2_cuflt(__m128i x, int i8)
{
    return spu_avx2_cxflt_magnitude(x, _mm_setzero_si128(), i8);
}
#endif
