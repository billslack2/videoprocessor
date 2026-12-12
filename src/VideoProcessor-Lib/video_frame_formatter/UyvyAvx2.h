#pragma once

#include <immintrin.h>

// On x86 each 16-bit UYVY lane already contains one high luma byte and one low
// chroma byte. The low bytes alternate U,V in the destination plane's order.
namespace UyvyAvx2
{
    inline __m256i LumaWords(__m256i packed) noexcept
    {
        return _mm256_and_si256(packed, _mm256_set1_epi16(-256));
    }
    inline __m256i ChromaWords(__m256i packed) noexcept
    {
        return _mm256_slli_epi16(packed, 8);
    }
}
