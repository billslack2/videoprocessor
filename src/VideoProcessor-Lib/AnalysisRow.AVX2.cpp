// Isolated from baseline LTCG. No AVX2 code runs before CPU and OS dispatch.
#ifndef __AVX2__
#error This file requires /arch:AVX2
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "AnalysisRow.h"
#include <immintrin.h>
#include <cstring>
namespace AnalysisRow
{
namespace
{
static_assert(sizeof(AnalysisLumaSample) == 6, "YUV triples must be tightly packed");

// v210 stores six pixels in four words. Read exactly two whole groups,
// selecting the even or odd luma and the shared chroma of each pair.
template <bool Odd> static size_t UnpackV210(const uint8_t *src, AnalysisLumaSample *dst, size_t n)
{
    const auto a = _mm256_setr_epi32(Odd ? 1 : 0, 0, 0, Odd ? 2 : 1, 1, 2, 3, 2);
    const auto b = _mm256_setr_epi32(3, Odd ? 5 : 4, 4, 4, Odd ? 6 : 5, 5, 6, 7);
    const auto c = _mm256_setr_epi32(Odd ? 0 : 10, 0, 20, Odd ? 10 : 20, 10, 0, Odd ? 20 : 0, 20);
    const auto e = _mm256_setr_epi32(10, Odd ? 0 : 10, 0, 20, Odd ? 10 : 20, 10, 0, Odd ? 20 : 0);
    const auto mask = _mm256_set1_epi32(1023);
    size_t i = 0;
    for (; i + 6 <= n; i += 6, src += 32)
    {
        auto w = _mm256_loadu_si256((const __m256i *)src);
        auto lo = _mm256_and_si256(_mm256_srlv_epi32(_mm256_permutevar8x32_epi32(w, a), c), mask);
        auto hi = _mm256_and_si256(_mm256_srlv_epi32(_mm256_permutevar8x32_epi32(w, b), e), mask);
        auto packed = _mm256_permute4x64_epi64(_mm256_packus_epi32(lo, hi), 0xd8);
        std::memcpy(dst + i, &packed, 32);
        uint32_t u, v;
        std::memcpy(&u, src + 24, 4);
        std::memcpy(&v, src + 28, 4);
        dst[i + 5].chromaU = (u >> 20) & 1023;
        dst[i + 5].chromaV = (v >> 10) & 1023;
    }
    return i;
}
size_t ReadV210(const uint8_t *src, AnalysisLumaSample *dst, size_t n, bool odd)
{
    return odd ? UnpackV210<true>(src, dst, n) : UnpackV210<false>(src, dst, n);
}

static inline void StoreEightSamples(AnalysisLumaSample *out, __m256i y, __m256i uv)
{
    // One 32-bit lane per sampled pixel. Pack eight complete 16-bit YUV triples.
    auto Shuffle = [](__m256i v, __m128i i) {
        return _mm256_shuffle_epi8(v, _mm256_broadcastsi128_si256(i));
    };
    const char z = -1;
    const auto a =
        _mm256_or_si256(Shuffle(y, _mm_setr_epi8(0, 1, z, z, z, z, 4, 5, z, z, z, z, 8, 9, z, z)),
                        Shuffle(uv, _mm_setr_epi8(z, z, 0, 1, 2, 3, z, z, 4, 5, 6, 7, z, z, 8, 9)));
    const auto b =
        _mm256_or_si256(Shuffle(y, _mm_setr_epi8(z, z, 12, 13, z, z, z, z, z, z, z, z, z, z, z, z)),
                        Shuffle(uv, _mm_setr_epi8(10, 11, z, z, 12, 13, 14, 15, z, z, z, z, z, z, z, z)));
    auto bytes = reinterpret_cast<uint8_t *>(out);
    _mm_storeu_si128((__m128i *)bytes, _mm256_castsi256_si128(a));
    _mm_storel_epi64((__m128i *)(bytes + 16), _mm256_castsi256_si128(b));
    _mm_storeu_si128((__m128i *)(bytes + 24), _mm256_extracti128_si256(a, 1));
    _mm_storel_epi64((__m128i *)(bytes + 40), _mm256_extracti128_si256(b, 1));
}
template <bool packed, bool odd>
int UnpackYuv(const uint8_t *yp, const uint8_t *cp, AnalysisLumaSample *dst, int n)
{
    int i = 0;
    for (; i + 8 <= n; i += 8)
    {
        auto d = _mm256_loadu_si256((const __m256i *)(yp + size_t(i) * 4));
        auto y = packed
                     ? _mm256_slli_epi32(
                           _mm256_and_si256(_mm256_srli_epi32(d, odd ? 24 : 8), _mm256_set1_epi32(255)), 2)
                     : _mm256_and_si256(_mm256_srli_epi32(d, odd ? 22 : 6), _mm256_set1_epi32(1023));
        auto uv = packed ? _mm256_slli_epi16(_mm256_and_si256(d, _mm256_set1_epi32(0x00ff00ff)), 2)
                         : _mm256_srli_epi16(_mm256_loadu_si256((const __m256i *)(cp + size_t(i) * 4)), 6);
        StoreEightSamples(dst + i, y, uv);
    }
    return i;
}
int ReadYuv(const AnalysisLumaSource &s, int y, int x, AnalysisLumaSample *dst, int n)
{
    const auto p = s.data + s.rowBytes * y + size_t(x / 2) * 4;
    if (s.format == AnalysisLumaFormat::NativeYuv422)
        return (x & 1) ? UnpackYuv<true, true>(p, nullptr, dst, n)
                       : UnpackYuv<true, false>(p, nullptr, dst, n);
    const auto c = s.data + s.rowBytes * s.height +
                   s.chromaRowBytes * (s.format == AnalysisLumaFormat::P010 ? y / 2 : y) +
                   size_t(x / 2) * 4;
    return (x & 1) ? UnpackYuv<false, true>(p, c, dst, n) : UnpackYuv<false, false>(p, c, dst, n);
}

using V = __m256i;
using F = AnalysisLumaFormat;
using E = VideoFrameEncoding;
using R = AnalysisLumaRange;
inline V Splat(int a)
{
    return _mm256_set1_epi32(a);
}
inline V add(V a, V b)
{
    return _mm256_add_epi32(a, b);
}
inline V sub(V a, V b)
{
    return _mm256_sub_epi32(a, b);
}
inline V mul(V a, int b)
{
    return _mm256_mullo_epi32(a, Splat(b));
}
inline V Mask(V a, int mask)
{
    return _mm256_and_si256(a, Splat(mask));
}
inline V ReverseBytes(V a)
{
    return _mm256_shuffle_epi8(a, _mm256_broadcastsi128_si256(
                                      _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)));
}
// (x * 1023 + 127) / 255 is 4*x plus three unit steps.
inline V Scale8(V a)
{
    return sub(sub(sub(_mm256_slli_epi32(a, 2), _mm256_cmpgt_epi32(a, Splat(42))),
                   _mm256_cmpgt_epi32(a, Splat(127))),
               _mm256_cmpgt_epi32(a, Splat(212)));
}
// Exact division by 4095 over the 12-bit input domain.
inline V Scale12(V a)
{
    auto m = add(mul(a, 1023), Splat(2047));
    return _mm256_srli_epi32(add(add(m, Splat(1)), _mm256_srli_epi32(m, 12)), 12);
}
inline V Read12(V a, V b, V offset)
{
    auto hi = _mm256_or_si256(_mm256_sllv_epi32(b, sub(Splat(32), offset)),
                              _mm256_srlv_epi32(b, sub(offset, Splat(32))));
    return Scale12(Mask(_mm256_or_si256(_mm256_srlv_epi32(a, offset), hi), 4095));
}
// Inputs are at most ten bits. Even the largest absolute coefficient
// sum times 1023 fits signed int32. Add the sign mask for negative
// Q20 ties to match the scalar round-away-from-zero rule.
template <bool full> inline V ColorChannel(V r, V g, V b, int a, int u, int v, int bias)
{
    V n = add(mul(r, a), add(mul(g, u), mul(b, v)));
    V rounded = full ? _mm256_srai_epi32(add(n, Splat(32768)), 16)
                     : _mm256_srai_epi32(add(add(n, Splat(524288)), _mm256_srai_epi32(n, 31)), 20);
    return _mm256_min_epi32(Splat(1023), _mm256_max_epi32(Splat(0), add(rounded, Splat(bias))));
}
template <bool full, bool wide, bool r210> inline void ConvertRgb(AnalysisLumaSample *dst, V r, V g, V b)
{
    V y, u, v;
    if (full)
    {
        constexpr auto t = wide ? BT2020_FULL : BT709_FULL;
        y = ColorChannel<true>(r, g, b, t.yR, t.yG, t.yB, 0);
        u = ColorChannel<true>(r, g, b, t.cbR, t.cbG, t.cbB, 512);
        v = ColorChannel<true>(r, g, b, t.crR, t.crG, t.crB, 512);
    }
    else
    {
        r = sub(r, Splat(64));
        g = sub(g, Splat(64));
        b = sub(b, Splat(64));
        constexpr auto t = wide ? (r210 ? BT2020_R210 : BT2020_R10) : (r210 ? BT709_R210 : BT709_R10);
        y = ColorChannel<false>(r, g, b, t.yR, t.yG, t.yB, 64);
        u = ColorChannel<false>(r, g, b, t.cbR, t.cbG, t.cbB, 512);
        v = ColorChannel<false>(r, g, b, t.crR, t.crG, t.crB, 512);
    }
    StoreEightSamples(dst, y, _mm256_or_si256(u, _mm256_slli_epi32(v, 16)));
}
inline V LoadWords(const uint8_t *p)
{
    return _mm256_loadu_si256((const V *)p);
}
template <bool full, bool wide>
int UnpackRgb(const AnalysisLumaSource &s, int y, int x, AnalysisLumaSample *dst, int n)
{
    const bool is12 = s.encoding == E::R12B || s.encoding == E::R12L;
    const bool is8 = s.encoding == E::BGRA_8BIT || s.encoding == E::ARGB_8BIT;
    const bool tunnel = s.format == F::SdrTunnelRgb;
    const auto row = s.data + y * s.rowBytes;
    int i = 0;
    for (; i + 8 <= n && (is12 || s.width - x >= 16); i += 8, x += 16)
    {
        V r, g, b;
        if (is12)
        {
            // Each eight-pixel block has nine words. Normalize R12B
            // per word, then select four 36-bit pixels from each block.
            auto p = row + size_t(x / 8) * 36;
            auto EvenWords = [](V a, V b) {
                auto ix = _mm256_setr_epi32(0, 2, 4, 6, 0, 2, 4, 6);
                return _mm256_blend_epi32(_mm256_permutevar8x32_epi32(a, ix),
                                          _mm256_permutevar8x32_epi32(b, ix), 0xf0);
            };
            // Read consecutive dwords 0..7 and 1..8. For odd phases group 1..8
            // already covers all high words. Do not read into the next group.
            auto pair = [](const uint8_t *base, bool odd, V &lo, V &hi) {
                V left = LoadWords(base), right = LoadWords(base + 4);
                lo = odd ? right : left;
                hi = odd ? _mm256_permutevar8x32_epi32(right, _mm256_setr_epi32(1, 2, 3, 4, 5, 6, 7, 7))
                         : right;
            };
            V a, b0, c, d;
            pair(p, x & 1, a, b0);
            pair(p + 36, x & 1, c, d);
            V lo = EvenWords(a, c), hi = EvenWords(b0, d);
            if (s.encoding == E::R12B)
            {
                lo = ReverseBytes(lo);
                hi = ReverseBytes(hi);
            }
            V shift = add(_mm256_setr_epi32(0, 8, 16, 24, 0, 8, 16, 24), Splat((x & 1) * 4));
            r = Read12(lo, hi, shift);
            g = Read12(lo, hi, add(shift, Splat(12)));
            b = Read12(lo, hi, add(shift, Splat(24)));
        }
        else
        {
            auto p = row + size_t(x) * 4;
            auto xy = _mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(LoadWords(p)),
                                                            _mm256_castsi256_ps(LoadWords(p + 32)), 0x88));
            auto a = _mm256_permute4x64_epi64(xy, 0xd8);
            if (is8)
            {
                if (s.encoding == E::BGRA_8BIT)
                {
                    b = Mask(a, 255);
                    g = Mask(_mm256_srli_epi32(a, 8), 255);
                    r = Mask(_mm256_srli_epi32(a, 16), 255);
                }
                else
                {
                    r = Mask(_mm256_srli_epi32(a, 8), 255);
                    g = Mask(_mm256_srli_epi32(a, 16), 255);
                    b = _mm256_srli_epi32(a, 24);
                }
            }
            else
            {
                if (s.encoding != E::R10l)
                    a = ReverseBytes(a);
                if (s.encoding != E::R210 || (tunnel && s.rgbBitAlignment == 1))
                    a = _mm256_srli_epi32(a, 2);
                int mask = tunnel ? 255 : 1023;
                b = Mask(a, mask);
                g = Mask(_mm256_srli_epi32(a, 10), mask);
                r = Mask(_mm256_srli_epi32(a, 20), mask);
            }
            if (is8 || tunnel)
            {
                if (full)
                {
                    r = Scale8(r);
                    g = Scale8(g);
                    b = Scale8(b);
                }
                else
                {
                    r = mul(r, 4);
                    g = mul(g, 4);
                    b = mul(b, 4);
                }
            }
        }
        if (!tunnel && s.encoding == E::R210)
            ConvertRgb<full, wide, true>(dst + i, r, g, b);
        else
            ConvertRgb<full, wide, false>(dst + i, r, g, b);
    }
    return i;
}
int ReadRgb(const AnalysisLumaSource &s, int y, int x, AnalysisLumaSample *dst, int n)
{
    // Native R210/R10 are limited even when a legacy view has unknown
    // range. Tunnel fallback instead follows the explicit 8-bit range.
    const bool full = s.format == F::SdrTunnelRgb
                          ? s.range != R::Limited
                          : s.encoding != E::R210 && s.encoding != E::R10b && s.encoding != E::R10l;
    if (full)
        return s.colorspace == ColorSpace::BT_2020 ? UnpackRgb<true, true>(s, y, x, dst, n)
                                                   : UnpackRgb<true, false>(s, y, x, dst, n);
    return s.colorspace == ColorSpace::BT_2020 ? UnpackRgb<false, true>(s, y, x, dst, n)
                                               : UnpackRgb<false, false>(s, y, x, dst, n);
}

} // namespace

int SamplePairsAvx2(const AnalysisLumaSource &s, int y, int x, AnalysisLumaSample *dst, int n)
{
    switch (s.format)
    {
    case F::P010:
    case F::P210:
    case F::DecodedDolbyVision422:
        return ReadYuv(s, y, x, dst, n);
    case F::NativeYuv422:
        if (s.encoding == E::UYVY || s.encoding == E::HDYC)
            return ReadYuv(s, y, x, dst, n);
        if (s.encoding != E::V210)
            return 0;
        break;
    case F::NativeRgb:
        switch (s.encoding)
        {
        case E::R210:
        case E::R10b:
        case E::R10l:
        case E::BGRA_8BIT:
        case E::ARGB_8BIT:
        case E::R12B:
        case E::R12L:
            break;
        default:
            return 0;
        }
        break;
    case F::SdrTunnelRgb:
        break;
    default:
        return 0;
    }
    const bool v210 = s.format == F::NativeYuv422;
    const int group = v210 ? 6 : (s.encoding == E::R12B || s.encoding == E::R12L ? 8 : 2);
    // Start on the first pair of a packed group without shifting the sampling grid.
    int prefix = 0;
    while (prefix < n && x % group > 1)
    {
        if (!s.Sample(x, y, dst[prefix]))
            return -1;
        ++prefix;
        x += 2;
    }
    if (v210)
    {
        const auto *p = s.data + y * s.rowBytes + size_t(x / 6) * 16;
        return prefix + static_cast<int>(ReadV210(p, dst + prefix, n - prefix, (x & 1) != 0));
    }
    return prefix + ReadRgb(s, y, x, dst + prefix, n - prefix);
}
} // namespace AnalysisRow
