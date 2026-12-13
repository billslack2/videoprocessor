#include "pch.h"
#include <vprenderer/PreparedSubtitleBars.h>
#include <future>
#include <cstring>
#include <vprenderer/ActivePictureMeasurementCache.h>
#include <vprenderer/PreparedCropHandoff.h>
#include <vprenderer/AlphaSourceCropPolicy.h>
#include "CppUnitTest.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <sstream>
#include <memory>
#include <vector>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace VideoProcessorTest
{
    namespace
    {
        struct OwnedMeasurementFrame
        {
            std::shared_ptr<const std::vector<uint8_t>> pixels;
            int width = 320, height = 180;
            size_t pitch = 656;

            // Construct each immutable backing before handing it to the cache.
            explicit OwnedMeasurementFrame(int pattern = 0)
            {
                std::vector<uint8_t> bytes(pitch * height * 2 + 32, 0);
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                    {
                        const bool bar = pattern == 0 && (y < 22 || y >= 158);
                        const int code = pattern == 1 || bar ? 64 :
                            300 + (x % 16) * 4 + (y % 8) * 3;
                        Write(bytes, static_cast<size_t>(y) * pitch + x * 2, code);
                    }
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                        Write(bytes, pitch * height + static_cast<size_t>(y) * pitch + x * 2, 512);
                pixels = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
            }

            static void Write(std::vector<uint8_t>& bytes, size_t offset, int code)
            {
                const auto packed = static_cast<uint16_t>(code << 6);
                bytes[offset] = static_cast<uint8_t>(packed);
                bytes[offset + 1] = static_cast<uint8_t>(packed >> 8);
            }

            AnalysisLumaSource Source() const
            {
                AnalysisLumaSource source{ pixels->data(), pixels->size(), width, height,
                    pitch, pitch, AnalysisLumaFormat::P010, VideoFrameEncoding::V210,
                    ColorSpace::REC_709, 17 };
                source.backingOwner = pixels;
                source.range = AnalysisLumaRange::Limited;
                return source;
            }
        };

        ActivePictureFrameIdentity Identity()
        {
            return { 1, 42, 1042, 17500000, 2, 3, 4, 5 };
        }

        ActivePictureBounds Scope()
        {
            return { 0, 22, 320, 158, 320, 180, 320.0 / 136.0,
                ActivePictureBounds::BarAxes::TOP_BOTTOM };
        }

#define CHECK_FIELD(field) Assert::IsTrue(actual.field == expected.field)
        void SameBounds(const ActivePictureBounds& actual, const ActivePictureBounds& expected)
        {
            CHECK_FIELD(left); CHECK_FIELD(top); CHECK_FIELD(right); CHECK_FIELD(bottom);
            CHECK_FIELD(rasterWidth); CHECK_FIELD(rasterHeight); CHECK_FIELD(aspectRatio);
            CHECK_FIELD(trustedBarAxes);
        }

        void SameEdge(const ActivePictureEdgeEvidence& actual, const ActivePictureEdgeEvidence& expected)
        {
            CHECK_FIELD(barPixels); CHECK_FIELD(distributedSupportDepthRowsByQuartile);
            CHECK_FIELD(blackFraction); CHECK_FIELD(lumaFloor); CHECK_FIELD(lumaP90);
            CHECK_FIELD(lumaDispersion); CHECK_FIELD(texture); CHECK_FIELD(neutralChromaFraction);
            CHECK_FIELD(innerBoundaryContrast); CHECK_FIELD(rgbBoundaryContrast);
            CHECK_FIELD(continuity); CHECK_FIELD(confidence);
            CHECK_FIELD(trusted);
        }

        void SameSideProbe(const ActivePictureSideProbe& actual, const ActivePictureSideProbe& expected)
        {
            CHECK_FIELD(evaluated);
            for (size_t i = 0; i < actual.cells.size(); ++i)
            {
                CHECK_FIELD(cells[i].strong); CHECK_FIELD(cells[i].nonBlack);
                CHECK_FIELD(cells[i].meanLuma); CHECK_FIELD(cells[i].peakLuma);
            }
        }

        void SameVerticalProfile(const ActivePictureVerticalBarProfile& actual,
            const ActivePictureVerticalBarProfile& expected)
        {
            CHECK_FIELD(evaluated); CHECK_FIELD(completed); CHECK_FIELD(clean);
            CHECK_FIELD(apertureTop); CHECK_FIELD(apertureBottom); CHECK_FIELD(samples);
            CHECK_FIELD(referenceY); CHECK_FIELD(referenceU); CHECK_FIELD(referenceV);
            CHECK_FIELD(firstMismatchX); CHECK_FIELD(firstMismatchY); CHECK_FIELD(maxLumaDelta);
            CHECK_FIELD(maxChromaDelta); CHECK_FIELD(mismatchSamples); CHECK_FIELD(boundaryMismatchSamples);
            CHECK_FIELD(deepMismatchSamples); CHECK_FIELD(topFirstMismatchY); CHECK_FIELD(topLastMismatchY);
            CHECK_FIELD(bottomFirstMismatchY); CHECK_FIELD(bottomLastMismatchY); CHECK_FIELD(reason);
        }

        void SameNomination(const RememberedEdgeReturnNomination& actual,
            const RememberedEdgeReturnNomination& expected)
        {
            CHECK_FIELD(available); CHECK_FIELD(historyId); CHECK_FIELD(historyRevision);
            CHECK_FIELD(sourceGeneration); CHECK_FIELD(confirmedSceneCount);
            CHECK_FIELD(lastIndependentNativeSequence); CHECK_FIELD(lastIndependentNativeTickMs);
            CHECK_FIELD(matchedEdge); CHECK_FIELD(observedEdgeCoordinate); CHECK_FIELD(sceneId);
            CHECK_FIELD(sourceSequence); CHECK_FIELD(timestampMs); CHECK_FIELD(rendererGeneration);
            CHECK_FIELD(viewportGeneration); CHECK_FIELD(sourceFormatGeneration); CHECK_FIELD(policyGeneration);
            CHECK_FIELD(shadowOnly); CHECK_FIELD(guarded);
            SameBounds(actual.establishedBase, expected.establishedBase);
            SameBounds(actual.rememberedBounds, expected.rememberedBounds);
        }
        void SamePicture(const ActivePictureEvidence& actual, const ActivePictureEvidence& expected)
        {
            CHECK_FIELD(available); CHECK_FIELD(classification); CHECK_FIELD(axisEvidence);
            CHECK_FIELD(lumaSamples); CHECK_FIELD(chromaSamples); CHECK_FIELD(reason);
            CHECK_FIELD(authorityOrigin);
            SameBounds(actual.proposedBounds, expected.proposedBounds);
            SameBounds(actual.trustedBounds, expected.trustedBounds);
            SameEdge(actual.left, expected.left); SameEdge(actual.top, expected.top);
            SameEdge(actual.right, expected.right); SameEdge(actual.bottom, expected.bottom);
            SameSideProbe(actual.leftSideProbe, expected.leftSideProbe);
            SameSideProbe(actual.rightSideProbe, expected.rightSideProbe);
            SameVerticalProfile(actual.verticalBarProfile, expected.verticalBarProfile);
            SameVerticalProfile(actual.verticalBarGuardProfile, expected.verticalBarGuardProfile);
            CHECK_FIELD(sparseTransitionProof.available); CHECK_FIELD(sparseTransitionProof.referenceId);
            CHECK_FIELD(sparseTransitionProof.sourceGeneration); CHECK_FIELD(sparseTransitionProof.sourceSequence);
            SameBounds(actual.sparseTransitionProof.establishedBase, expected.sparseTransitionProof.establishedBase);
            SameBounds(actual.sparseTransitionProof.guardedBounds, expected.sparseTransitionProof.guardedBounds);
            CHECK_FIELD(rememberedEdgeReturnProof.available); CHECK_FIELD(rememberedEdgeReturnProof.sourceSequence);
            CHECK_FIELD(rememberedEdgeReturnProof.timestampMs); CHECK_FIELD(rememberedEdgeReturnProof.guarded);
            SameNomination(actual.rememberedEdgeReturnProof.nomination, expected.rememberedEdgeReturnProof.nomination);
            SameBounds(actual.rememberedEdgeReturnProof.presentationBounds, expected.rememberedEdgeReturnProof.presentationBounds);
        }

        void SameGlobal(const ActivePictureGlobalNearBlackEvidence& actual,
            const ActivePictureGlobalNearBlackEvidence& expected)
        {
            CHECK_FIELD(evaluated); CHECK_FIELD(lumaP90); CHECK_FIELD(lumaCutoff);
            CHECK_FIELD(nearBlack); CHECK_FIELD(lumaSamples);
        }

        void SameDarkness(const ActivePictureArDarknessEvidence& actual,
            const ActivePictureArDarknessEvidence& expected)
        {
            SameGlobal(actual.global, expected.global);
            CHECK_FIELD(distributedDarkPicture); CHECK_FIELD(texturedTiles); CHECK_FIELD(texturedQuadrants);
            CHECK_FIELD(barFloor); CHECK_FIELD(pictureMedian); CHECK_FIELD(tileMedianSpread); CHECK_FIELD(lumaSamples);
            Assert::IsTrue(actual.EffectiveNearBlack() == expected.EffectiveNearBlack());
        }

        void SameVisibleExtent(const ActivePictureVisibleExtentDiagnostic& actual,
            const ActivePictureVisibleExtentDiagnostic& expected)
        {
            CHECK_FIELD(available); CHECK_FIELD(coordinate); CHECK_FIELD(firstX); CHECK_FIELD(firstY);
            CHECK_FIELD(firstLuma); CHECK_FIELD(firstU); CHECK_FIELD(firstV); CHECK_FIELD(firstReason);
            CHECK_FIELD(firstLine); CHECK_FIELD(secondLine); CHECK_FIELD(firstLineSupport); CHECK_FIELD(secondLineSupport);
            CHECK_FIELD(peakLuma); CHECK_FIELD(peakChromaDelta); CHECK_FIELD(sampleStep); CHECK_FIELD(depthSamples);
            CHECK_FIELD(lumaCutoff); CHECK_FIELD(presentationMargin);
        }
        void SameRetention(const ActivePicturePresentationRetentionEvidence& actual,
            const ActivePicturePresentationRetentionEvidence& expected)
        {
            CHECK_FIELD(analysisValid); CHECK_FIELD(presentationValid); CHECK_FIELD(globalLumaP90);
            CHECK_FIELD(globalNearBlack); CHECK_FIELD(distributedDarkPicture);
            CHECK_FIELD(proposedBoundsAvailable); CHECK_FIELD(proposedBoundsContained);
            CHECK_FIELD(samplingReaffirmed); CHECK_FIELD(partialSamplingEvaluated);
            CHECK_FIELD(partialSamplingReaffirmed); CHECK_FIELD(samplingEquivalent);
            CHECK_FIELD(samplingStripPeakY); CHECK_FIELD(samplingStripPeakChromaDelta);
            CHECK_FIELD(samplingStripConflict); CHECK_FIELD(presentationBlackFloor);
            CHECK_FIELD(presentationBlackThreshold); CHECK_FIELD(relocatedOverlayExclusionEvaluated);
            CHECK_FIELD(relocatedOverlayResidualsExcluded); CHECK_FIELD(excludedBandsPixelSafe);
            CHECK_FIELD(excludedHorizontalBandsPixelSafe); CHECK_FIELD(excludedVerticalBandsPixelSafe);
            CHECK_FIELD(expansionStripsAvailable); CHECK_FIELD(currentlyPixelSafe);
            CHECK_FIELD(outwardVisibleBoundsAvailable); CHECK_FIELD(lumaSamples); CHECK_FIELD(chromaSamples);
            CHECK_FIELD(reason);
            Assert::IsTrue(actual.CanRetainPresentation() == expected.CanRetainPresentation());
            SameBounds(actual.expansionBase, expected.expansionBase);
            SameBounds(actual.expansionCandidate, expected.expansionCandidate);
            SameBounds(actual.outwardVisibleBounds, expected.outwardVisibleBounds);
            SamePicture(actual.activePicture, expected.activePicture);
            SameVisibleExtent(actual.visibleLeft, expected.visibleLeft); SameVisibleExtent(actual.visibleTop, expected.visibleTop);
            SameVisibleExtent(actual.visibleRight, expected.visibleRight); SameVisibleExtent(actual.visibleBottom, expected.visibleBottom);
            SameEdge(actual.excludedLeft, expected.excludedLeft); SameEdge(actual.excludedTop, expected.excludedTop);
            SameEdge(actual.excludedRight, expected.excludedRight); SameEdge(actual.excludedBottom, expected.excludedBottom);
            SameEdge(actual.expandingLeft, expected.expandingLeft); SameEdge(actual.expandingTop, expected.expandingTop);
            SameEdge(actual.expandingRight, expected.expandingRight); SameEdge(actual.expandingBottom, expected.expandingBottom);
        }
#undef CHECK_FIELD

        void SameAsDirect(ActivePictureMeasurementCache& cache, const AnalysisLumaSource& source,
            const ActivePictureBounds& bounds = Scope())
        {
            SameGlobal(cache.GlobalNearBlack(), EvaluateActivePictureGlobalNearBlack(source));
            const auto native = ExtractActivePictureEvidence(source);
            SamePicture(cache.Picture(), native);
            SameDarkness(cache.ArDarkness(), EvaluateActivePictureArDarkness(source, native));
            SameRetention(cache.Retention(bounds), EvaluateActivePicturePresentationRetention(source, bounds));
        }

        void Counts(const ActivePictureMeasurementCache& cache, size_t requests, size_t hits)
        {
            const auto& stats = cache.Snapshot();
            Assert::IsTrue(stats.globalRequests == requests && stats.globalHits == hits);
            Assert::IsTrue(stats.pictureRequests == requests && stats.pictureHits == hits);
            Assert::IsTrue(stats.retentionRequests == requests && stats.retentionHits == hits);
        }

        struct Owned4kMeasurementFrame
        {
            static constexpr int Width = 3840, Height = 2160, Top = 260, Bottom = 1900;
            std::shared_ptr<const std::vector<uint8_t>> pixels;
            AnalysisLumaFormat format;
            size_t pitch;
            Owned4kMeasurementFrame(AnalysisLumaFormat representation, int pattern) : format(representation),
                pitch(size_t(Width) * (format == AnalysisLumaFormat::NativeRgb ? 4 : 2))
            {
                const int chromaRows = format == AnalysisLumaFormat::P010 ? Height / 2 : Height;
                std::vector<uint8_t> bytes(pitch * (format == AnalysisLumaFormat::NativeRgb ? Height : Height + chromaRows));
                for (int y = 0; y < Height; ++y) for (int x = 0; x < Width; ++x)
                {
                    const int top = pattern == 4 ? 200 : Top, bottom = pattern == 4 ? 1960 : Bottom;
                    const bool picture = pattern == 1 || (y >= top && y < bottom);
                    int code = picture ? 300 + (x % 16) * 4 + (y % 8) * 3 : 64;
                    if (pattern == 2 && picture)
                    {
                        const int innerTop = Top + (Bottom - Top) / 10;
                        const int innerHeight = (Bottom - Top) * 8 / 10;
                        const int gridX = (std::max)(0, (std::min)(23, (x - Width / 20) * 24 / (Width * 9 / 10)));
                        const int gridY = (std::max)(0, (std::min)(23, (y - innerTop) * 24 / innerHeight));
                        const bool lower = (gridX / 6 == 0 && gridY / 6 == 0) || (gridX / 6 == 3 && gridY / 6 == 3);
                        code = gridX % 6 < 4 ? (lower ? 80 : 96) : (lower ? 68 : 84);
                    }
                    if (pattern == 3 && x >= 1360 && x < 2480 && y >= 1740 && y < Bottom) code = 64;
                    if (pattern == 3 && x >= 1420 && x < 2420 && y >= 1860 && y < 1950 && (x / 16) % 2 == 0) code = 700;
                    const size_t offset = size_t(y) * pitch + size_t(x) * (format == AnalysisLumaFormat::NativeRgb ? 4 : 2);
                    if (format == AnalysisLumaFormat::NativeRgb)
                    {
                        const auto gray = static_cast<uint8_t>((std::max)(0, (std::min)(255, (code - 64) * 255 / 876)));
                        bytes[offset] = bytes[offset + 1] = bytes[offset + 2] = gray; bytes[offset + 3] = 255;
                    }
                    else OwnedMeasurementFrame::Write(bytes, offset, code);
                }
                if (format != AnalysisLumaFormat::NativeRgb)
                    for (int y = 0; y < chromaRows; ++y) for (int x = 0; x < Width; ++x)
                        OwnedMeasurementFrame::Write(bytes, pitch * Height + size_t(y) * pitch + size_t(x) * 2, 512);
                pixels = std::make_shared<const std::vector<uint8_t>>(std::move(bytes));
            }
            AnalysisLumaSource Source() const
            {
                AnalysisLumaSource source{ pixels->data(), pixels->size(), Width, Height, pitch,
                    format == AnalysisLumaFormat::NativeRgb ? 0 : pitch, format,
                    format == AnalysisLumaFormat::NativeRgb ? VideoFrameEncoding::BGRA_8BIT : VideoFrameEncoding::V210,
                    ColorSpace::REC_709, Identity().transportGeneration };
                source.range = format == AnalysisLumaFormat::NativeRgb ? AnalysisLumaRange::Full : AnalysisLumaRange::Limited;
                source.backingOwner = pixels; return source;
            }
            static ActivePictureBounds Bounds()
            { return { 0, Top, Width, Bottom, Width, Height, double(Width) / (Bottom - Top), ActivePictureBounds::BarAxes::TOP_BOTTOM }; }
        };

        // Independent column walk from the deployed 8630e1c6 worker.
        PreparedSubtitleBars::SideContent ReferenceSide(const AnalysisLumaSource& source,
            int begin, int end, int limit)
        {
            const int y0 = source.height / 32, y1 = source.height - y0;
            const int dx = (std::max)(1, source.width / 1920);
            const int dy = (std::max)(1, source.height / 1080);
            int first = source.width, last = 0, columns = 0;
            for (int x = begin; x < end; x += dx)
            {
                int top = source.height, bottom = 0, count = 0;
                for (int y = y0; y < y1; y += dy)
                {
                    AnalysisLumaSample pixel;
                    if (!source.Sample(x, y, pixel)) throw std::runtime_error("Invalid reference sample");
                    if (pixel.luma <= limit) continue;
                    ++count;
                    top = (std::min)(top, y);
                    bottom = (std::max)(bottom, y);
                }
                if (count < (std::max)(8, (y1 - y0) / dy / 192) ||
                    bottom - top < (std::max)(16, source.height / 48)) continue;
                ++columns;
                first = (std::min)(first, x);
                last = (std::max)(last, x + dx);
            }
            if (columns < 2) return {};
            return { first, last, true };
        }

        void SameSide(const PreparedSubtitleBars::SideContent& oldSide,
            const PreparedSubtitleBars::SideContent& newSide)
        {
            Assert::IsTrue(oldSide.present == newSide.present &&
                oldSide.first == newSide.first && oldSide.end == newSide.end);
        }

        struct MeasurementRun
        {
            ActivePictureGlobalNearBlackEvidence global;
            ActivePictureArDarknessEvidence darkness;
            ActivePicturePresentationRetentionEvidence retention;
            ActivePictureMeasurementCache::Statistics scans;
        };
        MeasurementRun BaselineLiveMeasurements(const AnalysisLumaSource& source, const ActivePictureBounds& bounds)
        {
            MeasurementRun result;
            result.global = EvaluateActivePictureGlobalNearBlack(source);
            result.retention = EvaluateActivePicturePresentationRetention(source, bounds);
            result.darkness = EvaluateActivePictureArDarkness(source, result.retention.activePicture, result.global);
            return result;
        }
        MeasurementRun CachedLiveMeasurements(const AnalysisLumaSource& source, const ActivePictureBounds& bounds)
        {
            ActivePictureMeasurementCache cache;
            cache.Begin(source, Identity(), 7, 8);
            MeasurementRun result;
            result.global = cache.GlobalNearBlack();
            result.retention = cache.Retention(bounds);
            result.darkness = cache.ArDarkness();
            result.scans = cache.Snapshot();
            return result;
        }
        void SameRun(const MeasurementRun& actual, const MeasurementRun& expected)
        {
            SameGlobal(actual.global, expected.global);
            SameDarkness(actual.darkness, expected.darkness);
            SameRetention(actual.retention, expected.retention);
        }
        double TimedRun(const std::function<MeasurementRun()>& run, MeasurementRun& result)
        {
            const auto started = std::chrono::steady_clock::now();
            result = run();
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        }
        double Percentile(std::vector<double> values, double percentile)
        {
            std::sort(values.begin(), values.end());
            return values[static_cast<size_t>(std::ceil((values.size() - 1) * percentile))];
        }
        void ChangedContextIsFresh(const AnalysisLumaSource& original,
            const AnalysisLumaSource& changed, const ActivePictureFrameIdentity& identity,
            const ActivePictureFrameIdentity& changedIdentity, uint64_t policy = 7, uint64_t continuity = 8)
        {
            ActivePictureMeasurementCache cache;
            cache.Begin(original, identity, 7, 8);
            SameAsDirect(cache, original);
            cache.Begin(changed, changedIdentity, policy, continuity);
            SameAsDirect(cache, changed);
            Counts(cache, 2, 0);
        }
    }

    TEST_CLASS(ActivePictureMeasurementCacheTests)
    {
    public:
        TEST_METHOD(BarRowBatchesKeepColumnRulesAcrossBoundaries)
        {
            // Two columns straddling the 512-sample batch boundary. Independent
            // threshold, span, count and chroma-only controls with padded pitch.
            const int w = 1400, h = 180, pitch = 2 * w + 24;
            for (int variant = 0; variant < 6; ++variant)
            {
                auto data = std::make_shared<std::vector<uint8_t>>(pitch * h * 2, 0);
                for (int y = 0; y < h; ++y)
                    for (int x = 0; x < w; ++x)
                    {
                        const bool line = x == 512 || x == 513;
                        const bool hit = line && ((y >= 10 && y < 17) || y == 26);
                        const bool exclude = x == 513 && ((variant == 1 && y == 26) ||
                            (variant == 2 && y == 14) || variant == 3);
                        const int code = hit && !exclude && variant != 4 ? 97 : 96;
                        OwnedMeasurementFrame::Write(*data, y * pitch + 2 * x,
                            variant == 1 && x == 513 && y == 25 ? 97 : code);
                        OwnedMeasurementFrame::Write(*data, (y + h) * pitch + 2 * x,
                            line && variant != 5 ? (x % 2 ? 920 : 100) : 512);
                    }
                AnalysisLumaSource src{ data->data(), data->size(), w, h, pitch, pitch,
                    AnalysisLumaFormat::P210, VideoFrameEncoding::P210, ColorSpace::BT_2020, 1 };
                src.backingOwner = data;
                for (int end : { 1, 2, 513, 514, 1032, w - 1 })
                {
                    auto side = PreparedSubtitleBars::MeasureSide(src, 1, end, 96);
                    SameSide(ReferenceSide(src, 1, end, 96), side);
                    Assert::IsTrue(side.present == ((variant == 0 || variant == 5) && end >= 514));
                    if (side.present) Assert::IsTrue(side.first == 512 && side.end == 514);
                }
            }
        }

        TEST_METHOD(BarRowsPreserveNativeV210ColorAndFourKSideTiming)
        {
            // Synthetic geometry from the live incident, not a captured replay.
            const int w = 3840, h = 2160, pitch = w / 6 * 16 + 32;
            auto data = std::make_shared<std::vector<uint8_t>>(pitch * h, 0);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; x += 6)
                {
                    const bool inside = x >= 624 && x < 3216 && y >= 108 && y < 2058;
                    const bool line = (x == 120 || x == 3534) && y >= 210 && y < 1800;
                    const uint32_t luma = inside ? 480 : line ? 97 : 64;
                    const uint32_t u = (x / 6 + y) % 2 ? 400 : 640;
                    const uint32_t v = (x / 6 + y) % 2 ? 700 : 390;
                    const uint32_t words[] = { u | luma << 10 | v << 20, luma | u << 10 | luma << 20,
                        v | luma << 10 | u << 20, luma | v << 10 | luma << 20 };
                    std::memcpy(data->data() + y * pitch + x / 6 * 16, words, sizeof(words));
                }
            AnalysisLumaSource src{ data->data(), data->size(), w, h, pitch, 0,
                AnalysisLumaFormat::NativeYuv422, VideoFrameEncoding::V210, ColorSpace::BT_2020, 2 };
            src.backingOwner = data;
            for (int step : { 1, 2, 3, 4 })
            {
                std::array<AnalysisLumaSample, 512> row;
                Assert::IsTrue(src.SampleRow(223, 3, step, row.data(), row.size()));
                for (int i = 0; i < 512; ++i)
                {
                    AnalysisLumaSample single;
                    Assert::IsTrue(src.Sample(3 + i * step, 223, single));
                    Assert::IsTrue(row[i].luma == single.luma && row[i].chromaU == single.chromaU &&
                        row[i].chromaV == single.chromaV);
                }
            }
            const ActivePictureBounds box{ 624, 108, 3216, 2058, w, h, 0.0,
                ActivePictureBounds::BarAxes::TOP_BOTTOM };
            const auto bars = PreparedSubtitleBars::Measure(src, Identity(), box, 1, 1, true);
            Assert::IsTrue(bars.complete && bars.left && bars.right &&
                bars.leftEdge == 120 && bars.rightEdge == 3540);
            for (int limit : { 63, 64, 96, 97, 1023 })
                for (int start : { 1, 2, 3, 3217, 3218 })
                {
                    const int end = start < 624 ? 621 : 3838;
                    SameSide(ReferenceSide(src, start, end, limit),
                        PreparedSubtitleBars::MeasureSide(src, start, end, limit));
                }
            using Pair = std::array<PreparedSubtitleBars::SideContent, 2>;
            Pair oldResult{}, newResult{};
            const auto timed = [&](bool old) {
                auto& result = old ? oldResult : newResult;
                auto scan = old ? ReferenceSide : PreparedSubtitleBars::MeasureSide;
                const auto begin = std::chrono::steady_clock::now();
                result[0] = scan(src, 2, 622, 96);
                result[1] = scan(src, 3218, 3838, 96);
                return std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - begin).count();
            };
            std::vector<double> before, after;
            for (int n = 0; n < 21; ++n)
            {
                if (n % 2) { before.push_back(timed(true)); after.push_back(timed(false)); }
                else { after.push_back(timed(false)); before.push_back(timed(true)); }
                SameSide(oldResult[0], newResult[0]);
                SameSide(oldResult[1], newResult[1]);
            }
            std::ostringstream report;
            report << "V210 both sides 4K pairs=21 old_median_ms=" << Percentile(before, .5)
                << " row_median_ms=" << Percentile(after, .5)
                << " old_p95_ms=" << Percentile(before, .95) << " row_p95_ms=" << Percentile(after, .95)
                << " old_peak_ms=" << Percentile(before, 1) << " row_peak_ms=" << Percentile(after, 1);
            Logger::WriteMessage(report.str().c_str());
        }

        TEST_METHOD(BarWorkerRejectsLateOrReinterpretedEvidence)
        {
            OwnedMeasurementFrame frame;
            auto queued = frame.Source();
            auto id = Identity();
            queued.generation = id.sourceFormatGeneration;
            auto live = queued;
            live.generation = id.transportGeneration;
            ActivePictureMeasurementCache cache;
            cache.Begin(live, id, 11, 12);
            SubtitleBarWorker worker;
            Assert::IsTrue(worker.StartBeforePlayback());
            auto slot = std::make_shared<SubtitleBarWorker::Slot>();
            std::promise<void> release;
            auto gate = release.get_future().share();
            Assert::IsTrue(worker.Submit(slot, id.transportGeneration, id.acceptedSequence,
                id.acceptedSequence, [gate, queued, id] {
                    gate.wait();
                    return PreparedSubtitleBars::Measure(queued, id, Scope(), 11, 12, true);
                }));
            const auto pending = SubtitleBarWorker::Ready(slot);
            release.set_value();
            Assert::IsFalse(bool(pending));
            for (int i = 0; i < 1000 && !SubtitleBarWorker::Ready(slot); ++i) Sleep(1);
            auto result = SubtitleBarWorker::Ready(slot);
            Assert::IsTrue(result && result->Matches(cache, Scope()));
            auto box = Scope();
            ++box.top;
            Assert::IsFalse(result->Matches(cache, box));
            cache.Begin(live, id, 11, 13);
            Assert::IsFalse(result->Matches(cache, Scope()));
            cache.Begin(live, id, 12, 12);
            Assert::IsFalse(result->Matches(cache, Scope()));
            auto next = id;
            ++next.acceptedSequence;
            cache.Begin(live, next, 11, 12);
            Assert::IsFalse(result->Matches(cache, Scope()));
            live.backingOwner = OwnedMeasurementFrame(1).pixels;
            cache.Begin(live, id, 11, 12);
            Assert::IsFalse(result->Matches(cache, Scope()));
        }

        TEST_METHOD(BarWorkerTracksChangingVolumeAndSideOverlays)
        {
            OwnedMeasurementFrame frame(1);
            auto source = frame.Source();
            auto id = Identity();
            source.generation = id.sourceFormatGeneration;
            auto box = Scope();
            box.left = 40;
            box.right = 280;
            auto blank = PreparedSubtitleBars::Measure(source, id, box, 11, 12, true);
            Assert::IsTrue(blank.complete && !blank.left && !blank.right && !blank.vertical.upper);
            auto pixels = std::make_shared<std::vector<uint8_t>>(*frame.pixels);
            for (int y = 8; y < 14; ++y)
                for (int x = 80; x < 220; ++x)
                    frame.Write(*pixels, y * frame.pitch + 2 * x, 940);
            for (int y = 40; y < 100; ++y)
                for (int x : { 8, 9, 307, 308 })
                    frame.Write(*pixels, y * frame.pitch + 2 * x, 940);
            ++id.acceptedSequence;
            source.data = pixels->data();
            source.backingOwner = pixels;
            auto overlay = PreparedSubtitleBars::Measure(source, id, box, 11, 12, true);
            Assert::IsTrue(overlay.complete && overlay.vertical.upper && !overlay.vertical.lower);
            Assert::IsTrue(overlay.left && overlay.right && overlay.leftEdge == 8 && overlay.rightEdge == 309);
            auto vertical = PreparedSubtitleBars::Measure(source, id, box, 11, 12, false);
            Assert::IsTrue(vertical.complete && vertical.vertical.upper && !vertical.sidesScanned);
            source.backingOwner.reset();
            Assert::IsFalse(PreparedSubtitleBars::Measure(source, id, box, 11, 12, true).complete);
        }

        TEST_METHOD(CropHandoffRequiresExactLiveSourceAndIndependentPixelProof)
        {
            using Crop=PreparedCropHandoff;
            for (int pattern : {0,1,2}) {
                OwnedMeasurementFrame frame(pattern);
                const auto id=Identity();
                const auto b=Scope();
                PreparedAnalysisFrame queued{};
                queued.source=frame.Source();
                queued.source.generation=id.sourceFormatGeneration;
                queued.sourceOwner=frame.pixels;
                queued.profile=AnalysisSourceProfile::QueuedCapture;
                queued.domain=AnalysisFrameDomain::ConvertedP010;
                queued.domainKey=id.analysisDomainKey;
                queued.sampleRange=VideoFrameSampleRange::LIMITED;
                queued.colorDepth=10;
                queued.bitShift=6;
                auto live=queued;
                live.source.generation=id.transportGeneration;
                live.profile=AnalysisSourceProfile::LiveRenderer;
                auto owner=std::make_shared<const int>(1);
                auto key=MakePreparedPictureEvidenceKey(PreparedPictureEvidenceKind::Retention,queued,id,b,7,8,owner);
                auto slot=std::make_shared<Crop::Worker::Slot>();
                auto expected=EvaluateActivePicturePresentationRetention(live.source,b);
                double cost=42;
                slot->pending.store(true);
                const auto pending=Crop::Resolve(live,id,{}, {},b,7,8,owner,slot,cost);
                Assert::IsTrue(pending.refreshed && cost<0);
                SameRetention(pending.evidence,expected);
                AnalysisEvaluationBudget expired([](void*){return true;},nullptr);
                Assert::ExpectException<AnalysisEvaluationCancelled>([&]{Crop::Measure(key,&expired);});
                const auto ready=std::make_shared<const Crop>(Crop::Measure(key));
                std::atomic_store(&slot->ready,ready);
                slot->pending.store(false);
                const auto result=Crop::Resolve(live,id,{}, {},b,7,8,owner,slot,cost);
                SameRetention(result.evidence,expected);
                SameBounds(result.bounds,b);
                Assert::IsTrue(result.refreshed && cost>=0);

                auto changed=id;
                ++changed.captureTimestamp;
                Assert::IsFalse(ready->Matches(live,changed,b,7,8,owner));
                changed=id;
                ++changed.viewportGeneration;
                Assert::IsFalse(ready->Matches(live,changed,b,7,8,owner));
                changed=id;
                ++changed.acceptedSequence;
                Assert::IsFalse(ready->Matches(live,changed,b,7,8,owner));
                auto other=live;
                OwnedMeasurementFrame replacement(pattern);
                other.source=replacement.Source();
                other.source.generation=id.transportGeneration;
                other.sourceOwner=replacement.pixels;
                Assert::IsFalse(ready->Matches(other,id,b,7,8,owner));
                Assert::IsFalse(ready->Matches(live,id,b,9,8,owner));
                Assert::IsFalse(ready->Matches(live,id,b,7,9,owner));
                Assert::IsFalse(ready->Matches(live,id,b,7,8,std::make_shared<const int>(1)));
                auto different=b;
                ++different.top;
                const auto direct=Crop::Resolve(live,id,{}, {},different,7,8,owner,slot,cost);
                Assert::IsTrue(direct.refreshed && cost<0);
                SameRetention(direct.evidence,EvaluateActivePicturePresentationRetention(live.source,different));
                auto refined=expected;
                refined.excludedBandsPixelSafe=!refined.excludedBandsPixelSafe;
                const auto reuse=Crop::Resolve(live,id,b,refined,b,7,8,owner,slot,cost);
                Assert::IsTrue(!reuse.refreshed && cost<0);
                SameRetention(reuse.evidence,refined);
            }
        }

        TEST_METHOD(CropHandoffOnlyNominatesTrustedNativeBars)
        {
            ActivePictureEvidence raw{};
            raw.trustedBounds=Scope();
            raw.classification=ActivePictureClassification::BAR_CROP_TRUSTED;
            raw.authorityOrigin=ActivePictureAuthorityOrigin::NATIVE;
            Assert::IsFalse(PreparedCropHandoff::Candidate(raw));
            raw.available=true;
            Assert::IsTrue(PreparedCropHandoff::Candidate(raw));
            raw.trustedBounds.top=0;
            raw.trustedBounds.bottom=180;
            Assert::IsFalse(PreparedCropHandoff::Candidate(raw));
            raw.trustedBounds=Scope();
            raw.classification=ActivePictureClassification::FULL_RASTER_TRUSTED;
            Assert::IsFalse(PreparedCropHandoff::Candidate(raw));
        }

        TEST_METHOD(SingleOutputReusesRawGlobalAndArAcrossCurrentRetentionBases)
        {
            const OwnedMeasurementFrame frame;
            const auto source = frame.Source();
            ActivePictureMeasurementCache cache;
            cache.Begin(source, Identity(), 7, 8);
            const auto global = cache.GlobalNearBlack();
            const auto retained = cache.Retention(Scope());
            const auto darkness = cache.ArDarkness();
            auto secondBase = Scope(); secondBase.top += 2; secondBase.bottom -= 2;
            SameRetention(cache.Retention(secondBase), EvaluateActivePicturePresentationRetention(source, secondBase));
            SameRetention(cache.Retention(secondBase), EvaluateActivePicturePresentationRetention(source, secondBase));
            SameGlobal(global, EvaluateActivePictureGlobalNearBlack(source));
            SameDarkness(darkness, EvaluateActivePictureArDarkness(source, retained.activePicture, global));
            SamePicture(cache.Picture(), ExtractActivePictureEvidence(source));
            const auto& scans = cache.Snapshot();
            Assert::AreEqual(size_t(1), scans.globalScans);
            Assert::AreEqual(size_t(1), scans.pictureScans);
            Assert::AreEqual(size_t(1), scans.darknessScans);
            Assert::AreEqual(size_t(2), scans.retentionScans,
                L"Changing a crop base still requires current excluded-band inspection");
            Assert::AreEqual(size_t(1), scans.retentionHits);
        }

        TEST_METHOD(QueuedNativeSeedRebindsOnlyGenerationAndKeepsReturnedRefinementsLocal)
        {
            const OwnedMeasurementFrame frame;
            const auto identity = Identity();
            auto live = frame.Source(); live.generation = identity.transportGeneration;
            auto queued = live; queued.generation = identity.sourceFormatGeneration;
            const auto raw = ExtractActivePictureEvidence(queued);
            const auto darkness = EvaluateActivePictureArDarkness(queued, raw);
            ActivePictureMeasurementCache cache;
            cache.Begin(live, identity, 7, 8);
            Assert::IsTrue(cache.SeedQueued(queued, identity, raw, darkness));
            SameAsDirect(cache, live);
            auto refined = cache.Picture();
            refined.authorityOrigin = ActivePictureAuthorityOrigin::SPARSE_EXPERIMENT;
            refined.trustedBounds = {}; refined.reason = "caption-only caller refinement";
            auto refinedDarkness = cache.ArDarkness();
            refinedDarkness.distributedDarkPicture = !refinedDarkness.distributedDarkPicture;
            SamePicture(cache.Picture(), raw);
            SameDarkness(cache.ArDarkness(), darkness);
            Assert::IsTrue(raw.authorityOrigin == ActivePictureAuthorityOrigin::NATIVE);
            const auto seeded = cache.Snapshot();
            Assert::AreEqual(size_t(1), seeded.workerImports);
            Assert::AreEqual(size_t(0), seeded.pictureScans);
            Assert::AreEqual(size_t(0), seeded.globalScans);
            Assert::AreEqual(size_t(0), seeded.darknessScans);
            Assert::AreEqual(size_t(1), seeded.retentionScans);
            cache.Begin(live, identity, 9, 8);
            SameAsDirect(cache, live);
            Assert::AreEqual(size_t(1), cache.Snapshot().pictureScans,
                L"A changed policy must not keep a prior cache lease");
            cache.Begin(live, identity, 9, 10);
            SameAsDirect(cache, live);
            Assert::AreEqual(size_t(2), cache.Snapshot().pictureScans);
        }

        TEST_METHOD(QueuedSeedRejectsEveryIdentityFieldAndStorageInterpretationMismatch)
        {
            const OwnedMeasurementFrame frame;
            const auto identity = Identity();
            auto live = frame.Source(); live.generation = identity.transportGeneration;
            auto queued = live; queued.generation = identity.sourceFormatGeneration;
            const auto raw = ExtractActivePictureEvidence(queued);
            const auto darkness = EvaluateActivePictureArDarkness(queued, raw);
            for (int field = 0; field < 8; ++field)
            {
                auto changed = identity;
                switch (field)
                {
                case 0: ++changed.transportGeneration; break;
                case 1: ++changed.acceptedSequence; break;
                case 2: ++changed.sourceFrameNumber; break;
                case 3: ++changed.captureTimestamp; break;
                case 4: ++changed.sourceFormatGeneration; break;
                case 5: ++changed.viewportGeneration; break;
                case 6: ++changed.rendererGeneration; break;
                case 7: ++changed.analysisDomainKey; break;
                }
                ActivePictureMeasurementCache cache;
                cache.Begin(live, identity, 7, 8);
                Assert::IsFalse(cache.SeedQueued(queued, changed, raw, darkness));
                SameAsDirect(cache, live);
                Assert::AreEqual(size_t(1), cache.Snapshot().workerImportRejects);
                Assert::AreEqual(size_t(1), cache.Snapshot().pictureScans);
            }
            for (int field = 0; field < 15; ++field)
            {
                auto changed = queued;
                const auto owner = queued.backingOwner;
                switch (field)
                {
                case 0: changed.data += 2; break;
                case 1: changed.dataBytes -= 2; break;
                case 2: changed.width -= 2; break;
                case 3: changed.height -= 2; break;
                case 4: changed.rowBytes -= 4; break;
                case 5: changed.chromaRowBytes -= 4; break;
                case 6: changed.format = AnalysisLumaFormat::P210; break;
                case 7: changed.encoding = VideoFrameEncoding::UYVY; break;
                case 8: changed.colorspace = ColorSpace::BT_2020; break;
                case 9: ++changed.generation; break;
                case 10: changed.rgbBitAlignment = 1; break;
                case 11: changed.range = AnalysisLumaRange::Full; break;
                case 12: changed.backingOwner.reset(); break;
                case 13: changed.backingOwner = std::shared_ptr<const void>(owner.get(), [owner](const void*) {}); break;
                case 14: changed.backingOwner = std::shared_ptr<const void>(owner, queued.data); break;
                }
                ActivePictureMeasurementCache cache;
                cache.Begin(live, identity, 7, 8);
                Assert::IsFalse(cache.SeedQueued(changed, identity, raw, darkness));
                SameAsDirect(cache, live);
                Assert::AreEqual(size_t(0), cache.Snapshot().workerImports);
                Assert::AreEqual(size_t(1), cache.Snapshot().workerImportRejects);
            }
            auto incorrectLive = live; ++incorrectLive.generation;
            ActivePictureMeasurementCache cache;
            cache.Begin(incorrectLive, identity, 7, 8);
            Assert::IsFalse(cache.SeedQueued(queued, identity, raw, darkness),
                L"Only format-generation to matching transport-generation adaptation is allowed");
        }

        TEST_METHOD(PairedWarmed4kMeasurementsReportCostAndPreserveEveryEvidenceField)
        {
            const char* patterns[] = { "scope", "full", "dark-textured", "subtitle-edge-panel", "expansion" };
            const AnalysisLumaFormat formats[] = { AnalysisLumaFormat::P010, AnalysisLumaFormat::P210, AnalysisLumaFormat::NativeRgb };
            const char* names[] = { "P010", "P210", "BGRA8" };
            for (int format = 0; format < 3; ++format) for (int pattern = 0; pattern < 5; ++pattern)
            {
                // Source allocation, filling and ownership are outside both timers.
                const Owned4kMeasurementFrame frame(formats[format], pattern);
                const auto source = frame.Source();
                const auto bounds = Owned4kMeasurementFrame::Bounds();
                Assert::IsTrue(source.IsValid());
                const auto baseline = [&] { return BaselineLiveMeasurements(source, bounds); };
                const auto cached = [&] { return CachedLiveMeasurements(source, bounds); };
                for (int warm = 0; warm < 3; ++warm) SameRun(cached(), baseline());
                std::vector<double> baselineMs, cacheMs;
                MeasurementRun direct, optimized;
                for (int sample = 0; sample < 21; ++sample)
                {
                    // Alternate order to reduce warm-cache/order bias. Evidence
                    // comparisons run after timing and impose no speed threshold.
                    if (sample % 2 == 0)
                    { baselineMs.push_back(TimedRun(baseline, direct)); cacheMs.push_back(TimedRun(cached, optimized)); }
                    else
                    { cacheMs.push_back(TimedRun(cached, optimized)); baselineMs.push_back(TimedRun(baseline, direct)); }
                    SameRun(optimized, direct);
                    Assert::AreEqual(size_t(1), optimized.scans.pictureScans);
                    Assert::AreEqual(size_t(1), optimized.scans.globalScans);
                    Assert::AreEqual(size_t(1), optimized.scans.darknessScans);
                    Assert::AreEqual(size_t(1), optimized.scans.retentionScans);
                }
                std::ostringstream report;
                report << "4K analysis paired cost: format=" << names[format] << " pattern=" << patterns[pattern]
                    << " pairs=21 baseline_median_ms=" << Percentile(baselineMs, 0.5)
                    << " baseline_p95_ms=" << Percentile(baselineMs, 0.95)
                    << " baseline_peak_ms=" << Percentile(baselineMs, 1.0)
                    << " cache_median_ms=" << Percentile(cacheMs, 0.5)
                    << " cache_p95_ms=" << Percentile(cacheMs, 0.95)
                    << " cache_peak_ms=" << Percentile(cacheMs, 1.0)
                    << " cache_actual_scans=" << optimized.scans.pictureScans << '/' << optimized.scans.globalScans
                    << '/' << optimized.scans.darknessScans << '/' << optimized.scans.retentionScans
                    << " raw_global_ar_retention fixture_preparation_timed=0 live_jitter_evidence=0";
                Logger::WriteMessage(report.str().c_str());
            }
        }
        TEST_METHOD(ThreeRepeatedOutputsReuseExactScopeDarkAndFullRasterMeasurements)
        {
            for (int pattern = 0; pattern < 3; ++pattern)
            {
                const OwnedMeasurementFrame frame(pattern);
                const auto source = frame.Source();
                const auto direct = ExtractActivePictureEvidence(source);
                if (pattern != 1) Assert::IsTrue(direct.available);
                if (pattern == 0)
                    Assert::IsTrue(direct.classification == ActivePictureClassification::BAR_CROP_TRUSTED);
                if (pattern == 1)
                    Assert::IsTrue(EvaluateActivePictureGlobalNearBlack(source).nearBlack);
                ActivePictureMeasurementCache cache;
                for (int output = 0; output < 3; ++output)
                {
                    cache.Begin(source, Identity(), 7, 8);
                    SameAsDirect(cache, source);
                }
                Counts(cache, 3, 2);
            }
        }

        TEST_METHOD(RefiningReturnedCopiesCannotPoisonCachedPixelEvidence)
        {
            const OwnedMeasurementFrame frame;
            const auto source = frame.Source();
            ActivePictureMeasurementCache cache;
            cache.Begin(source, Identity(), 7, 8);
            auto global = cache.GlobalNearBlack();
            auto picture = cache.Picture();
            auto retention = cache.Retention(Scope());
            global.nearBlack = !global.nearBlack;
            picture.classification = ActivePictureClassification::UNAVAILABLE;
            picture.trustedBounds = {};
            picture.reason = "caller-only refinement";
            retention.currentlyPixelSafe = !retention.currentlyPixelSafe;
            retention.activePicture = picture;
            retention.reason = "caller-only refinement";
            SameAsDirect(cache, source);
            Counts(cache, 2, 1);
        }

        TEST_METHOD(EverySourceIdentityFieldAndPolicyOrContinuityChangeInvalidates)
        {
            const OwnedMeasurementFrame frame;
            const auto source = frame.Source();
            const auto identity = Identity();
            for (int field = 0; field < 8; ++field)
            {
                auto changed = identity;
                switch (field)
                {
                case 0: ++changed.transportGeneration; break;
                case 1: ++changed.acceptedSequence; break;
                case 2: ++changed.sourceFrameNumber; break;
                case 3: ++changed.captureTimestamp; break;
                case 4: ++changed.sourceFormatGeneration; break;
                case 5: ++changed.viewportGeneration; break;
                case 6: ++changed.rendererGeneration; break;
                case 7: ++changed.analysisDomainKey; break;
                }
                ChangedContextIsFresh(source, source, identity, changed);
            }
            ChangedContextIsFresh(source, source, identity, identity, 9, 8);
            ChangedContextIsFresh(source, source, identity, identity, 7, 9);
        }

        TEST_METHOD(PixelLayoutRangeAndColorInterpretationChangesInvalidate)
        {
            const OwnedMeasurementFrame frame;
            const auto source = frame.Source();
            for (int field = 0; field < 12; ++field)
            {
                auto changed = source;
                switch (field)
                {
                case 0: changed.data += 2; changed.dataBytes -= 2; break;
                case 1: changed.dataBytes -= 2; break;
                case 2: changed.width -= 2; break;
                case 3: changed.height -= 2; break;
                case 4: changed.rowBytes -= 4; break;
                case 5: changed.chromaRowBytes -= 4; break;
                case 6: changed.format = AnalysisLumaFormat::P210; break;
                case 7: changed.encoding = VideoFrameEncoding::UYVY; break;
                case 8: changed.colorspace = ColorSpace::BT_2020; break;
                case 9: ++changed.generation; break;
                case 10: changed.rgbBitAlignment = 1; break;
                case 11: changed.range = AnalysisLumaRange::Full; break;
                }
                ChangedContextIsFresh(source, changed, Identity(), Identity());
            }
        }

        TEST_METHOD(RetentionRequiresExactCropBaseButKeepsOtherMeasurements)
        {
            const OwnedMeasurementFrame frame;
            const auto source = frame.Source();
            const auto bounds = Scope();
            for (int field = 0; field < 8; ++field)
            {
                auto changed = bounds;
                switch (field)
                {
                case 0: ++changed.left; break;
                case 1: ++changed.top; break;
                case 2: --changed.right; break;
                case 3: --changed.bottom; break;
                case 4: ++changed.rasterWidth; break;
                case 5: ++changed.rasterHeight; break;
                case 6: changed.aspectRatio += 0.01; break;
                case 7: changed.trustedBarAxes = ActivePictureBounds::BarAxes::NONE; break;
                }
                ActivePictureMeasurementCache cache;
                cache.Begin(source, Identity(), 7, 8);
                SameAsDirect(cache, source, bounds);
                SameAsDirect(cache, source, changed);
                SameAsDirect(cache, source, changed);
                const auto& stats = cache.Snapshot();
                Assert::IsTrue(stats.globalRequests == 3 && stats.globalHits == 2);
                Assert::IsTrue(stats.pictureRequests == 3 && stats.pictureHits == 2);
                Assert::IsTrue(stats.retentionRequests == 3 && stats.retentionHits == 1);
            }
        }

        TEST_METHOD(BorrowedPixelsAndIncompleteIdentitiesAreNeverReused)
        {
            const OwnedMeasurementFrame frame;
            for (int missing = 0; missing < 6; ++missing)
            {
                auto source = frame.Source();
                auto identity = Identity();
                switch (missing)
                {
                case 0: source.backingOwner.reset(); break;
                case 1: source.generation = 0; break;
                case 2: identity.transportGeneration = 0; break;
                case 3: identity.acceptedSequence = 0; break;
                case 4: identity.analysisDomainKey = 0; break;
                case 5: source.data = nullptr; break;
                }
                ActivePictureMeasurementCache cache;
                for (int output = 0; output < 3; ++output)
                {
                    cache.Begin(source, identity, 7, 8);
                    SameAsDirect(cache, source);
                }
                Counts(cache, 3, 0);
            }
        }

        TEST_METHOD(BorrowedCurrentRawAndGlobalDoNotGetExtractedAgainForDarkness)
        {
            const OwnedMeasurementFrame frame;
            auto source=frame.Source();
            source.backingOwner.reset();
            ActivePictureMeasurementCache cache;
            cache.Begin(source,Identity(),7,8);
            const auto raw=cache.Picture();
            const auto global=cache.GlobalNearBlack();
            SameDarkness(cache.ArDarkness(raw,global),
                EvaluateActivePictureArDarkness(source,raw,global));
            Assert::IsTrue(cache.Snapshot().pictureScans==1);
            Assert::IsTrue(cache.Snapshot().globalScans==1);
            Assert::IsTrue(cache.Snapshot().darknessScans==1);
        }

        TEST_METHOD(DisabledCachePreservesDirectSingleOutputMeasurements)
        {
            const OwnedMeasurementFrame frame;
            const auto source = frame.Source();
            ActivePictureMeasurementCache cache(false);
            for (int output = 0; output < 3; ++output)
            {
                cache.Begin(source, Identity(), 7, 8);
                SameAsDirect(cache, source);
            }
            Counts(cache, 3, 0);
        }
        TEST_METHOD(ExactOwnerControlBlockIsPartOfImmutableSourceIdentity)
        {
            const OwnedMeasurementFrame frame;
            const auto source = frame.Source();
            auto changed = source;
            const auto owner = source.backingOwner;
            changed.backingOwner = std::shared_ptr<const void>(owner.get(),
                [owner](const void*) { /* The distinct owner still retains the same immutable pixels. */ });
            Assert::IsTrue(source.backingOwner.get() == changed.backingOwner.get());
            Assert::IsTrue(source.backingOwner.owner_before(changed.backingOwner) ||
                changed.backingOwner.owner_before(source.backingOwner));
            ChangedContextIsFresh(source, changed, Identity(), Identity());
            // An alias with the same control block but a different owner pointer
            // also represents a changed retention contract for this source view.
            changed.backingOwner = std::shared_ptr<const void>(owner, source.data);
            Assert::IsTrue(source.backingOwner.get() != changed.backingOwner.get());
            Assert::IsFalse(source.backingOwner.owner_before(changed.backingOwner) ||
                changed.backingOwner.owner_before(source.backingOwner));
            ChangedContextIsFresh(source, changed, Identity(), Identity());
        }

        TEST_METHOD(CacheRetainsBackingUntilSourceReplacement)
        {
            ActivePictureMeasurementCache cache;
            std::weak_ptr<const std::vector<uint8_t>> lifetime;
            {
                const OwnedMeasurementFrame frame;
                lifetime = frame.pixels;
                cache.Begin(frame.Source(), Identity(), 7, 8);
                cache.Picture();
            }
            Assert::IsFalse(lifetime.expired());
            cache.Begin({}, Identity(), 7, 8);
            Assert::IsTrue(lifetime.expired());
        }

        TEST_METHOD(ScrubLineAndSeparatedTimeLabelsRetainMeasuredBoundsWithoutMovieFitOwnership)
        {
            using namespace AlphaSourceCrop;
            for(bool top:{false,true})for(int shape:{0,1,2}) {
                const int width=3840,height=2160;
                auto pixels=std::make_shared<std::vector<uint16_t>>(size_t(width)*height*3/2,uint16_t(512<<6));
                std::fill(pixels->begin(),pixels->begin()+size_t(width)*height,uint16_t(64<<6));
                const auto paint=[&](int left,int first,int right,int last,int code) {
                    for(int y=first;y<last;++y)for(int x=left;x<right;++x)
                        (*pixels)[size_t(top?height-1-y:y)*width+x]=uint16_t(code<<6);
                };
                paint(0,384,width,1776,300);
                if(shape==2)paint(128,1806,3712,2068,500);
                else {
                    paint(128,1806,3712,1826,500);
                    if(shape==1)paint(2700,1826,3470,1974,500); // Preview plus line and labels: 190 rows.
                    paint(2920,2046,3220,2068,700);paint(3470,2046,3650,2068,700);
                }
                AnalysisLumaSource source;source.data=reinterpret_cast<const uint8_t*>(pixels->data());
                source.dataBytes=pixels->size()*2;source.width=width;source.height=height;
                source.rowBytes=source.chromaRowBytes=width*2;source.format=AnalysisLumaFormat::P010;
                source.generation=17;source.backingOwner=pixels;
                const ActivePictureBounds native={0,384,width,1776,width,height,3840.0/1392.0,ActivePictureBounds::BarAxes::TOP_BOTTOM};
                ActivePictureMeasurementCache cache;cache.Begin(source,Identity(),7,8);
                const auto measured=cache.SubtitleContent(native,64);
                Assert::IsTrue(top?measured.upper:measured.lower);
                const int first=top?measured.upperTop:measured.lowerTop;
                const int last=top?measured.upperBottom:measured.lowerBottom;
                const int occupied=top?measured.upperOccupiedRows:measured.lowerOccupiedRows;
                Assert::AreEqual(262,last-first);Assert::AreEqual(shape==2?262:(shape==1?190:42),occupied);
                VerticalBarContentInput input;input.sampledColumns=1800;
                input.upperContent=measured.upper;input.lowerContent=measured.lower;
                input.upperBarPixels=input.lowerBarPixels=384;
                input.upperOccupiedDepth=measured.upperBottom-measured.upperTop;
                input.lowerOccupiedDepth=measured.lowerBottom-measured.lowerTop;
                input.upperOccupiedRows=measured.upperOccupiedRows;input.lowerOccupiedRows=measured.lowerOccupiedRows;
                input.upperPeakSamples=measured.upperPeak;input.lowerPeakSamples=measured.lowerPeak;
                input.upperRequiredShift=top?272.0f:0.0f;input.lowerRequiredShift=top?0.0f:292.0f;
                const auto legacy=EvaluateVerticalBarContent(input);
                Assert::IsFalse(top?legacy.upperOverlayLike:legacy.lowerOverlayLike);
                const auto classic=SelectVerticalBarContentPresentation(legacy,true,&input);
                Assert::IsFalse(top?classic.upperOverlayLike:classic.lowerOverlayLike);
                const auto off=SelectVerticalBarContentPresentation(legacy,false,&input);
                Assert::IsFalse(top?off.upperOverlayLike:off.lowerOverlayLike);
                Assert::IsTrue(off.action==VerticalBarPresentationAction::FIT);
                const auto immediate=ConfirmVerticalFit({},off,42,false);
                Assert::IsFalse(immediate.pending);
                Assert::IsTrue(immediate.effective.action==VerticalBarPresentationAction::FIT);
                Assert::IsTrue(ConfirmVerticalFit({},classic,42).pending);
                PresentationEnvelopeGeometryInput envelope;envelope.trustedPicture=native;envelope.observedContent=native;
                envelope.observedContent.top=top?first:native.top;envelope.observedContent.bottom=top?native.bottom:last;
                envelope.observedContentAvailable=true;envelope.expandTop=top;envelope.expandBottom=!top;envelope.verticalPadding=24;
                const auto fitted=BuildPresentationEnvelope(envelope);Assert::IsTrue(fitted.valid && fitted.expanded);
                for(bool placeholder:{false,true}) {
                    PresentationEnvelopeCompositionInput composed;composed.trustedPicture=native;
                    composed.denseContent.bounds=envelope.observedContent;
                    composed.denseContent.expandTop=top;composed.denseContent.expandBottom=!top;
                    composed.verticalPadding=24;composed.measuredVerticalFit=true;
                    composed.detectorContent.bounds=native;
                    composed.detectorContent.bounds.top=placeholder?0:382;
                    composed.detectorContent.bounds.bottom=placeholder?2160:1778;
                    composed.detectorContent.expandTop=composed.detectorContent.expandBottom=true;
                    const auto presented=BuildComposedPresentationEnvelope(composed);
                    Assert::IsTrue(presented.valid && presented.expanded);
                    Assert::AreEqual(fitted.bounds.top,presented.bounds.top);
                    Assert::AreEqual(fitted.bounds.bottom,presented.bounds.bottom);
                }
                ConfirmedFitOwnershipInput proof;proof.current=proof.confirmed=true;proof.origin=ConfirmedFitOwnershipOrigin::CURRENT_BAR_CONTENT;
                proof.nativeBase=native;proof.approvedBounds=fitted.bounds;proof.evidenceBounds=envelope.observedContent;
                proof.sourceGeneration=17;proof.sourceSequence=42;proof.upperContent=top;proof.lowerContent=!top;
                proof.upperOverlayLike=off.upperOverlayLike;proof.lowerOverlayLike=off.lowerOverlayLike;
                proof.verticalPadding=24;
                Assert::IsFalse(QualifyConfirmedFitOwnership(proof).available, L"Measured bar content cannot change movie framing");
                proof.origin=ConfirmedFitOwnershipOrigin::CURRENT_UI_OVERLAY;
                Assert::IsFalse(QualifyConfirmedFitOwnership(proof).available, L"A scrub overlay cannot change movie framing");
                Assert::IsTrue(fitted.bounds.top>0 && fitted.bounds.bottom<height);
                VerticalBarPresentationUpdateInput update;update.current=immediate.effective;update.upperContent=top;update.lowerContent=!top;
                update.upperContentTop=measured.upperTop;update.lowerContentBottom=measured.lowerBottom;
                update.currentTick=1000;update.currentSourceSequence=42;update.holdMs=2000;update.translationEnabled=false;
                update.previous=UpdateVerticalBarPresentation(update);
                update.current={};update.upperContent=update.lowerContent=false;update.currentSourceSequence=43;update.currentTick=2999;
                const auto held=UpdateVerticalBarPresentation(update);
                Assert::AreEqual(static_cast<int>(VerticalBarPresentationAction::FIT),static_cast<int>(held.action));
                Assert::AreEqual(top?first:last,top?held.detectedTop:held.detectedBottom);
                update.previous=held;update.currentSourceSequence=44;update.currentTick=3001;
                Assert::AreEqual(static_cast<int>(VerticalBarPresentationAction::NONE),static_cast<int>(UpdateVerticalBarPresentation(update).action));
                const auto cached=cache.SubtitleContent(native,64);
                Assert::AreEqual(occupied,top?cached.upperOccupiedRows:cached.lowerOccupiedRows);
            }
        }

        TEST_METHOD(NewCapturedFrameMeasuresItsOwnPixels)
        {
            const OwnedMeasurementFrame scope(0), fullRaster(2);
            auto next = Identity();
            ++next.acceptedSequence; ++next.sourceFrameNumber; ++next.captureTimestamp;
            ActivePictureMeasurementCache cache;
            cache.Begin(scope.Source(), Identity(), 7, 8);
            const auto before = cache.Picture();
            cache.Begin(fullRaster.Source(), next, 7, 8);
            const auto after = cache.Picture();
            SamePicture(after, ExtractActivePictureEvidence(fullRaster.Source()));
            Assert::IsTrue(before.trustedBounds.top > after.trustedBounds.top);
            Assert::IsTrue(cache.Snapshot().pictureRequests == 2 && cache.Snapshot().pictureHits == 0);
        }
    };
}
