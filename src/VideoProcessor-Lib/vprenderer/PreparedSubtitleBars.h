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

    struct SideContent
    {
        int first = 0, end = 0;
        bool present = false;
    };

    // Preserve the column test, including its original sample phase and exclusive
    // right edge. Only change traversal order. SampleRow returns full Y/U/V codes.
    static SideContent MeasureSide(const AnalysisLumaSource& input, int begin, int end, int limit)
    {
        if (begin >= end) return {};
        const int y0 = input.height / 32, y1 = input.height - y0;
        const int dy = (std::max)(1, input.height / 1080);
        const int dx = (std::max)(1, input.width / 1920);
        const int minSamples = (std::max)(8, ((y1 - y0) / dy) / 192);
        const int minSpan = (std::max)(16, input.height / 48);

        // Bound scratch space even for very wide mattes and avoid allocations.
        struct Column { int count, top, bottom; };
        constexpr int batch = 512;
        std::array<AnalysisLumaSample, batch> row;
        int first = 0, last = 0, columns = 0;
        for (int x = begin; x < end; )
        {
            const int n = (std::min)(batch, 1 + (end - 1 - x) / dx);
            std::array<Column, batch> stats{};
            for (int y = y0; y < y1; y += dy)
            {
                if (!input.SampleRow(y, x, dx, row.data(), n))
                    throw std::runtime_error("Invalid bar row");
                for (int i = 0; i < n; ++i)
                {
                    if (row[i].luma <= limit) continue;
                    auto& c = stats[i];
                    if (!c.count) c.top = y;
                    ++c.count;
                    c.bottom = y;
                }
            }
            for (int i = 0; i < n; ++i)
            {
                const auto& c = stats[i];
                if (c.count < minSamples || c.bottom - c.top < minSpan) continue;
                if (!columns) first = x + i * dx;
                last = x + (i + 1) * dx;
                ++columns;
            }
            x += n * dx;
        }
        if (columns < 2) return {};
        return { first, last, true };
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
            const int inset = (std::max)(1, width / 1920);
            const int limit = (std::min)(1023, blackCode + 32);
            const auto lhs = MeasureSide(input, inset, box.left - inset, limit);
            const auto rhs = MeasureSide(input, box.right + inset, width - inset, limit);
            result.left = lhs.present;
            result.right = rhs.present;
            result.leftEdge = lhs.first;
            result.rightEdge = rhs.end;
            result.sidesScanned = true;
        }
        result.complete = true;
        return result;
    }
};
using SubtitleBarWorker = OptionalAnalysisWorker<PreparedSubtitleBars, 3>;
