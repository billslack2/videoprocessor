#include "pch.h"
#include "CppUnitTest.h"
#include <AnalysisRow.h>
#include <CpuFeatures.h>
#include <array>
#include <random>
#include <vector>
#include <cstring>
#include <chrono>
#include <sstream>
#include <algorithm>
using namespace Microsoft::VisualStudio::CppUnitTestFramework;
namespace VideoProcessorTest
{
namespace
{
using F = AnalysisLumaFormat;
using E = VideoFrameEncoding;
using R = AnalysisLumaRange;
using Sample = AnalysisLumaSample;
struct Layout
{
    const char *name;
    F format;
    E encoding;
    int alignment = 0;
    bool full = false;
};
constexpr Layout layouts[] = {{"v210", F::NativeYuv422, E::V210},
                              {"UYVY", F::NativeYuv422, E::UYVY},
                              {"HDYC", F::NativeYuv422, E::HDYC},
                              {"P010", F::P010, E::P010},
                              {"P210", F::P210, E::P210},
                              {"DV12", F::DecodedDolbyVision422, E::R210},
                              {"DV12full", F::DecodedDolbyVision422, E::BGRA_8BIT, 0, true},
                              {"BGRA8", F::NativeRgb, E::BGRA_8BIT, 0, true},
                              {"ARGB8", F::NativeRgb, E::ARGB_8BIT, 0, true},
                              {"R210", F::NativeRgb, E::R210},
                              {"R10b", F::NativeRgb, E::R10b},
                              {"R10l", F::NativeRgb, E::R10l},
                              {"R12B", F::NativeRgb, E::R12B, 0, true},
                              {"R12L", F::NativeRgb, E::R12L, 0, true},
                              {"SDRhi", F::SdrTunnelRgb, E::R210, 1},
                              {"SDRlo", F::SdrTunnelRgb, E::R210, 2},
                              {"SDRhiFull", F::SdrTunnelRgb, E::R210, 1, true},
                              {"SDRloFull", F::SdrTunnelRgb, E::R210, 2, true},
                              {"SDRbgra", F::SdrTunnelRgb, E::BGRA_8BIT, 2},
                              {"SDRargb", F::SdrTunnelRgb, E::ARGB_8BIT, 2},
                              {"SDRbgraFull", F::SdrTunnelRgb, E::BGRA_8BIT, 2, true},
                              {"SDRargbFull", F::SdrTunnelRgb, E::ARGB_8BIT, 2, true}};

AnalysisLumaSource MakeSource(const Layout &c, int width, int height, size_t padding)
{
    const bool planar = c.format == F::P010 || c.format == F::P210 || c.format == F::DecodedDolbyVision422;
    const size_t pitch = padding + (planar ? width * 2
                                    : c.format == F::NativeYuv422
                                        ? (c.encoding == E::V210 ? (width + 5) / 6 * 16 : width * 2)
                                    : (c.encoding == E::R12B || c.encoding == E::R12L) ? width / 2 * 9
                                                                                       : width * 4);
    const size_t size = pitch * (height + (planar ? (c.format == F::P010 ? height / 2 : height) : 0));
    AnalysisLumaSource src{
        nullptr, size, width, height, pitch, planar ? pitch : 0, c.format, c.encoding, ColorSpace::BT_2020,
        2};
    src.range = c.full ? R::Full : R::Limited;
    src.rgbBitAlignment = static_cast<uint8_t>(c.alignment);
    return src;
}
bool Same(const Sample &a, const Sample &b)
{
    return a.luma == b.luma && a.chromaU == b.chromaU && a.chromaV == b.chromaV;
}
void CheckRow(const AnalysisLumaSource &src, int y, int x, int step, int n)
{
    std::array<Sample, 962> row{};
    const Sample sentinel{65535, 65535, 65535};
    row[0] = row[n + 1] = sentinel;
    Assert::IsTrue(src.SampleRow(y, x, step, row.data() + 1, n));
    Assert::IsTrue(Same(row[0], sentinel) && Same(row[n + 1], sentinel));
    for (int i = 0; i < n; ++i)
    {
        Sample ref;
        if (!src.Sample(x + i * step, y, ref) || !Same(ref, row[i + 1]))
            Assert::Fail(L"Row brightness or chroma mismatch");
    }
}
void CheckThreshold(const AnalysisLumaSource &src, int y, int x, int end, int step, uint16_t threshold)
{
    AnalysisLumaRowContent expected{}, actual{};
    expected.left = src.width;
    for (int i = x; i < end; i += step)
    {
        Sample ref;
        if (!src.Sample(i, y, ref))
            Assert::Fail(L"Invalid reference source");
        if (ref.luma <= threshold)
            continue;
        ++expected.samples;
        expected.left = (std::min)(expected.left, i);
        expected.right = i;
    }
    Assert::IsTrue(src.MeasureLumaRowContent(y, x, end, step, threshold, actual));
    Assert::IsTrue(actual.samples == expected.samples && actual.left == expected.left &&
                   actual.right == expected.right);
}
} // namespace

TEST_CLASS(AnalysisRowTests){
    public : TEST_METHOD(EveryLayoutMatchesSinglePixelBrightnessAndChromaAcrossPhasesAndTails){
        std::mt19937 rng(9876);
for (const auto &c : layouts)
{
    Logger::WriteMessage(c.name);
    auto src = MakeSource(c, 1552, 6, 19);
    std::vector<uint8_t> bytes(src.dataBytes + 1);
    for (auto &value : bytes)
        value = static_cast<uint8_t>(rng());
    src.data = bytes.data() + 1;
    for (auto cs : {ColorSpace::REC_709, ColorSpace::BT_2020})
    {
        src.colorspace = cs;
        for (int n : {1, 2, 5, 6, 7, 8, 9, 11, 12, 15, 16, 17, 31, 63, 310, 511, 512, 513})
            for (int off = 0; off < 16; ++off)
            {
                int x = off < 8 ? off : src.width - 1 - 2 * (n - 1) - (off - 8);
                CheckRow(src, off % src.height, x, 2, n);
            }
        for (int step : {1, 2, 3, 4})
        {
            CheckRow(src, 5, 3, step, 299);
            for (int threshold : {0, 63, 64, 96, 512, 940, 1023})
                for (int x : {0, 1, 5, 8})
                    CheckThreshold(src, 5, x, src.width - x, step, static_cast<uint16_t>(threshold));
        }
    }
    Sample out[16];
    Assert::IsFalse(src.SampleRow(0, src.width - 30, 2, out, 16));
    --src.dataBytes;
    Assert::IsFalse(src.SampleRow(0, 0, 2, out, 16));
}
} // namespace VideoProcessorTest
TEST_METHOD(V210UhdSubtitleGridMatchesSingleSamplesAtEveryGroupPhaseAndTail)
{
    std::mt19937 rng(2104);
    const Layout layout{"v210", F::NativeYuv422, E::V210};
    for (int width : {3832, 3834, 3836, 3838, 3840})
    {
        auto src = MakeSource(layout, width, 3, 7);
        std::vector<uint8_t> bytes(src.dataBytes + 1);
        for (auto &value : bytes) value = static_cast<uint8_t>(rng());
        src.data = bytes.data() + 1;
        for (int x = 0; x < 12; ++x)
        {
            const int columns = (width - x + 3) / 4;
            CheckRow(src, 2, x, 4, columns);
            CheckRow(src, 1, x, 4, 1);
            CheckRow(src, 1, x, 4, 2);
        }
    }
}
TEST_METHOD(PackedTailsCannotReadBeyondLastAccessiblePage)
{
    SYSTEM_INFO system{};
    GetSystemInfo(&system);
    const auto page = system.dwPageSize;
    auto region =
        static_cast<uint8_t *>(VirtualAlloc(nullptr, page * 2, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    Assert::IsNotNull(region);
    const auto release = [](uint8_t *p) { VirtualFree(p, 0, MEM_RELEASE); };
    std::unique_ptr<uint8_t, decltype(release)> guard(region, release);
    DWORD previous = 0;
    Assert::IsTrue(VirtualProtect(region + page, page, PAGE_NOACCESS, &previous) != FALSE);
    for (size_t i = 0; i < page; ++i)
        region[i] = static_cast<uint8_t>(i * 31);
    for (const auto &c : layouts)
    {
        auto src = MakeSource(c, 104, 2, 0);
        Assert::IsTrue(src.dataBytes < page);
        src.data = region + page - src.dataBytes;
        for (int n = 8; n <= 48; ++n)
        {
            CheckRow(src, 1, src.width - 2 * n, 2, n);
            CheckRow(src, 1, src.width - 2 * n + 1, 2, n);
        }
        if (c.encoding == E::V210 && c.format == F::NativeYuv422)
            for (int x : {0, 6, 12, 18}) CheckRow(src, 1, x, 4, (src.width - x + 3) / 4);
        CheckThreshold(src, 1, 0, src.width, 2, 96);
        if (CpuFeatures::SupportsAvx2Kernels())
        {
            Sample output[32];
            const auto done = AnalysisRow::SamplePairsAvx2(src, 1, 0, output, 32);
            Assert::IsTrue(done >= 24 && done <= 32);
            for (int i = 0; i < done; ++i)
            {
                Sample oracle;
                Assert::IsTrue(src.Sample(i * 2, 1, oracle) && Same(oracle, output[i]));
            }
        }
    }
}
TEST_METHOD(UnknownNativeRangeKeepsEncodingRulesAndInvalidLayoutsFailClosed)
{
    std::array<uint8_t, 512> bytes{};
    for (int i = 0; i < 512; ++i)
        bytes[i] = static_cast<uint8_t>(i * 13);
    for (const auto &c : layouts)
    {
        auto src = MakeSource(c, 48, 2, 0);
        src.data = bytes.data();
        src.range = R::Unknown;
        CheckRow(src, 1, 1, 2, 24);
    }
    auto invalid = MakeSource({"invalid", F::NativeRgb, E::UNKNOWN}, 48, 2, 0);
    invalid.data = bytes.data();
    Sample out[12];
    Assert::IsFalse(invalid.SampleRow(0, 0, 2, out, 12));
}
TEST_METHOD(ReportAnalysisRowDispatchAndProductionFourKTiming)
{
    std::ostringstream text;
    text << "Row dispatch avx2=" << CpuFeatures::SupportsAvx2Kernels()
         << " disabled=" << CpuFeatures::GetDiagnostics().disabledByEnvironment;
    if (CpuFeatures::GetDiagnostics().disabledByEnvironment)
        Assert::IsFalse(CpuFeatures::SupportsAvx2Kernels());
    for (int index : {0, 3, 4, 5, 7, 11, 12, 14})
    {
        auto src = MakeSource(layouts[index], 3840, 2160, 32);
        std::vector<uint8_t> bytes(src.dataBytes);
        std::mt19937 rng(421);
        for (size_t i = 0; i < 2 * src.rowBytes; ++i)
            bytes[i] = static_cast<uint8_t>(rng());
        for (size_t i = 2 * src.rowBytes; i < bytes.size(); i += 2 * src.rowBytes)
            std::memcpy(bytes.data() + i, bytes.data(), 2 * src.rowBytes);
        src.data = bytes.data();
        std::vector<double> timings;
        uint64_t sum = 0;
        Sample buffer[310];
        for (int pass = -1; pass < 11; ++pass)
        {
            const auto started = std::chrono::steady_clock::now();
            for (int y = 67; y < 2093; y += 2)
                for (int x : {2, 3218})
                {
                    if (!src.SampleRow(y, x, 2, buffer, 310))
                        Assert::Fail(L"Side measurement unavailable");
                    for (const auto &v : buffer)
                        sum += v.luma + v.chromaU + v.chromaV;
                }
            for (int y = 2; y < 2158; y += 2)
                if (y < 106 || y >= 2060)
                {
                    AnalysisLumaRowContent row;
                    if (!src.MeasureLumaRowContent(y, 120, 3720, 2, 96, row))
                        Assert::Fail(L"Horizontal measurement unavailable");
                    sum += row.samples + row.left + row.right;
                }
            if (pass >= 0)
                timings.push_back(
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
                        .count());
        }
        std::sort(timings.begin(), timings.end());
        text << " " << layouts[index].name << "_median_ms=" << timings[5] << " peak_ms=" << timings.back()
             << " checksum=" << sum;
    }
    Logger::WriteMessage(text.str().c_str());
}
}
;
}
