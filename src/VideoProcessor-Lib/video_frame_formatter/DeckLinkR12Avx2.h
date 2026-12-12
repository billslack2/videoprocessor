#pragma once

#include <immintrin.h>

// Decode the first twelve logical SMPTE 268M C4 bytes into eight RGB components.
namespace DeckLinkR12Avx2
{
	inline __m128i UnpackEight(__m128i packed) noexcept
	{
		const __m128i evenBytes = _mm_setr_epi8(
			0, 1, 3, 4, 6, 7, 9, 10,
			-1, -1, -1, -1, -1, -1, -1, -1);
		const __m128i oddBytes = _mm_setr_epi8(
			1, 2, 4, 5, 7, 8, 10, 11,
			-1, -1, -1, -1, -1, -1, -1, -1);
		const __m128i mask12 = _mm_set1_epi16(0x0fff);
		const __m128i even = _mm_and_si128(
			_mm_shuffle_epi8(packed, evenBytes), mask12);
		const __m128i odd = _mm_and_si128(_mm_srli_epi16(
			_mm_shuffle_epi8(packed, oddBytes), 4), mask12);
		return _mm_unpacklo_epi16(even, odd);
	}
}
