#pragma once

#include "PlaybackCounters.h"
#include "PresentationRates.h"
#include <cmath>
#include <deque>

// OSD only. Sample the observer's published capture-to-screen delay from the
// existing UI timer. A drift of +1 ms per second at 60 Hz is +0.060 frames/s.
// Never feed this fit back into playback or interpret a queue step as drift.
class DisplayDelayTrend
{
public:
    // Grow the UI history after qualification so small clock differences
    // are less sensitive to short-term variation in screen timestamps.
    static constexpr int64_t WindowSeconds = 30 * 60;
private:
    struct Point { int64_t screen; double ms; };
    std::deque<Point> points;
    ObservedVideoDelayV1 last{};
    double differenceHz = 0;
    bool qualified = false;

    // A missing interval can break the observer's per-refresh accounting
    // without changing either clock. Only the OSD fit may bridge that hole.
    // Continuous also checks identity, one source per display and elapsed time.
    bool SameCadence(const ObservedVideoDelayV1& s) const
    {
        const auto& a = last.counts;
        const auto& b = s.counts;
        if (b.dxgiHeld != a.dxgiHeld) return false;
        const auto elapsed = s.screen - last.screen;
        const bool shortRead = elapsed <= 3 * s.frequency;
        if (shortRead && DisplayEventsUnchanged(a, b)) return true;
        if (b.gaps < a.gaps || b.held != a.held || b.repeated != a.repeated ||
            b.discarded != a.discarded || b.intervals <= a.intervals) return false;

        const auto frames = b.displayed - a.displayed;
        const auto intervals = b.intervals - a.intervals;
        if (intervals > frames || intervals <= frames / 2) return false;
        // A longer observer stall, or a gap without missing intervals,
        // also needs advancing present timestamps at the same cadence.
        if (!shortRead || intervals == frames) {
            if (a.lastPresent <= 0 || b.lastPresent <= a.lastPresent ||
                std::abs(double(b.lastPresent - a.lastPresent) - elapsed) * s.hz >= s.frequency)
                return false;
        }
        // Require independent agreement from elapsed scanout time and
        // capture-to-screen delay. Never interpolate missing timestamps.
        const double periods = double(s.screen - last.screen) * s.hz / s.frequency;
        return std::abs(periods - double(frames)) < 0.20 &&
            std::abs(s.totalMs - last.totalMs) < 50.0 / s.hz;
    }

    bool Continuous(const ObservedVideoDelayV1& s) const
    {
        return last.counts.cutoff == s.counts.cutoff && last.generation == s.generation &&
            last.epoch == s.epoch && last.revision == s.revision && last.viewport == s.viewport &&
            last.chain == s.chain && last.monitor == s.monitor && last.frequency == s.frequency &&
            PresentationConfig::MatchedSourceRate(last.hz, s.hz) &&
            s.counts.intervals >= last.counts.intervals &&
            s.counts.displayed >= last.counts.displayed && s.source >= last.source &&
            s.source - last.source == s.counts.displayed - last.counts.displayed &&
            ((s.source == last.source) == (s.screen == last.screen)) &&
            s.screen >= last.screen && s.screen - last.screen <= 10 * s.frequency &&
            std::abs(s.totalMs - last.totalMs) < 200.0 / s.hz && SameCadence(s);
    }

    void Fit(double captureHz)
    {
        qualified = false;
        if (points.size() < 40 || Seconds() < 60) return;
        const double start = points.front().ms;
        const auto time = [&](const Point& p) {
            return double(p.screen - points.front().screen) / last.frequency;
        };
        // Taper each end of the growing window. Incomplete cycles of
        // timestamp jitter otherwise have the most leverage just as they
        // enter or leave the fit. Use elapsed screen time, not sample count.
        const double span = Seconds();
        const auto weight = [span](double x) {
            const double edge = x < span - x ? x : span - x;
            return edge < span * 0.20 ? edge / (span * 0.20) : 1.0;
        };
        double n = 0, sx = 0, sy = 0, xx = 0, xy = 0;
        for (const auto& p : points) {
            const double x = time(p), y = p.ms - start;
            const double w = weight(x);
            n += w;
            sx += w*x;
            sy += w*y;
            xx += w*x*x;
            xy += w*x*y;
        }
        if (n <= 2) return;
        const double spread = xx - sx*sx/n;
        if (!(spread > 0)) return;
        const double slope = (xy - sx*sy/n) / spread;
        const double offset = (sy - slope*sx) / n;
        double error = 0;
        for (const auto& p : points) {
            const double x = time(p);
            const double residual = p.ms - start - offset - slope*x;
            error += weight(x)*residual*residual;
        }
        // Require a resolved direction above timestamp noise. This is a
        // quality check on the fit, not a confidence interval for a future cut.
        if (std::abs(slope) > 0.20 || slope*slope*spread <= 9*error/(n - 2)) return;
        differenceHz = slope * captureHz / 1000.0;
        qualified = true;
    }
public:
    void Reset() { points.clear(); last = {}; qualified = false; }
    // A failed try-lock cannot supply evidence. Keep the points until the
    // next publication proves continuity or invalidates the whole window.
    void Miss() { qualified = false; }
    double Seconds() const {
        return points.empty() ? 0.0 :
            double(points.back().screen - points.front().screen) / last.frequency;
    }
    bool Ready() const { return qualified; }
    double DifferenceHz() const { return qualified ? differenceHz : 0.0; }
    void Observe(const ObservedVideoDelayV1& s, double captureHz)
    {
        // A stale publication casts no vote. A fresh endpoint must still
        // prove continuity with the last good one before resuming.
        if (!s.counts.fresh && !s.counts.error) { Miss(); return; }
        if (s.counts.error || !s.counts.intervals || !s.counts.displayed ||
            s.counts.cutoff <= 0 || s.frequency <= 0 || s.screen <= s.counts.cutoff ||
            !s.source || !s.generation || !s.epoch || !s.chain || !s.monitor || s.mode != 3 ||
            !(s.totalMs > 0 && s.totalMs < 2000) ||
            !PresentationConfig::MatchedCaptureRate(captureHz, s.hz)) {
            Reset();
            return;
        }
        if (!points.empty() && !Continuous(s)) Reset();
        if (!points.empty() && (s.source == last.source || s.screen == last.screen)) return;
        last = s;
        // UI redraws must not give a burst of observations extra weight.
        if (!points.empty() && s.screen - points.back().screen < s.frequency / 2) return;
        points.push_back({s.screen, s.totalMs});
        while (s.screen - points.front().screen > WindowSeconds * s.frequency) points.pop_front();
        Fit(captureHz);
    }
};
