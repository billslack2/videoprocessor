#pragma once

#include "OsdDisplayRate.h"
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
    static constexpr double ProjectionSeconds = 599.0;
private:
    struct Point { int64_t screen; double ms; bool startsSegment; };
    std::deque<Point> points;
    ObservedVideoDelayV1 last{};
    double differenceHz = 0;
    bool qualified = false, paused = false;
    unsigned confirmations = 0;
    // Keep the last trusted endpoint fixed throughout a short interruption.
    // A probe never contributes a point or advances the timeout.
    bool recovering = false;
    ObservedVideoDelayV1 probe{};
    int64_t probeStart = 0;
    double slope = 0; // ms/s, from the last fit, never from a queue step

    // A missing interval can break the observer's per-refresh accounting
    // without changing either clock. Only the OSD fit may bridge that hole.
    // Continuous also checks identity, one source per display and elapsed time.
    bool SameCadence(const ObservedVideoDelayV1& s) const
    {
        const auto& a = last.counts;
        const auto& b = s.counts;
        if (b.dxgiHeld != a.dxgiHeld) return false;
        const auto elapsed = s.screen - last.screen;
        const bool shortRead = double(elapsed) / s.frequency <= 3;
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

    bool SameOutput(const ObservedVideoDelayV1& s) const
    {
        return last.counts.cutoff == s.counts.cutoff && last.generation == s.generation &&
            last.epoch == s.epoch && last.revision == s.revision && last.viewport == s.viewport &&
            last.chain == s.chain && last.monitor == s.monitor && last.frequency == s.frequency &&
            PresentationConfig::MatchedSourceRate(last.hz, s.hz) &&
            s.counts.intervals >= last.counts.intervals &&
            s.counts.displayed >= last.counts.displayed && s.source >= last.source &&
            s.screen >= last.screen;
    }

    bool Continuous(const ObservedVideoDelayV1& s) const
    {
        return SameOutput(s) && s.source - last.source == s.counts.displayed - last.counts.displayed &&
            ((s.source == last.source) == (s.screen == last.screen)) &&
            double(s.screen - last.screen) / s.frequency <= 10 &&
            std::abs(s.totalMs - last.totalMs) < 200.0 / s.hz && SameCadence(s);
    }

    // A loss of events is not proof of uninterrupted playback. Only reuse
    // the clock slope. Require the same output, advancing present times and
    // agreement of both endpoint clocks with the actual source advance.
    bool ClockAgrees(const ObservedVideoDelayV1& s, double captureHz, bool afterLoss) const
    {
        if (!SameOutput(s) || (afterLoss && (!qualified || confirmations)))
            return false;
        const auto& a = last.counts;
        const auto& b = s.counts;
        const auto sources = s.source - last.source;
        const auto shown = b.displayed - a.displayed;
        const double seconds = double(s.screen - last.screen) / s.frequency;
        const auto intervals = b.intervals - a.intervals;
        if (b.held != a.held || b.dxgiHeld != a.dxgiHeld || b.dxgiIntervals < a.dxgiIntervals ||
            b.repeated != a.repeated || b.discarded != a.discarded ||
            !shown || shown > sources || intervals > shown || seconds <= 0 ||
            a.firstPresent != b.firstPresent || a.lastPresent <= 0 || b.lastPresent <= a.lastPresent)
            return false;
        if (afterLoss) {
            if (b.gaps <= a.gaps || (intervals == sources && seconds <= 10) || seconds > 30)
                return false;
        } else if (b.gaps != a.gaps || intervals != sources || seconds > 3) return false;
        const double present = double(b.lastPresent - a.lastPresent) / s.frequency;
        const double change = s.totalMs - last.totalMs;
        // An output stall may shift scanout by one or two whole refreshes
        // while capture and submission both continue. Retain only the
        // within-segment slope if all submitted sources were accounted for.
        const double offset = (change - slope * seconds) * s.hz / 1000.0;
        const double step = std::round(offset);
        if (afterLoss && shown == sources && intervals < sources && seconds <= 3 &&
            (std::abs(step)==1 || std::abs(step)==2) && std::abs(offset-step)<0.05 &&
            std::abs(present*captureHz-double(sources))<0.20 &&
            std::abs(seconds*s.hz-double(sources)-step)<0.20 &&
            std::abs((seconds-change/1000.0)*captureHz-double(sources))<0.20)
            return true;
        return std::abs(present - seconds) * s.hz < 1.0 &&
            std::abs(seconds * s.hz - double(sources)) < 0.20 &&
            std::abs((seconds - change / 1000.0) * captureHz - double(sources)) < 0.20 &&
            std::abs(change - slope * seconds) < 50.0 / s.hz;
    }

    bool CanPause(const ObservedVideoDelayV1& s) const
    {
        return !points.empty() && !confirmations && SameOutput(s) &&
            last.counts.lastPresent > 0 && s.counts.firstPresent == last.counts.firstPresent &&
            s.counts.gaps >= last.counts.gaps && s.counts.held >= last.counts.held &&
            s.counts.repeated >= last.counts.repeated && s.counts.discarded >= last.counts.discarded &&
            s.counts.dxgiHeld >= last.counts.dxgiHeld &&
            double(s.screen-last.screen)/s.frequency <= 10.0;
    }

    // A compositor excursion or a planned correction can break the mapping
    // of submissions to sources. Prove both endpoint clocks independently
    // and start a new intercept. Never infer outcomes inside the break.
    bool Reacquired(const ObservedVideoDelayV1& s, double captureHz, bool sameClocks)
    {
        paused = recovering = true;
        const auto agrees = [&](const ObservedVideoDelayV1& a, bool across) {
            if (s.source<=a.source || s.screen<=a.screen ||
                s.counts.lastPresent<=a.counts.lastPresent || s.counts.displayed<=a.counts.displayed)
                return false;
            const double sources=double(s.source-a.source);
            const double seconds=double(s.screen-a.screen)/s.frequency;
            const double capture=seconds-(s.totalMs-a.totalMs)/1000.0;
            const double present=double(s.counts.lastPresent-a.counts.lastPresent)/s.frequency;
            const double offset=seconds*s.hz-sources;
            if (std::abs(capture*captureHz-sources)>=0.20 ||
                std::abs(offset-std::round(offset))>=0.20 ||
                std::abs(offset)>(across ? 2.20 : 0.20) ||
                std::abs(present-capture)*s.hz>=1.0) return false;
            if (across) return true;
            return seconds<=2 && DisplayEventsUnchanged(a.counts,s.counts) &&
                a.counts.dxgiHeld==s.counts.dxgiHeld &&
                s.counts.displayed-a.counts.displayed==s.source-a.source &&
                s.counts.intervals>=a.counts.intervals &&
                s.counts.intervals-a.counts.intervals==s.source-a.source &&
                std::abs(s.totalMs-a.totalMs)<50.0/s.hz;
        };
        // After a long outage, a confirmed physical signal can survive a new
        // swap chain or source numbering. Only compare *new* adjacent samples.
        // Never connect delay or source counters across that boundary.
        if (s.mode!=3 || (!sameClocks && !agrees(last,true)) || s.counts.lastPresent<=0) {
            probeStart=0;
            return false;
        }
        if (probeStart && (probe.generation!=s.generation || probe.epoch!=s.epoch ||
            probe.chain!=s.chain || probe.viewport!=s.viewport || probe.revision!=s.revision ||
            probe.counts.cutoff!=s.counts.cutoff)) probeStart=0;
        if (probeStart && s.screen==probe.screen && s.source==probe.source) return false;
        if (!probeStart || !agrees(probe,false)) probeStart=s.screen;
        probe=s;
        if (s.screen-probeStart < 3*s.frequency) return false;
        recovering=false;
        probeStart=0;
        return true;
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
        const double span = time(points.back());
        const auto weight = [span](double x) {
            const double edge = x < span - x ? x : span - x;
            return edge < span * 0.20 ? edge / (span * 0.20) : 1.0;
        };
        // One intercept per observed segment. An offset across an outage
        // has no leverage on the slope. Only within-segment variation counts.
        double spread = 0, covariance = 0, variation = 0, df = -1;
        for (auto first = points.begin(); first != points.end();) {
            auto end = first;
            double n = 0, sx = 0, sy = 0;
            do {
                const double x = time(*end), w = weight(x);
                n += w;
                sx += w*x;
                sy += w*(end->ms - start);
                ++end;
            } while (end != points.end() && !end->startsSegment);
            if (n > 0) {
                df += n - 1;
                const double mx = sx/n, my = sy/n;
                for (auto it = first; it != end; ++it) {
                    const double x = time(*it), w = weight(x);
                    const double dx = x - mx, dy = it->ms - start - my;
                    spread += w*dx*dx;
                    covariance += w*dx*dy;
                    variation += w*dy*dy;
                }
            }
            first = end;
        }
        if (!(df > 0 && spread > 0)) return;
        slope = covariance / spread;
        // Residual sum of squares for the common slope. Roundoff can
        // produce a tiny negative residual on an exactly linear trace.
        const double error = variation - slope*covariance;
        if (!std::isfinite(slope) || !std::isfinite(error) || std::abs(slope) > 0.20 ||
            slope == 0 || slope*slope*spread <= 9*error/df) return;
        differenceHz = slope * captureHz / 1000.0;
        qualified = true;
    }
public:
    void Reset() { points.clear(); last = {}; qualified = paused = recovering = false; confirmations = 0; probeStart = 0; }
    // Missing data cannot vote. Keep the last fit for validation only.
    void Miss() { paused = true; }
    double Seconds() const {
        if (points.empty()) return 0;
        int64_t ticks = 0, previous = points.front().screen;
        for (const auto& p : points) {
            if (!p.startsSegment) ticks += p.screen - previous;
            previous = p.screen;
        }
        return double(ticks) / last.frequency;
    }
    bool Recovering() const { return recovering; }
    bool Ready() const { return qualified && !paused && !confirmations; }
    double DifferenceHz() const { return Ready() ? differenceHz : 0.0; }
    void PauseRenderer()
    {
        if (points.empty()) return;
        paused=recovering=true;
        probeStart=0;
        confirmations=0;
    }
    void Observe(const ObservedVideoDelayV1& s, double captureHz, bool validatedSignal=false)
    {
        // A stale publication casts no vote. A fresh endpoint must still
        // prove continuity with the last good one before resuming.
        if (!s.counts.fresh && !s.counts.error) { Miss(); return; }
        // The caller has already checked the HDMI signal, monitor name,
        // nominal capture/display modes and rate source. Also require the
        // actual output monitor, QPC clock and refresh family to agree.
        const bool sameClocks=validatedSignal && !points.empty() &&
            last.monitor==s.monitor && last.frequency==s.frequency &&
            PresentationConfig::MatchedSourceRate(last.hz,s.hz) &&
            PresentationConfig::MatchedCaptureRate(captureHz,s.hz) &&
            s.screen>=last.screen && double(s.screen-last.screen)/s.frequency<WindowSeconds;
        if (sameClocks && (s.counts.error || !s.counts.intervals || !s.counts.displayed ||
            s.mode!=3 || !s.source || !s.generation || !s.epoch || !s.chain ||
            s.counts.cutoff<=0 || s.screen<=s.counts.cutoff || !(s.totalMs>0 && s.totalMs<2000))) {
            PauseRenderer();
            return;
        }
        if (s.counts.error || !s.counts.intervals || !s.counts.displayed ||
            s.counts.cutoff <= 0 || s.frequency <= 0 || s.screen <= s.counts.cutoff ||
            !s.source || !s.generation || !s.epoch || !s.chain || !s.monitor ||
            !(s.totalMs > 0 && s.totalMs < 2000) ||
            !PresentationConfig::MatchedCaptureRate(captureHz, s.hz)) {
            Reset();
            return;
        }
        if (s.mode!=3) {
            if (CanPause(s)) { recovering=paused=true; probeStart=0; }
            else Reset();
            return;
        }
        // A loss notification may precede the next measured source. Do not
        // erase the only pre-loss endpoint or advance its counters on a poll.
        if (!points.empty() && SameOutput(s) && s.source == last.source && s.screen == last.screen &&
            s.counts.gaps > last.counts.gaps && s.counts.displayed == last.counts.displayed &&
            s.counts.intervals == last.counts.intervals && s.counts.lastPresent == last.counts.lastPresent &&
            s.counts.held == last.counts.held && s.counts.dxgiHeld == last.counts.dxgiHeld &&
            s.counts.repeated == last.counts.repeated && s.counts.discarded == last.counts.discarded) {
            Miss();
            return;
        }
        // Only the display clock spans a view change. Start a separate
        // delay segment so a small change in processing cost cannot look
        // like drift. Retain even a still-growing measurement window.
        const bool view = !points.empty() && !confirmations &&
            ProvenViewportContinuity(last,s) && std::abs(s.totalMs-last.totalMs)<50.0/s.hz;
        bool resumed = false;
        bool rejoined = false;
        if (sameClocks && !recovering && ((paused && s.screen-last.screen>2*s.frequency) ||
            (confirmations && s.screen>last.screen && !ClockAgrees(s,captureHz,false))))
            PauseRenderer();
        if (recovering || (!points.empty() && !view && !Continuous(s))) {
            resumed = !recovering && ClockAgrees(s, captureHz, true);
            if (!resumed && (sameClocks || CanPause(s))) {
                if (!Reacquired(s,captureHz,sameClocks)) return;
                confirmations = 0;
                rejoined = true;
            } else if (!resumed) Reset();
        }
        if (!points.empty() && ((!rejoined && s.source == last.source) || s.screen == last.screen)) return;
        if (confirmations && !ClockAgrees(s, captureHz, false)) Reset();
        last = s;
        // UI redraws must not give a burst of observations extra weight.
        if (!view && !resumed && !rejoined && !points.empty() && double(s.screen - points.back().screen) / s.frequency < 0.5) return;
        points.push_back({s.screen, s.totalMs, resumed || view || rejoined});
        // Bound retention in wall time, but never count the outage as evidence.
        while (double(s.screen - points.front().screen) / s.frequency > WindowSeconds) points.pop_front();
        paused = false;
        if (resumed) confirmations = 2;
        else if (confirmations) --confirmations;
        Fit(captureHz);
    }
};
