#pragma once
#include "PlaybackCounters.h"
#include "PresentationRates.h"
#include <deque>
#include <algorithm>

// UI clocks may survive a framing publication only if both endpoints
// prove the same uninterrupted one-to-one display cadence. No permission
// to reuse a layout, a correction vote or an unobserved present.
inline bool ProvenViewportContinuity(const ObservedVideoDelayV1& prior,
    const ObservedVideoDelayV1& next)
{
    const auto& a=prior.counts;
    const auto& b=next.counts;
    if (prior.mode!=3 || next.mode!=3 || prior.generation!=next.generation ||
        prior.epoch!=next.epoch || prior.chain!=next.chain || prior.monitor!=next.monitor ||
        prior.frequency!=next.frequency || next.frequency<=0 ||
        next.viewport<=prior.viewport || next.revision<=prior.revision ||
        !PresentationConfig::MatchedSourceRate(prior.hz,next.hz) ||
        a.cutoff!=b.cutoff || !DisplayEventsUnchanged(a,b) || a.dxgiHeld!=b.dxgiHeld ||
        !prior.source || next.source<=prior.source || next.screen<=prior.screen ||
        a.lastPresent<=0 || b.lastPresent<=a.lastPresent ||
        b.intervals<=a.intervals || b.displayed<=a.displayed) return false;
    const auto frames=next.source-prior.source;
    const double elapsed=double(next.screen-prior.screen)/next.frequency;
    const double present=double(b.lastPresent-a.lastPresent)/next.frequency;
    return elapsed<=3 && b.displayed-a.displayed==frames && b.intervals-a.intervals==frames &&
        std::abs(elapsed*next.hz-double(frames))<0.20 && std::abs(present-elapsed)*next.hz<1.0;
}

// Measured capture-to-screen offset for the OSD only. The scene controller
// can relearn its target during a profile publication. Keep a separate
// origin for this output, using only independent-flip measurements.
class OsdClockOffset
{
    struct Point { int64_t screen; double ms; };
    std::deque<Point> points;
    ObservedVideoDelayV1 last{};
    double origin = 0, stepsMs = 0;
    ScanoutProgress previous{};
    bool stepChanged=false;
    uint64_t signal = 0;
public:
    void Reset() { points.clear(); last={}; previous={}; origin=stepsMs=0; stepChanged=false; }
    double AccountedMs() const { return stepsMs; }
    bool StepChanged() const { return stepChanged; }
    double OriginMs() const { return origin; }

    bool Observe(const ObservedVideoDelayV1& s, double& offset, uint64_t inputSignal=0,
        const ScanoutProgress& progress={})
    {
        stepChanged=false;
        if (signal!=inputSignal) Reset();
        signal=inputSignal;
        if (!s.counts.fresh || s.counts.error) { points.clear(); return false; }
        if (s.counts.cutoff<=0 || s.screen<=s.counts.cutoff ||
            !s.generation || !s.epoch || !s.chain || !s.monitor || !s.source ||
            s.frequency<=0 || !(s.hz>=10 && s.hz<=500)) {
            Reset();
            return false;
        }
        if (last.screen && (s.monitor!=last.monitor || s.frequency!=last.frequency ||
            !PresentationConfig::MatchedSourceRate(s.hz,last.hz) || s.screen<last.screen))
            Reset();
        if (last.screen && (s.generation!=last.generation || s.epoch!=last.epoch ||
            s.chain!=last.chain || s.counts.cutoff!=last.counts.cutoff || s.source<last.source ||
            ((s.viewport!=last.viewport || s.revision!=last.revision) &&
                !ProvenViewportContinuity(last,s)))) {
            if (!inputSignal) Reset();
            else { points.clear(); last={}; }
        }
        if (s.mode!=3 || !(s.totalMs>0 && s.totalMs<2000)) {
            points.clear();
            return false;
        }
        const bool duplicate = last.screen && s.screen==last.screen && s.source==last.source;
        if (duplicate && points.empty()) return false;
        // Remove the signed whole-refresh change from accumulated clock
        // drift exactly once. Raw timing error stays relative to the scene
        // target. A hold and a skip in one batch can have zero net effect.
        if (last.screen && progress.tracked && previous.tracked && progress.serial>previous.serial) {
            stepChanged=true;
            const double frames=(double(progress.held)-previous.held) +
                (double(progress.reused)-previous.reused) - (double(progress.skipped)-previous.skipped);
            const double step=frames*1000.0/s.hz;
            if (origin && progress.screen>last.screen && progress.screen<=s.screen &&
                std::abs(s.totalMs-last.totalMs-step)<250.0/s.hz)
                stepsMs+=step;
            points.clear();
        }
        previous=progress;
        // Never smooth a queue step into a series of fractional frames.
        if (last.screen && (s.screen-last.screen>last.frequency ||
            !DisplayEventsUnchanged(last.counts,s.counts) || last.counts.dxgiHeld!=s.counts.dxgiHeld ||
            std::abs(s.totalMs-last.totalMs)>500.0/s.hz)) points.clear();
        last=s;
        while (!points.empty() && double(s.screen-points.front().screen)/s.frequency>1.25)
            points.pop_front();
        if (points.empty() || (!duplicate && double(s.screen-points.back().screen)/s.frequency>=0.1))
            points.push_back({s.screen,s.totalMs});
        if (!origin && (points.size()<2 || double(s.screen-points.front().screen)/s.frequency<0.75))
            return false;
        double sorted[16]; // At most 13 distinct points in 1.25 seconds.
        size_t n=0;
        for (const auto& p:points) sorted[n++]=p.ms;
        std::sort(sorted,sorted+n);
        const double median=(sorted[(n-1)/2]+sorted[n/2])*0.5;
        if (!origin) origin=median;
        offset=median-origin-stepsMs;
        return true;
    }
};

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
        if (ProvenViewportContinuity(last,s)) return true;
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
