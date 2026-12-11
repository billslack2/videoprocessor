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
#include "UyvyAvx2.h"
#include "CUYVYtoP010VideoFrameFormatter.h"

#if !defined(__AVX2__)
#error This file requires /arch:AVX2
#endif

void CUYVYtoP010VideoFrameFormatter::ConvertAVX2(
	const uint8_t* src,
	uint16_t* dstY,
	uint16_t* dstUV) const
{
	const uint32_t pixelsPerIter = 16;
	const uint32_t fullIters = m_width / pixelsPerIter;
	const uint32_t remainderPixels = m_width % pixelsPerIter;

	// Process line pairs
	for (uint32_t line = 0; line < m_height; line += 2)
	{
		const uint8_t* srcLine0 = src + static_cast<ptrdiff_t>(line) * m_srcStride;
		const uint8_t* srcLine1 = src + static_cast<ptrdiff_t>(line + 1) * m_srcStride;

		uint16_t* dstY0 = dstY + static_cast<ptrdiff_t>(line) * m_width;
		uint16_t* dstY1 = dstY + static_cast<ptrdiff_t>(line + 1) * m_width;
		uint16_t* dstUVLine = dstUV + static_cast<ptrdiff_t>(line / 2) * m_width;

		// Prefetch next lines
		if (line + 4 < m_height)
		{
			_mm_prefetch(reinterpret_cast<const char*>(src + static_cast<ptrdiff_t>(line + 2) * m_srcStride), _MM_HINT_T0);
			_mm_prefetch(reinterpret_cast<const char*>(src + static_cast<ptrdiff_t>(line + 3) * m_srcStride), _MM_HINT_T0);
		}

		// Process 16 pixels per iteration
		for (uint32_t i = 0; i < fullIters; i++)
		{
			const __m256i first = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(srcLine0));
			const __m256i second = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(srcLine1));
			_mm256_storeu_si256(reinterpret_cast<__m256i*>(dstY0), UyvyAvx2::LumaWords(first));
			_mm256_storeu_si256(reinterpret_cast<__m256i*>(dstY1), UyvyAvx2::LumaWords(second));
			// Byte averaging rounds (a + b + 1) / 2 independently for U and V.
			const __m256i average = _mm256_avg_epu8(first, second);
			_mm256_storeu_si256(reinterpret_cast<__m256i*>(dstUVLine), UyvyAvx2::ChromaWords(average));
			srcLine0 += 32;  // 16 pixels * 2 bytes/pixel
			srcLine1 += 32;
			dstY0 += 16;
			dstY1 += 16;
			dstUVLine += 16;  // 8 UV pairs * 2 values per pair
		}

		// Handle remaining pixels with scalar code
		for (uint32_t x = 0; x < remainderPixels; x += 2)
		{
			const uint8_t u0_line0 = srcLine0[0];
			const uint8_t y0_line0 = srcLine0[1];
			const uint8_t v0_line0 = srcLine0[2];
			const uint8_t y1_line0 = srcLine0[3];

			const uint8_t u0_line1 = srcLine1[0];
			const uint8_t y0_line1 = srcLine1[1];
			const uint8_t v0_line1 = srcLine1[2];
			const uint8_t y1_line1 = srcLine1[3];

			*dstY0++ = static_cast<uint16_t>(y0_line0) << 8;
			*dstY0++ = static_cast<uint16_t>(y1_line0) << 8;
			*dstY1++ = static_cast<uint16_t>(y0_line1) << 8;
			*dstY1++ = static_cast<uint16_t>(y1_line1) << 8;

			const uint16_t u_avg = ((uint16_t)u0_line0 + (uint16_t)u0_line1 + 1) >> 1;
			const uint16_t v_avg = ((uint16_t)v0_line0 + (uint16_t)v0_line1 + 1) >> 1;

			*dstUVLine++ = u_avg << 8;
			*dstUVLine++ = v_avg << 8;

			srcLine0 += 4;
			srcLine1 += 4;
		}
	}
}
