#include "pch.h"

#include "AnalysisLumaSource.h"
#include "AnalysisRow.h"
#include "CpuFeatures.h"
#include <array>
#include <DolbyVisionTunnelInput.h>

#include <algorithm>
#include <limits>

namespace
{
	bool CheckedMultiply(size_t left, size_t right, size_t& result)
	{
		if (left != 0 && right > std::numeric_limits<size_t>::max() / left)
			return false;
		result = left * right;
		return true;
	}

	uint16_t P010Code(const uint8_t* address)
	{
		return static_cast<uint16_t>((static_cast<uint16_t>(address[0]) |
			(static_cast<uint16_t>(address[1]) << 8)) >> 6);
	}

	// DV output stores exact 12-bit codes in the high bits of 16-bit lanes.
	// The established detector contract uses the upper ten bits (no rounding).
	uint16_t DecodedDolbyVisionCode(const uint8_t* address)
	{
		return P010Code(address);
	}

	uint32_t ReadBigEndian32(const uint8_t* address)
	{
		return (static_cast<uint32_t>(address[0]) << 24) |
			(static_cast<uint32_t>(address[1]) << 16) |
			(static_cast<uint32_t>(address[2]) << 8) |
			static_cast<uint32_t>(address[3]);
	}

	uint32_t ReadLittleEndian32(const uint8_t* address)
	{
		return static_cast<uint32_t>(address[0]) |
			(static_cast<uint32_t>(address[1]) << 8) |
			(static_cast<uint32_t>(address[2]) << 16) |
			(static_cast<uint32_t>(address[3]) << 24);
	}

	uint16_t Expand8To10(uint8_t value)
	{
		return static_cast<uint16_t>((static_cast<uint32_t>(value) * 1023 + 127) / 255);
	}

	bool ReadNativeYuv422(const AnalysisLumaSource& source, int x, int y,
		AnalysisLumaSample& result)
	{
		const uint8_t* row = source.data +
			static_cast<size_t>(y) * source.rowBytes;
		if (source.encoding == VideoFrameEncoding::UYVY ||
			source.encoding == VideoFrameEncoding::HDYC)
		{
			const uint8_t* pair = row + static_cast<size_t>(x / 2) * 4;
			result.chromaU = static_cast<uint16_t>(pair[0]) << 2;
			result.luma = static_cast<uint16_t>(pair[(x & 1) ? 3 : 1]) << 2;
			result.chromaV = static_cast<uint16_t>(pair[2]) << 2;
			return true;
		}
		if (source.encoding != VideoFrameEncoding::V210)
			return false;

		const uint8_t* group = row + static_cast<size_t>(x / 6) * 16;
		const uint32_t words[4] = {
			ReadLittleEndian32(group),
			ReadLittleEndian32(group + 4),
			ReadLittleEndian32(group + 8),
			ReadLittleEndian32(group + 12)
		};
		auto component = [&words](int word, int shift)
		{
			return static_cast<uint16_t>((words[word] >> shift) & 0x3ff);
		};
		switch (x % 6)
		{
		case 0:
			result = { component(0, 10), component(0, 0), component(0, 20) };
			break;
		case 1:
			result = { component(1, 0), component(0, 0), component(0, 20) };
			break;
		case 2:
			result = { component(1, 20), component(1, 10), component(2, 0) };
			break;
		case 3:
			result = { component(2, 10), component(1, 10), component(2, 0) };
			break;
		case 4:
			result = { component(3, 0), component(2, 20), component(3, 10) };
			break;
		default:
			result = { component(3, 20), component(2, 20), component(3, 10) };
			break;
		}
		return true;
	}

	uint16_t Clamp10(int value)
	{
		return static_cast<uint16_t>(std::max(0, std::min(1023, value)));
	}

	AnalysisLumaSample SampleFullRgb10(uint16_t red, uint16_t green, uint16_t blue, bool bt2020)
	{
        const auto& c = bt2020 ? AnalysisRow::BT2020_FULL : AnalysisRow::BT709_FULL;
		return {
			Clamp10((c.yR * red + c.yG * green + c.yB * blue + 32768) >> 16),
			Clamp10(((c.cbR * red + c.cbG * green + c.cbB * blue + 32768) >> 16) + 512),
			Clamp10(((c.crR * red + c.crG * green + c.crB * blue + 32768) >> 16) + 512),
		};
	}

	int RoundQ20(int64_t value)
	{
		constexpr int64_t half = 1LL << 19;
		return value >= 0 ? static_cast<int>((value + half) >> 20) :
			-static_cast<int>(((-value) + half) >> 20);
	}

	uint16_t Round12To10(uint16_t value)
	{
		return static_cast<uint16_t>(
			(static_cast<uint32_t>(value) * 1023U + 2047U) / 4095U);
	}

	bool ReadR12BPixel(const uint8_t* source, int x,
		uint16_t& red, uint16_t& green, uint16_t& blue)
	{
		const uint8_t* block = source + static_cast<size_t>(x / 8) * 36;
		auto byte = [block](int word, int index) noexcept
		{
			return block[word * 4 + index];
		};
		auto low = [&byte](int word, int index) noexcept
		{
			return static_cast<uint16_t>(byte(word, index) & 0x0f);
		};
		auto high = [&byte](int word, int index) noexcept
		{
			return static_cast<uint16_t>(byte(word, index) >> 4);
		};
		switch (x % 8)
		{
		case 0:
			red = byte(0, 3) | (low(0, 2) << 8);
			green = high(0, 2) | (static_cast<uint16_t>(byte(0, 1)) << 4);
			blue = byte(0, 0) | (low(1, 3) << 8);
			break;
		case 1:
			red = high(1, 3) | (static_cast<uint16_t>(byte(1, 2)) << 4);
			green = byte(1, 1) | (low(1, 0) << 8);
			blue = high(1, 0) | (static_cast<uint16_t>(byte(2, 3)) << 4);
			break;
		case 2:
			red = byte(2, 2) | (low(2, 1) << 8);
			green = high(2, 1) | (static_cast<uint16_t>(byte(2, 0)) << 4);
			blue = byte(3, 3) | (low(3, 2) << 8);
			break;
		case 3:
			red = high(3, 2) | (static_cast<uint16_t>(byte(3, 1)) << 4);
			green = byte(3, 0) | (low(4, 3) << 8);
			blue = high(4, 3) | (static_cast<uint16_t>(byte(4, 2)) << 4);
			break;
		case 4:
			red = byte(4, 1) | (low(4, 0) << 8);
			green = high(4, 0) | (static_cast<uint16_t>(byte(5, 3)) << 4);
			blue = byte(5, 2) | (low(5, 1) << 8);
			break;
		case 5:
			red = high(5, 1) | (static_cast<uint16_t>(byte(5, 0)) << 4);
			green = byte(6, 3) | (low(6, 2) << 8);
			blue = high(6, 2) | (static_cast<uint16_t>(byte(6, 1)) << 4);
			break;
		case 6:
			red = byte(6, 0) | (low(7, 3) << 8);
			green = high(7, 3) | (static_cast<uint16_t>(byte(7, 2)) << 4);
			blue = byte(7, 1) | (low(7, 0) << 8);
			break;
		default:
			red = high(7, 0) | (static_cast<uint16_t>(byte(8, 3)) << 4);
			green = byte(8, 2) | (low(8, 1) << 8);
			blue = high(8, 1) | (static_cast<uint16_t>(byte(8, 0)) << 4);
			break;
		}
		red = Round12To10(red);
		green = Round12To10(green);
		blue = Round12To10(blue);
		return true;
	}

	bool ReadRgb10(const AnalysisLumaSource& source, int x, int y,
		uint16_t& red, uint16_t& green, uint16_t& blue)
	{
		const uint8_t* row = source.data + static_cast<size_t>(y) * source.rowBytes;
		const uint8_t* pixel = row + static_cast<size_t>(x) * 4;
		switch (source.encoding)
		{
		case VideoFrameEncoding::BGRA_8BIT:
			blue = Expand8To10(pixel[0]);
			green = Expand8To10(pixel[1]);
			red = Expand8To10(pixel[2]);
			return true;
		case VideoFrameEncoding::ARGB_8BIT:
			red = Expand8To10(pixel[1]);
			green = Expand8To10(pixel[2]);
			blue = Expand8To10(pixel[3]);
			return true;
		case VideoFrameEncoding::R210:
		{
			const uint32_t word = ReadBigEndian32(pixel);
			red = static_cast<uint16_t>((word >> 20) & 0x3ff);
			green = static_cast<uint16_t>((word >> 10) & 0x3ff);
			blue = static_cast<uint16_t>(word & 0x3ff);
			return true;
		}
		case VideoFrameEncoding::R10b:
		{
			const uint32_t word = ReadBigEndian32(pixel);
			red = static_cast<uint16_t>((word >> 22) & 0x3ff);
			green = static_cast<uint16_t>((word >> 12) & 0x3ff);
			blue = static_cast<uint16_t>((word >> 2) & 0x3ff);
			return true;
		}
		case VideoFrameEncoding::R10l:
		{
			const uint32_t word = ReadLittleEndian32(pixel);
			red = static_cast<uint16_t>((word >> 22) & 0x3ff);
			green = static_cast<uint16_t>((word >> 12) & 0x3ff);
			blue = static_cast<uint16_t>((word >> 2) & 0x3ff);
			return true;
		}
		case VideoFrameEncoding::R12L:
		{
			const uint8_t* pair = row + static_cast<size_t>(x / 2) * 9;
			if ((x & 1) == 0)
			{
				red = static_cast<uint16_t>(pair[0] | ((pair[1] & 0x0f) << 8));
				green = static_cast<uint16_t>((pair[1] >> 4) | (pair[2] << 4));
				blue = static_cast<uint16_t>(pair[3] | ((pair[4] & 0x0f) << 8));
			}
			else
			{
				red = static_cast<uint16_t>((pair[4] >> 4) | (pair[5] << 4));
				green = static_cast<uint16_t>(pair[6] | ((pair[7] & 0x0f) << 8));
				blue = static_cast<uint16_t>((pair[7] >> 4) | (pair[8] << 4));
			}
			red = Round12To10(red);
			green = Round12To10(green);
			blue = Round12To10(blue);
			return true;
		}
		case VideoFrameEncoding::R12B:
			return ReadR12BPixel(row, x, red, green, blue);
		default:
			return false;
		}
	}
}

bool AnalysisLumaSource::IsValid() const
{
	if (!data || width < 1 || height < 1 || rowBytes == 0)
		return false;
	size_t requiredBytes = 0;
	if (!CheckedMultiply(rowBytes, static_cast<size_t>(height), requiredBytes) ||
		requiredBytes > dataBytes)
		return false;
	if (format == AnalysisLumaFormat::SdrTunnelRgb)
		return DolbyVisionTunnelEncodingSupported(encoding) &&
			(rgbBitAlignment == 2 ||
				(encoding == VideoFrameEncoding::R210 && rgbBitAlignment == 1)) &&
			rowBytes >= static_cast<size_t>(width) * 4;
	if (format == AnalysisLumaFormat::NativeRgb)
	{
		if (encoding == VideoFrameEncoding::R12B ||
			encoding == VideoFrameEncoding::R12L)
			return (width % 8) == 0 &&
				rowBytes >= static_cast<size_t>(width) * 36 / 8;
		return rowBytes >= static_cast<size_t>(width) * 4;
	}
	if (format == AnalysisLumaFormat::NativeYuv422)
	{
		if ((width & 1) != 0)
			return false;
		if (encoding == VideoFrameEncoding::UYVY ||
			encoding == VideoFrameEncoding::HDYC)
			return rowBytes >= static_cast<size_t>(width) * 2;
		return encoding == VideoFrameEncoding::V210 &&
			rowBytes >= ((static_cast<size_t>(width) + 5) / 6) * 16;
	}
	if ((width & 1) != 0 ||
		(format == AnalysisLumaFormat::P010 && (height & 1) != 0) ||
		rowBytes < static_cast<size_t>(width) * 2 ||
		chromaRowBytes < static_cast<size_t>(width) * 2)
		return false;
	size_t chromaBytes = 0;
	const size_t chromaHeight = format == AnalysisLumaFormat::P210 ||
		format == AnalysisLumaFormat::DecodedDolbyVision422 ?
		static_cast<size_t>(height) : static_cast<size_t>(height / 2);
	return CheckedMultiply(chromaRowBytes, chromaHeight, chromaBytes) &&
		requiredBytes <= std::numeric_limits<size_t>::max() - chromaBytes &&
		requiredBytes + chromaBytes <= dataBytes;
}

bool AnalysisLumaSource::MeasureLumaRowContent(int y, int x0, int x1, int step,
    uint16_t threshold, AnalysisLumaRowContent& result) const
{
    result = {};
    if (!IsValid() || y < 0 || y >= height || x0 < 0 || x1 > width ||
        x0 >= x1 || step <= 0 || threshold > 1023)
        return false;
    result.left = width;
    const auto record = [&](int x, uint16_t code) {
        if (code <= threshold) return;
        ++result.samples;
        result.left = (std::min)(result.left, x);
        result.right = x;
    };
    if (format == AnalysisLumaFormat::P010 || format == AnalysisLumaFormat::P210 ||
        format == AnalysisLumaFormat::DecodedDolbyVision422) {
        const auto* row = data + static_cast<size_t>(y) * rowBytes;
        // All three formats use the same upper ten bits, including exact DV
        // truncation. Keep byte reads valid for unaligned/padded source rows.
        for (int x = x0; x < x1; ) {
            record(x, P010Code(row + static_cast<size_t>(x) * 2));
            if (step >= x1 - x) break;
            x += step;
        }
    } else if (step == 2 && x1 - x0 >= 15 && CpuFeatures::SupportsAvx2Kernels()) {
        // A bounded batch keeps the exact phase and inclusive last hit even for odd crops.
        std::array<AnalysisLumaSample, 512> row;
        int x = x0;
        int remaining = 1 + (x1 - 1 - x0) / step;
        while (remaining > 0) {
            const int count = (std::min)(remaining, static_cast<int>(row.size()));
            if (!SampleRow(y, x, step, row.data(), count)) return false;
            for (int i = 0; i < count; ++i) record(x + i * step, row[i].luma);
            remaining -= count;
            if (remaining) x += count * step;
        }
    } else {
        for (int x = x0; x < x1; ) {
            AnalysisLumaSample sample;
            if (!Sample(x, y, sample)) return false;
            record(x, sample.luma);
            if (step >= x1 - x) break;
            x += step;
        }
    }
    return true;
}

bool AnalysisLumaSource::RowWithinLimits(int y, uint16_t lumaMax,
    uint16_t chromaDeviation, bool& withinLimits, size_t& samplesChecked) const
{
    withinLimits = false;
    samplesChecked = 0;
    if (!IsValid() || y < 0 || y >= height || lumaMax > 1023 || chromaDeviation > 512)
        return false;
    const auto inside = [=](const AnalysisLumaSample& sample) {
        return sample.luma <= lumaMax &&
            sample.chromaU >= 512 - chromaDeviation &&
            sample.chromaU <= 512 + chromaDeviation &&
            sample.chromaV >= 512 - chromaDeviation &&
            sample.chromaV <= 512 + chromaDeviation;
    };
    if (format == AnalysisLumaFormat::P010 || format == AnalysisLumaFormat::P210 ||
        format == AnalysisLumaFormat::DecodedDolbyVision422) {
        // Same code readers and chroma footprint as Sample. Validate the
        // immutable source once per row, not again for every native pixel.
        const auto* luma = data + static_cast<size_t>(y) * rowBytes;
        const size_t chromaLine = format == AnalysisLumaFormat::P010 ?
            static_cast<size_t>(y / 2) : static_cast<size_t>(y);
        const auto* chroma = data + rowBytes * static_cast<size_t>(height) +
            chromaLine * chromaRowBytes;
        const auto readCode = format == AnalysisLumaFormat::DecodedDolbyVision422 ?
            DecodedDolbyVisionCode : P010Code;
        for (int x = 0; x < width; ++x) {
            const auto* pair = chroma + static_cast<size_t>(x / 2) * 4;
            const AnalysisLumaSample sample = { readCode(luma + static_cast<size_t>(x) * 2),
                readCode(pair), readCode(pair + 2) };
            ++samplesChecked;
            if (!inside(sample)) return true;
        }
    } else {
        // Packed/RGB inputs retain the canonical format conversion path.
        for (int x = 0; x < width; ++x) {
            AnalysisLumaSample sample;
            if (!Sample(x, y, sample)) return false;
            ++samplesChecked;
            if (!inside(sample)) return true;
        }
    }
    withinLimits = true;
    return true;
}

bool AnalysisLumaSource::Sample(int x, int y, AnalysisLumaSample& result) const
{
	if (!IsValid() || x < 0 || y < 0 || x >= width || y >= height)
		return false;
	return SampleValidated(x, y, result);
}

bool AnalysisLumaSource::SampleNativeRgb10(int x, int y, uint16_t& red,
    uint16_t& green, uint16_t& blue) const
{
    if (format != AnalysisLumaFormat::NativeRgb || !IsValid() ||
        x < 0 || y < 0 || x >= width || y >= height)
        return false;
    return ReadRgb10(*this, x, y, red, green, blue);
}

bool AnalysisLumaSource::SampleRow(int y, int x, int step, AnalysisLumaSample* samples, size_t count) const
{
	if (!samples || !count || step <= 0 || x < 0 || x >= width || y < 0 || y >= height ||
		count - 1 > static_cast<size_t>((width - 1 - x) / step) || !IsValid())
		return false;

    // The UHD subtitle grid samples every fourth pixel. Three samples
    // repeat at the same phase across two six-pixel v210 groups. Decode
    // just their five words, with the same 10-bit masks as ReadNativeYuv422.
    if (step == 4 && format == AnalysisLumaFormat::NativeYuv422 &&
        encoding == VideoFrameEncoding::V210 && x % 6 == 0)
    {
        const auto* group = data + static_cast<size_t>(y) * rowBytes +
            static_cast<size_t>(x / 6) * 16;
        auto code = [](uint32_t word, int shift) {
            return static_cast<uint16_t>((word >> shift) & 0x3ff);
        };
        size_t i = 0;
        for (; i + 3 <= count; i += 3, group += 32)
        {
            const uint32_t a = ReadLittleEndian32(group);
            const uint32_t b = ReadLittleEndian32(group + 8);
            const uint32_t c = ReadLittleEndian32(group + 12);
            const uint32_t d = ReadLittleEndian32(group + 20);
            const uint32_t e = ReadLittleEndian32(group + 24);
            samples[i]     = { code(a, 10), code(a, 0),  code(a, 20) }; // 0
            samples[i + 1] = { code(c, 0),  code(b, 20), code(c, 10) }; // 4
            samples[i + 2] = { code(d, 20), code(d, 10), code(e, 0) };  // 8
        }
        for (; i < count; ++i)
            if (!SampleValidated(x + static_cast<int>(i) * step, y, samples[i])) return false;
        return true;
    }

    // The validated row bounds imply count fits int at step two. Keep
    // dispatch in the baseline object and finish partial groups here.
    if (step == 2 && count >= 8 && CpuFeatures::SupportsAvx2Kernels())
    {
        const int done = AnalysisRow::SamplePairsAvx2(*this, y, x, samples, static_cast<int>(count));
        if (done < 0) return false;
        for (size_t i = static_cast<size_t>(done); i < count; ++i)
            if (!SampleValidated(x + static_cast<int>(i) * step, y, samples[i])) return false;
        return true;
    }

	if (format == AnalysisLumaFormat::NativeRgb &&
		(encoding == VideoFrameEncoding::BGRA_8BIT || encoding == VideoFrameEncoding::ARGB_8BIT))
	{
		const auto* row = data + static_cast<size_t>(y) * rowBytes;
		const bool bgra = encoding == VideoFrameEncoding::BGRA_8BIT;
		const bool bt2020 = colorspace == ColorSpace::BT_2020;
		for (size_t i = 0; i < count; ++i)
		{
			const auto* pixel = row + (static_cast<size_t>(x) + i * step) * 4;
			samples[i] = SampleFullRgb10(Expand8To10(pixel[bgra ? 2 : 1]),
				Expand8To10(pixel[bgra ? 1 : 2]), Expand8To10(pixel[bgra ? 0 : 3]), bt2020);
		}
		return true;
	}

	for (size_t i = 0; i < count; ++i)
		if (!SampleValidated(x + static_cast<int>(i) * step, y, samples[i]))
			return false;
	return true;
}

bool AnalysisLumaSource::SampleValidated(int x, int y, AnalysisLumaSample& result) const
{
	if (format != AnalysisLumaFormat::NativeRgb &&
		format != AnalysisLumaFormat::SdrTunnelRgb)
	{
		if (format == AnalysisLumaFormat::NativeYuv422)
			return ReadNativeYuv422(*this, x, y, result);
		const uint8_t* luma = data + static_cast<size_t>(y) * rowBytes +
			static_cast<size_t>(x) * 2;
		const size_t lumaBytes = rowBytes * static_cast<size_t>(height);
		const size_t chromaLine = format == AnalysisLumaFormat::P210 ||
			format == AnalysisLumaFormat::DecodedDolbyVision422 ?
			static_cast<size_t>(y) : static_cast<size_t>(y / 2);
		const uint8_t* chroma = data + lumaBytes + chromaLine * chromaRowBytes +
			static_cast<size_t>(x / 2) * 4;
		const auto readCode = format == AnalysisLumaFormat::DecodedDolbyVision422 ?
			DecodedDolbyVisionCode : P010Code;
		result.luma = readCode(luma);
		result.chromaU = readCode(chroma);
		result.chromaV = readCode(chroma + 2);
		return true;
	}
	uint16_t red = 0;
	uint16_t green = 0;
	uint16_t blue = 0;
	if (format == AnalysisLumaFormat::SdrTunnelRgb)
	{
		const uint8_t* pixel = data + static_cast<size_t>(y) * rowBytes +
			static_cast<size_t>(x) * 4;
		const uint32_t word = ReadDolbyVisionTunnelWord(pixel, encoding);
		auto channel = [this](uint16_t code)
		{
			const uint8_t byte = static_cast<uint8_t>(rgbBitAlignment == 1 ?
				(code >> 2) : (code & 0xff));
			return range == AnalysisLumaRange::Limited ? uint16_t(byte) << 2 : Expand8To10(byte);
		};
		red = channel(static_cast<uint16_t>((word >> 20) & 0x3ff));
		green = channel(static_cast<uint16_t>((word >> 10) & 0x3ff));
		blue = channel(static_cast<uint16_t>(word & 0x3ff));
	}
	else if (!ReadRgb10(*this, x, y, red, green, blue))
		return false;
	const bool bt2020 = colorspace == ColorSpace::BT_2020;
	const bool limitedRgb = (format == AnalysisLumaFormat::SdrTunnelRgb && range == AnalysisLumaRange::Limited) ||
        (format != AnalysisLumaFormat::SdrTunnelRgb &&
		(encoding == VideoFrameEncoding::R210 ||
		encoding == VideoFrameEncoding::R10b ||
		encoding == VideoFrameEncoding::R10l));
	if (limitedRgb)
	{
        // SDR tunnel bytes use the RGB8 16-235 interval even inside r210.
        // The distinct native DeckLink r210 64-960 convention applies only
        // to ordinary ten-bit capture, not this eight-bit carrier.
        const bool nativeR210Range = format != AnalysisLumaFormat::SdrTunnelRgb &&
            encoding == VideoFrameEncoding::R210;
		const AnalysisRow::RgbCoefficients& coefficients = bt2020 ?
			(nativeR210Range ? AnalysisRow::BT2020_R210 : AnalysisRow::BT2020_R10) :
			(nativeR210Range ? AnalysisRow::BT709_R210 : AnalysisRow::BT709_R10);
		const int r = static_cast<int>(red) - 64;
		const int g = static_cast<int>(green) - 64;
		const int b = static_cast<int>(blue) - 64;
		result.luma = Clamp10(64 + RoundQ20(
			static_cast<int64_t>(coefficients.yR) * r +
			static_cast<int64_t>(coefficients.yG) * g +
			static_cast<int64_t>(coefficients.yB) * b));
		result.chromaU = Clamp10(512 + RoundQ20(
			static_cast<int64_t>(coefficients.cbR) * r +
			static_cast<int64_t>(coefficients.cbG) * g +
			static_cast<int64_t>(coefficients.cbB) * b));
		result.chromaV = Clamp10(512 + RoundQ20(
			static_cast<int64_t>(coefficients.crR) * r +
			static_cast<int64_t>(coefficients.crG) * g +
			static_cast<int64_t>(coefficients.crB) * b));
		return true;
	}
	result = SampleFullRgb10(red, green, blue, bt2020);
	return true;
}

const char* AnalysisLumaFormatName(const AnalysisLumaSource& source)
{
	if (source.format == AnalysisLumaFormat::DecodedDolbyVision422)
		return "decoded-dv-12bit-422";
	if (source.format == AnalysisLumaFormat::SdrTunnelRgb)
		return "sdr-tunnel-rgb8";
	if (source.format == AnalysisLumaFormat::NativeRgb)
		return "native-rgb-sparse";
	if (source.format == AnalysisLumaFormat::NativeYuv422)
		return "native-yuv422-sparse";
	return source.format == AnalysisLumaFormat::P210 ? "p210-plane" : "p010-plane";
}
