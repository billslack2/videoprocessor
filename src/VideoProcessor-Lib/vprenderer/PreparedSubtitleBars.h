#pragma once
#include "ActivePictureMeasurementCache.h"
#include "OptionalAnalysisWorker.h"
#include <array>
#include <stdexcept>

// Pixel observations only. A speculative scan box never establishes picture authority.
struct PreparedSubtitleBars
{
    AnalysisLumaSource pixels;
    ActivePictureFrameIdentity identity;
    ActivePictureBounds bounds;
    uint64_t policy = 0, continuity = 0;
    ActivePictureMeasurementCache::VerticalBarContent vertical;
    int leftEdge = 0, rightEdge = 0;
    bool left = false, right = false, sidesScanned = false, complete = false;

    static bool Eligible(const ActivePictureBounds& b, int w, int h)
    {
        return w >= 320 && h >= 180 && b.rasterWidth == w && b.rasterHeight == h &&
            b.left >= 0 && b.left < b.right && b.right <= w &&
            b.top >= 0 && b.top < b.bottom && b.bottom <= h &&
            (b.left || b.top || b.right < w || b.bottom < h);
    }

    bool Matches(const ActivePictureMeasurementCache& live, const ActivePictureBounds& box) const
    {
        return complete && bounds.left == box.left && bounds.right == box.right &&
            bounds.top == box.top && bounds.bottom == box.bottom &&
            bounds.rasterWidth == box.rasterWidth && bounds.rasterHeight == box.rasterHeight &&
            live.MatchesQueued(pixels, identity, policy, continuity);
    }

    static PreparedSubtitleBars Measure(const AnalysisLumaSource& input,
        ActivePictureFrameIdentity id, ActivePictureBounds box,
        uint64_t policy, uint64_t continuity, bool scanSides)
    {
        PreparedSubtitleBars result;
        const auto* source = &input;
        const int width = input.width, height = input.height;
        if (!input.backingOwner || !input.IsValid() || !Eligible(box, width, height)) return result;
        result.pixels = input;
        result.identity = id;
        result.bounds = box;
        result.policy = policy;
        result.continuity = continuity;
        std::array<uint16_t, 8192> blackSamples{};
        size_t blackSampleCount = 0;
        auto lumaCode = [source](int x, int y)
        {
            AnalysisLumaSample sample;
            if (!source->Sample(x, y, sample)) throw std::runtime_error("Invalid bar sample");
            return static_cast<int>(sample.luma);
        };
        auto appendBlackSample = [&blackSamples, &blackSampleCount](int value)
        {
            if (blackSampleCount < blackSamples.size())
                blackSamples[blackSampleCount++] = static_cast<uint16_t>(value);
        };
        const int sampleStep = (std::max)(2, width / 256);
        const int edgeWidth = (std::max)(16, width / 5);
        const int edgeRows = (std::max)(3, (std::min)(10, height / 60));
        for (int y = height - edgeRows; y < height; ++y)
        {
            for (int x = 0; x < edgeWidth; x += sampleStep)
                appendBlackSample(lumaCode(x, y));
            for (int x = width - edgeWidth; x < width; x += sampleStep)
                appendBlackSample(lumaCode(x, y));
        }

        if (blackSampleCount == 0)
            return result;
        const size_t median = blackSampleCount / 2;
        std::nth_element(
            blackSamples.begin(),
            blackSamples.begin() + median,
            blackSamples.begin() + blackSampleCount);
        const int blackCode = blackSamples[median];


        if (box.top > 0 && box.bottom < height)
        {
            ActivePictureMeasurementCache local;
            local.Begin(input, id, policy, continuity);
            result.vertical = local.SubtitleContent(box, blackCode);
            if (result.vertical.incomplete) return result;
        }
        if (scanSides && (box.left > 0 || box.right < width))
        {
            const int y0 = height / 32;
            const int y1 = height - y0;
            const int yStep = (std::max)(1, height / 1080);
            const int columnStep = (std::max)(1, width / 1920);
            const int contentLimit = (std::min)(1023, blackCode + 32);
            const int sampledRows = (std::max)(1, (y1 - y0) / yStep);
            const int minimumContentSamples =
                (std::max)(8, sampledRows / 192);
            const int minimumContentSpan = (std::max)(16, height / 48);
            const int minimumContentColumns = 2;
            const int barInset = (std::max)(1, columnStep);

            auto findSideContent =
                [&](int searchLeft, int searchRight,
                    int& detectedLeft, int& detectedRight)
                {
                    detectedLeft = width;
                    detectedRight = 0;
                    int contentColumns = 0;
                    for (int x = searchLeft; x < searchRight;
                        x += columnStep)
                    {
                        int contentSamples = 0;
                        int top = height;
                        int bottom = 0;
                        for (int y = y0; y < y1; y += yStep)
                        {
                            if (lumaCode(x, y) <= contentLimit)
                                continue;
                            ++contentSamples;
                            top = (std::min)(top, y);
                            bottom = (std::max)(bottom, y);
                        }
                        if (contentSamples < minimumContentSamples ||
                            bottom - top < minimumContentSpan)
                            continue;
                        ++contentColumns;
                        detectedLeft = (std::min)(detectedLeft, x);
                        detectedRight =
                            (std::max)(detectedRight, x + columnStep);
                    }
                    if (contentColumns < minimumContentColumns)
                    {
                        detectedLeft = 0;
                        detectedRight = 0;
                        return false;
                    }
                    return true;
                };

            int leftContentLeft = 0;
            int leftContentRight = 0;
            int rightContentLeft = 0;
            int rightContentRight = 0;
            const bool leftContent =
                box.left > barInset * 2 &&
                findSideContent(barInset,
                    box.left - barInset,
                    leftContentLeft, leftContentRight);
            const bool rightContent =
                box.right + barInset * 2 < width &&
                findSideContent(box.right + barInset,
                    width - barInset,
                    rightContentLeft, rightContentRight);
            result.left = leftContent;
            result.right = rightContent;
            result.leftEdge = leftContentLeft;
            result.rightEdge = rightContentRight;
            result.sidesScanned = true;
        }
        result.complete = true;
        return result;
    }
};
using SubtitleBarWorker = OptionalAnalysisWorker<PreparedSubtitleBars, 3>;
