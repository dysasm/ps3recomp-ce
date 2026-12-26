#ifndef PS3RECOMP_SPU_X86_INTEGER_MISC_H
#define PS3RECOMP_SPU_X86_INTEGER_MISC_H
#include <immintrin.h>

/* Inputs and outputs are host-order SPU vectors: four 32-bit words,
 * each with its low halfword at the lower storage address. */
static inline __m128i spu_x86_mpyh(__m128i a, __m128i b)
{
    /* b's low halfword goes into the high halfword of its word. The
     * lower halfword of the product is exactly zero. */
    return _mm_mullo_epi16(a, _mm_slli_epi32(b, 16));
}
static inline __m128i spu_x86_mpyhh(__m128i a, __m128i b)
{
    /* Signed upper-halfword product, with the other addend zero. */
    return _mm_madd_epi16(a, _mm_and_si128(b, _mm_set1_epi32((int)0xffff0000u)));
}
static inline __m128i spu_x86_mpyhhu(__m128i a, __m128i b)
{
    const __m128i lo = _mm_mullo_epi16(a, b), hi = _mm_mulhi_epu16(a, b);
    return _mm_blend_epi16(_mm_srli_epi32(lo, 16), hi, 0xaa);
}
static inline __m128i spu_x86_mpyhha(__m128i a, __m128i b, __m128i t)
{
    return _mm_add_epi32(spu_x86_mpyhh(a, b), t);
}
static inline __m128i spu_x86_sumb(__m128i a, __m128i b)
{
    const __m128i ones8 = _mm_set1_epi8(1), ones16 = _mm_set1_epi16(1);
    const __m128i sa = _mm_madd_epi16(_mm_maddubs_epi16(a, ones8), ones16);
    const __m128i sb = _mm_madd_epi16(_mm_maddubs_epi16(b, ones8), ones16);
    return _mm_or_si128(sa, _mm_slli_epi32(sb, 16));
}
static inline __m128i spu_x86_xswd(__m128i a)
{
    const __m128i v = _mm_shuffle_epi32(a, _MM_SHUFFLE(3, 3, 1, 1));
    return _mm_blend_epi16(_mm_srai_epi32(v, 31), v, 0xcc);
}
static inline __m128i spu_x86_cgx(__m128i a, __m128i b, __m128i t)
{
    const __m128i sum = _mm_add_epi32(a, b), bias = _mm_set1_epi32((int)0x80000000u);
    const __m128i carry = _mm_cmpgt_epi32(_mm_xor_si128(a, bias), _mm_xor_si128(sum, bias));
    const __m128i cin = _mm_and_si128(t, _mm_cmpeq_epi32(sum, _mm_set1_epi32(-1)));
    return _mm_and_si128(_mm_or_si128(carry, cin), _mm_set1_epi32(1));
}
static inline __m128i spu_x86_bgx(__m128i a, __m128i b, __m128i t)
{
    const __m128i bias = _mm_set1_epi32((int)0x80000000u);
    const __m128i gt = _mm_cmpgt_epi32(_mm_xor_si128(b, bias), _mm_xor_si128(a, bias));
    const __m128i eq = _mm_cmpeq_epi32(a, b);
    return _mm_and_si128(_mm_or_si128(gt, _mm_and_si128(eq, t)), _mm_set1_epi32(1));
}
/* Four CLZ results without scalar lane extraction. Converting either
 * the upper 24 bits or (if those are zero) the original low byte to
 * float is exact under every rounding mode. The exponent gives the
 * highest set bit; zero is clamped to the architectural count 32. */
static inline __m128i spu_x86_clz(__m128i a)
{
    const __m128i hi = _mm_srli_epi32(a, 8);
    const __m128i small = _mm_cmpeq_epi32(hi, _mm_setzero_si128());
    const __m128i exact = _mm_blendv_epi8(hi, a, small);
    const __m128i exp = _mm_srli_epi32(_mm_castps_si128(_mm_cvtepi32_ps(exact)), 23);
    const __m128i top = _mm_add_epi32(exp, _mm_andnot_si128(small, _mm_set1_epi32(8)));
    return _mm_min_epu32(_mm_sub_epi32(_mm_set1_epi32(158), top), _mm_set1_epi32(32));
}
#endif
