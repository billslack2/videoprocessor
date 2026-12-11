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
#include "CUYVYtoP210VideoFrameFormatter.h"

#if !defined(__AVX2__)
#error This file requires /arch:AVX2
#endif

void CUYVYtoP210VideoFrameFormatter::ConvertAVX2(
	const uint8_t* sourceFrame, uint16_t* destinationY,
	uint16_t* destinationUV) const
{
	const uint32_t vectorWidth = m_width & ~15U;

	for (uint32_t line = 0; line < m_height; ++line)
	{
		const uint8_t* source = sourceFrame + static_cast<size_t>(line) * m_sourceStride;
		uint16_t* y = destinationY + static_cast<size_t>(line) * m_width;
		uint16_t* uv = destinationUV + static_cast<size_t>(line) * m_width;
		uint32_t x = 0;
		for (; x < vectorWidth; x += 16)
		{
			const __m256i packed = _mm256_loadu_si256(
				reinterpret_cast<const __m256i*>(source));
			_mm256_storeu_si256(reinterpret_cast<__m256i*>(y), UyvyAvx2::LumaWords(packed));
			_mm256_storeu_si256(reinterpret_cast<__m256i*>(uv), UyvyAvx2::ChromaWords(packed));
			source += 32;
			y += 16;
			uv += 16;
		}
		for (; x < m_width; x += 2)
		{
			*uv++ = static_cast<uint16_t>(*source++) << 8;
			*y++ = static_cast<uint16_t>(*source++) << 8;
			*uv++ = static_cast<uint16_t>(*source++) << 8;
			*y++ = static_cast<uint16_t>(*source++) << 8;
		}
	}
}
