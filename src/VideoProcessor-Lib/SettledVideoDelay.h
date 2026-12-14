#pragma once
#include "PlaybackCounters.h"
#include <cmath>

// UI timer only. Every vote is an actual, source-correlated display report.
// The render thread owns neither this window nor any action dispatch.
class SettledVideoDelay
{
public:
    void Arm(int64_t cutoff) { *this = {}; ticket = cutoff; }
    bool Pending() const { return ticket > 0; }

    // Returns a positive whole millisecond value once per live start.
    int Observe(const ObservedVideoDelayV1& s)
    {
        if (!Pending()) return 0;
        if (s.counts.cutoff != ticket || !s.counts.fresh || s.counts.error || !s.counts.intervals ||
            !s.generation || !s.epoch || !s.chain || !s.monitor || !s.source || !s.mode ||
            s.frequency <= 0 || s.screen <= ticket || !(s.hz >= 10 && s.hz <= 500) ||
            !(s.totalMs >= 1 && s.totalMs < 60000)) {
            votes = 0;
            return 0;
        }
        if (votes && (!SameOutput(s) || s.screen < last.screen || s.source < last.source ||
            s.screen - last.screen > 3 * s.frequency ||
            s.counts.gaps != last.counts.gaps || s.counts.discarded != last.counts.discarded ||
            s.counts.held != last.counts.held || s.counts.repeated != last.counts.repeated ||
            s.counts.intervals < last.counts.intervals))
            votes = 0;
        if (votes && (s.screen == last.screen || s.source == last.source)) return 0;
        // Reject a step in latency, including a correction which did not change the chain.
        const double tolerance = 200.0 / s.hz;
        if (votes && (s.totalMs < high - tolerance || s.totalMs > low + tolerance)) votes = 0;
        if (!votes) {
            first = s.screen;
            low = high = s.totalMs;
            sum = 0;
        }
        last = s;
        if (s.totalMs < low) low = s.totalMs;
        if (s.totalMs > high) high = s.totalMs;
        sum += s.totalMs;
        if (++votes < 3 || s.screen - first < s.frequency * 3 / 2) return 0;
        ticket = 0;
        // Trim both extremes. With three observations this is the median.
        return int(std::lround((sum - low - high) / (votes - 2)));
    }

private:
    bool SameOutput(const ObservedVideoDelayV1& s) const {
        return last.generation == s.generation && last.epoch == s.epoch &&
            last.revision == s.revision && last.viewport == s.viewport &&
            last.chain == s.chain && last.monitor == s.monitor && last.mode == s.mode &&
            last.frequency == s.frequency && std::abs(last.hz - s.hz) <= s.hz * 0.0002;
    }
    ObservedVideoDelayV1 last{};
    int64_t ticket=0, first=0;
    unsigned votes=0;
    double low=0, high=0, sum=0;
};
