#pragma once
#include "PlaybackCounters.h"
#include "PresentationRates.h"
#include <deque>

// UI timer only. Fit physical refresh cycles against PresentMon ScreenTime.
// A held frame spans extra cycles. Repeated content still scans out, while
// discarded presents never reach the screen. Submission times are irrelevant.
class OsdDisplayRate
{
    struct Point { int64_t screen; uint64_t cycles; };
    std::deque<Point> points;
    ObservedVideoDelayV1 last{};
    double rate = 0;

    bool Continuous(const ObservedVideoDelayV1& s) const
    {
        const auto& a = last.counts;
        const auto& b = s.counts;
        return last.generation == s.generation && last.epoch == s.epoch &&
            last.revision == s.revision && last.viewport == s.viewport &&
            last.chain == s.chain && last.monitor == s.monitor && last.mode == s.mode &&
            last.frequency == s.frequency && PresentationConfig::MatchedSourceRate(last.hz, s.hz) &&
            a.cutoff == b.cutoff && a.gaps == b.gaps && b.held >= a.held &&
            b.intervals >= a.intervals && b.displayed >= a.displayed &&
            b.intervals - a.intervals == b.displayed - a.displayed &&
            s.screen >= last.screen && (s.screen == last.screen) == (b.intervals == a.intervals) &&
            s.screen - last.screen <= 3 * s.frequency;
    }

    double Fit() const
    {
        if (points.size() < 5 || points.back().screen - points.front().screen < 5 * last.frequency)
            return 0;
        double sx = 0, sy = 0, xx = 0, xy = 0;
        for (const auto& p : points) {
            const double x = double(p.screen - points.front().screen) / last.frequency;
            const double y = double(p.cycles - points.front().cycles);
            sx += x;
            sy += y;
            xx += x*x;
            xy += x*y;
        }
        const double n = double(points.size());
        const double hz = (xy - sx*sy/n) / (xx - sx*sx/n);
        return PresentationConfig::MatchedSourceRate(last.hz, hz) ? hz : 0;
    }

public:
    void Reset() { points.clear(); last = {}; rate = 0; }

    double Observe(const ObservedVideoDelayV1& s)
    {
        if (!s.counts.fresh || s.counts.error || !s.counts.displayed ||
            s.counts.cutoff <= 0 || s.screen <= s.counts.cutoff || s.frequency <= 0 ||
            !s.generation || !s.epoch || !s.chain || !s.monitor || !s.mode ||
            !(s.hz >= 10 && s.hz <= 500)) {
            Reset();
            return 0;
        }
        if (!points.empty() && !Continuous(s)) Reset();
        last = s;
        // Bound history and avoid overweighting bursts of UI redraws.
        if (!points.empty() && s.screen - points.back().screen < s.frequency / 2) return rate;
        points.push_back({s.screen, s.counts.intervals + s.counts.held});
        while (s.screen - points.front().screen > 600 * s.frequency) points.pop_front();
        rate = Fit();
        return rate;
    }
};
