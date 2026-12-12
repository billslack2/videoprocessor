/*
 * Copyright(C) 2021 Dennis Fleurbaaij <mail@dennisfleurbaaij.com>
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 3.
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License along with this program. If not, see < https://www.gnu.org/licenses/>.
 */

// AVX2-only kernels. Call only after CpuFeatures::SupportsAvx2Kernels().
// Compiled without /GL to preserve the baseline/AVX2 boundary.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>
#include <thread>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <immintrin.h>
#include "CV210toP210VideoFrameFormatter.h"
#include "V210Avx2.h"

#if !defined(__AVX2__)
#error This file requires /arch:AVX2
#endif

namespace
{
    constexpr uint32_t PIXELS_PER_PACK = 6;
    constexpr size_t BYTES_PER_PACK = 4 * sizeof(uint32_t);

}

void CV210toP210VideoFrameFormatter::ConvertAVX2(
	const uint8_t* sourceFrame, uint16_t* destinationY,
	uint16_t* destinationUV, uint32_t firstLine, uint32_t endLine) const
{
	const uint32_t vectorWidth = m_width - (m_width % 12U);
	for (uint32_t line = firstLine; line < endLine; ++line)
	{
		const uint8_t* source = sourceFrame + static_cast<size_t>(line) * m_sourceStride;
		uint16_t* y = destinationY + static_cast<size_t>(line) * m_width;
		uint16_t* uv = destinationUV + static_cast<size_t>(line) * m_width;
		uint32_t x = 0;
		for (; x < vectorWidth; x += 12)
		{
			const __m256i packed = _mm256_loadu_si256(
				reinterpret_cast<const __m256i*>(source));
			V210Avx2::StoreLuma(y, packed);
			V210Avx2::StoreTwelve(uv, _mm256_slli_epi32(V210Avx2::ChromaFirstEight(packed), 6),
				_mm256_slli_epi32(V210Avx2::ChromaLastFour(packed), 6));
			source += 32;
			y += 12;
			uv += 12;
		}

		for (; x < m_width; x += PIXELS_PER_PACK)
		{
			const auto* words = reinterpret_cast<const uint32_t*>(source);
			const uint32_t word0 = words[0];
			const uint32_t word1 = words[1];
			const uint32_t word2 = words[2];
			const uint32_t word3 = words[3];
			const uint16_t luma[PIXELS_PER_PACK] = {
				static_cast<uint16_t>((word0 >> 10) & 0x3ff),
				static_cast<uint16_t>(word1 & 0x3ff),
				static_cast<uint16_t>((word1 >> 20) & 0x3ff),
				static_cast<uint16_t>((word2 >> 10) & 0x3ff),
				static_cast<uint16_t>(word3 & 0x3ff),
				static_cast<uint16_t>((word3 >> 20) & 0x3ff) };
			const uint16_t chroma[PIXELS_PER_PACK] = {
				static_cast<uint16_t>(word0 & 0x3ff),
				static_cast<uint16_t>((word0 >> 20) & 0x3ff),
				static_cast<uint16_t>((word1 >> 10) & 0x3ff),
				static_cast<uint16_t>(word2 & 0x3ff),
				static_cast<uint16_t>((word2 >> 20) & 0x3ff),
				static_cast<uint16_t>((word3 >> 10) & 0x3ff) };
			const uint32_t pixelCount = (std::min)(
				static_cast<uint32_t>(PIXELS_PER_PACK), m_width - x);
			for (uint32_t sample = 0; sample < pixelCount; ++sample)
			{
				*y++ = static_cast<uint16_t>(luma[sample] << 6);
				*uv++ = static_cast<uint16_t>(chroma[sample] << 6);
			}
			source += BYTES_PER_PACK;
		}
	}
}
