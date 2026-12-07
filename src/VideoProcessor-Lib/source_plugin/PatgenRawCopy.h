#pragma once

// Raw output: R10l source words (red bits 22-31, green 12-21, blue 2-11) copied to the
// backbuffer's format with no shader; an 8-bit code sent as code << 2 arrives exact.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace PatgenRawCopy
{
	struct WordLayout
	{
		int bits = 0;               // red, green and blue: 10 or 8
		uint32_t shift[3] = {};     // red, green, blue
		uint32_t alpha = 0;         // the opaque alpha, in place
	};

	// From libplacebo's pl_fmt fields. False unless the texel is RGBA in 32
	// bits with red, green and blue all 10 bits or all 8.
	inline bool LayoutFor(int channels, size_t texelSize, const int hostBits[4],
		const int sampleOrder[4], WordLayout& layout)
	{
		layout = {};
		if (channels != 4 || texelSize != 4)
			return false;
		int depth[4] = {};
		uint32_t shift[4] = {};
		bool seen[4] = {};
		uint32_t offset = 0;
		for (int channel = 0; channel < 4; ++channel)
		{
			const int component = sampleOrder[channel];
			if (component < 0 || component > 3 || seen[component] ||
				hostBits[channel] <= 0 || hostBits[channel] > 16)
				return false;
			seen[component] = true;
			depth[component] = hostBits[channel];
			shift[component] = offset;
			offset += static_cast<uint32_t>(hostBits[channel]);
		}
		if (offset != 32 || depth[0] != depth[1] || depth[1] != depth[2] ||
			(depth[0] != 10 && depth[0] != 8))
			return false;
		layout.bits = depth[0];
		for (int component = 0; component < 3; ++component)
			layout.shift[component] = shift[component];
		layout.alpha = ((1u << depth[3]) - 1u) << shift[3];
		return true;
	}

	// The nearest 8-bit code to a 10-bit one: code << 2 gives code back.
	inline uint32_t Code8(uint32_t code10)
	{
		const uint32_t code = (code10 + 2u) >> 2;
		return code > 255u ? 255u : code;
	}

	// Output rows are packed, `width` words each.
	inline void WriteWords(const uint8_t* source, size_t sourceStride,
		uint32_t width, uint32_t height, const WordLayout& layout, uint32_t* target)
	{
		const uint32_t red = layout.shift[0];
		const uint32_t green = layout.shift[1];
		const uint32_t blue = layout.shift[2];
		const uint32_t alpha = layout.alpha;
		for (uint32_t row = 0; row < height; ++row)
		{
			const uint8_t* input = source + static_cast<size_t>(row) * sourceStride;
			uint32_t* output = target + static_cast<size_t>(row) * width;
			if (layout.bits == 10)
			{
				for (uint32_t pixel = 0; pixel < width; ++pixel)
				{
					uint32_t word;
					std::memcpy(&word, input + static_cast<size_t>(pixel) * 4, sizeof(word));
					output[pixel] = ((word >> 22) << red) |
						(((word >> 12) & 0x3FFu) << green) |
						(((word >> 2) & 0x3FFu) << blue) | alpha;
				}
			}
			else
			{
				for (uint32_t pixel = 0; pixel < width; ++pixel)
				{
					uint32_t word;
					std::memcpy(&word, input + static_cast<size_t>(pixel) * 4, sizeof(word));
					output[pixel] = (Code8(word >> 22) << red) |
						(Code8((word >> 12) & 0x3FFu) << green) |
						(Code8((word >> 2) & 0x3FFu) << blue) | alpha;
				}
			}
		}
	}
}
