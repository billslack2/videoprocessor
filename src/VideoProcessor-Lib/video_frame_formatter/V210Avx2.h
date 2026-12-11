#pragma once

#include <cstdint>
#include <immintrin.h>

// Eight packed 32-bit words contain twelve pixels. Keep codes unshifted so
// P010 can filter chroma before both formats store their high-aligned samples.
namespace V210Avx2
{
    inline __m256i Extract(__m256i packed, __m256i indices, __m256i shifts)
    {
        return _mm256_and_si256(_mm256_srlv_epi32(
            _mm256_permutevar8x32_epi32(packed, indices), shifts), _mm256_set1_epi32(1023));
    }

    inline __m256i ChromaFirstEight(__m256i packed)
    {
        return Extract(packed, _mm256_setr_epi32(0, 0, 1, 2, 2, 3, 4, 4),
            _mm256_setr_epi32(0, 20, 10, 0, 20, 10, 0, 20));
    }

    inline __m256i ChromaLastFour(__m256i packed)
    {
        return Extract(packed, _mm256_setr_epi32(5, 6, 6, 7, 0, 0, 0, 0),
            _mm256_setr_epi32(10, 0, 20, 10, 0, 0, 0, 0));
    }

    inline void StoreTwelve(uint16_t* out, __m256i first, __m256i last)
    {
        const __m128i a = _mm_packus_epi32(_mm256_castsi256_si128(first),
            _mm256_extracti128_si256(first, 1));
        const __m128i b = _mm_packus_epi32(_mm256_castsi256_si128(last), _mm256_castsi256_si128(last));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out), a);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(out + 8), b);
    }

    inline void StoreLuma(uint16_t* out, __m256i packed)
    {
        const __m256i first = Extract(packed, _mm256_setr_epi32(0, 1, 1, 2, 3, 3, 4, 5),
            _mm256_setr_epi32(10, 0, 20, 10, 0, 20, 10, 0));
        const __m256i last = Extract(packed, _mm256_setr_epi32(5, 6, 7, 7, 0, 0, 0, 0),
            _mm256_setr_epi32(20, 10, 0, 20, 0, 0, 0, 0));
        StoreTwelve(out, _mm256_slli_epi32(first, 6), _mm256_slli_epi32(last, 6));
    }
}
