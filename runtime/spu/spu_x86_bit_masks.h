#ifndef PS3RECOMP_SPU_X86_BIT_MASKS_H
#define PS3RECOMP_SPU_X86_BIT_MASKS_H
#include <smmintrin.h>

/* SPU preferred word is host word zero; the remaining input words do
 * not participate in mask expansion. Host halfwords and bytes reverse
 * order within each architectural word. */
static inline __m128i spu_x86_fsm(__m128i a)
{
    const __m128i bits = _mm_setr_epi32(8, 4, 2, 1);
    return _mm_cmpeq_epi32(_mm_and_si128(_mm_shuffle_epi32(a, 0), bits), bits);
}
static inline __m128i spu_x86_fsmh(__m128i a)
{
    const __m128i bits = _mm_setr_epi16(64, 128, 16, 32, 4, 8, 1, 2);
    const __m128i v = _mm_shufflelo_epi16(_mm_shuffle_epi32(a, 0), 0);
    return _mm_cmpeq_epi16(_mm_and_si128(_mm_shuffle_epi32(v, 0), bits), bits);
}
static inline __m128i spu_x86_fsmb(__m128i a)
{
    const __m128i bits = _mm_setr_epi8(16, 32, 64, (char)128, 1, 2, 4, 8, 16, 32, 64, (char)128, 1, 2, 4, 8);
    const __m128i v = _mm_shuffle_epi8(a, _mm_setr_epi8(1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0));
    return _mm_cmpeq_epi8(_mm_and_si128(v, bits), bits);
}
/* Gather each lane's low bit into the preferred word. Reverse the
 * architectural word groups (not bytes within words). */
static inline __m128i spu_x86_gb(__m128i a)
{
    const __m128i v = _mm_shuffle_epi32(_mm_slli_epi32(a, 31), _MM_SHUFFLE(0, 1, 2, 3));
    return _mm_cvtsi32_si128(_mm_movemask_ps(_mm_castsi128_ps(v)));
}
static inline __m128i spu_x86_gbh(__m128i a)
{
    const __m128i v = _mm_shuffle_epi32(_mm_slli_epi16(a, 15), _MM_SHUFFLE(0, 1, 2, 3));
    return _mm_cvtsi32_si128(_mm_movemask_epi8(_mm_packs_epi16(_mm_srai_epi16(v, 15), _mm_setzero_si128())));
}
static inline __m128i spu_x86_gbb(__m128i a)
{
    const __m128i v = _mm_shuffle_epi32(_mm_slli_epi16(a, 7), _MM_SHUFFLE(0, 1, 2, 3));
    return _mm_cvtsi32_si128(_mm_movemask_epi8(v));
}
#endif
