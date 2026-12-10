#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

// Map the hardware timestamp timeline to QPC once per continuous source.
// Arrival jitter and swapchain credits never change the timeline's slope.
class CaptureDeliveryClock
{
public:
    void Reset() { *this = {}; }
    int64_t DeadlineNs(uint64_t generation, uint64_t epoch, int64_t pts,
        int64_t frequency, int64_t callbackNs, double hz, size_t reserve, bool discontinuity)
    {
        if (frequency <= 0 || callbackNs <= 0 || pts < 0 || !std::isfinite(hz) || hz < 1.0) {
            Reset();
            return 0;
        }
        const double elapsed = (double(pts) - double(originPts)) * 1.0e9 / frequency;
        if (!originNs || generation != source || epoch != output || discontinuity ||
            frequency != scale || pts < previous || std::abs(elapsed - (callbackNs-originNs)) > 5.0e8)
        {
            source = generation;
            output = epoch;
            originPts = pts;
            scale = frequency;
            originNs = callbackNs;
        }
        previous = pts;
        return originNs + std::llround((double(pts)-double(originPts))*1.0e9/frequency +
            reserve * 1.0e9 / hz);
    }
private:
    uint64_t source = 0, output = 0;
    int64_t originPts = 0, previous = 0, originNs = 0, scale = 0;
};

// Progressive CFR only. Work in units of display refreshes. The fraction left
// after rounding belongs to the next source, never to a cached repeat. Queries
// during admission/queue inspection are read-only, even over many flip slots.
class ProgressiveCadence
{
public:
    enum class Mode { Inactive, Matched, Integer, Fractional };
    Mode Kind() const { return mode; }
    const char* Name() const
    {
        switch (mode) {
        case Mode::Matched: return "matched";
        case Mode::Integer: return "integer";
        case Mode::Fractional: return "fractional";
        default: return "timestamp";
        }
    }
    bool Active() const { return mode != Mode::Inactive; }
    bool Matches(double sourceHz) const
    {
        return Active() && std::abs(sourceHz - inputHz) < 1e-6;
    }
    void Start(double sourceHz, double displayHz, uint64_t seq, double pts, uint64_t slot)
    {
        *this = {};
        if (!seq || !std::isfinite(pts) || !std::isfinite(sourceHz) ||
            !std::isfinite(displayHz) || sourceHz < 1 || displayHz < 1) return;
        inputHz = sourceHz;
        outputHz = displayHz;
        const double ratio = displayHz / sourceHz;
        const double multiple = std::round(ratio);
        // Nominal 1:1 and N:1 modes are corrected from capture timestamps,
        // never by changing the source clock. Stabilize 3:2 half-slot ties too.
        if (multiple >= 1 && std::abs(ratio - multiple) <= 0.002 * multiple) {
            mode = multiple == 1 ? Mode::Matched : Mode::Integer;
            step = multiple;
        } else {
            mode = Mode::Fractional;
            const double half = std::round(2 * ratio) / 2;
            step = half >= 0.5 && std::abs(ratio - half) <= 0.0001 * ratio ? half : ratio;
        }
        last = seq;
        lastPts = pts;
        due = slot;
    }
    // A sequence jump in 1:1 is not an invitation to replay a removed frame.
    // In conversion, several consecutive sources may share one display slot.
    bool Continuous(uint64_t seq, double pts) const
    {
        if (!Active() || seq <= last || !std::isfinite(pts) || pts <= lastPts) return false;
        const auto distance = seq - last;
        if (mode == Mode::Matched && distance != 1 &&
            !(distance == 2 && correction < 0)) return false;
        return distance <= 1 + std::ceil(inputHz / outputHz) &&
            std::abs((pts - lastPts) - double(distance) / inputHz) <= 1.0 / inputHz;
    }
    bool Due(uint64_t seq, double pts, uint64_t slot) const
    {
        if (seq == last) return slot >= due;
        if (!Continuous(seq, pts)) return true;
        return Boundary(seq) <= double(slot);
    }
    bool MayRetire(uint64_t next, double pts, uint64_t slot) const
    {
        if (!Continuous(next, pts) || next - last < 2) return false;
        // Wall-clock lateness by itself cannot evict a ready matched frame.
        if (mode == Mode::Matched && (correction >= 0 || next - last != 2)) return false;
        return Boundary(next) <= double(slot);
    }
    void Accept(uint64_t seq, double pts, uint64_t slot, double displayHz)
    {
        // A validated monitor rate can replace a nominal startup estimate.
        // Charge it only to this interval, never to all elapsed source time.
        outputHz = displayHz;
        const double advance = step * double(seq - last);
        const double rounded = RoundSlots(advance + fraction);
        fraction += advance - rounded;
        // If the queue could not spare the frame, don't charge a skipped
        // refresh. A subsequent decision still needs evidence of drift.
        const int applied = correction < 0 && (rounded < 1 ||
            (mode == Mode::Matched && seq - last == 1)) ? 0 : correction;
        const auto target = static_cast<uint64_t>(double(due) + rounded + applied);
        due = (std::max)(slot, target);
        drift += (pts - lastPts) * outputHz - advance - applied;
        lastPts = pts;
        last = seq;
        // One anomalous PTS cannot force a whole-refresh correction. Measure
        // sustained phase in refresh units, independent of source frame rate.
        const int direction = drift >= 0.75 ? 1 : drift <= -0.75 ? -1 : 0;
        if (!direction || direction != previousDirection) confirmations = 0;
        previousDirection = direction;
        correction = 0;
        if (direction && ++confirmations >= 3) {
            correction = direction;
            confirmations = 0;
        }
    }
private:
    static double RoundSlots(double slots) { return std::floor(slots + 0.5 + 1e-9); }
    double Boundary(uint64_t seq) const
    {
        return double(due) + RoundSlots(fraction + step * double(seq - last)) + correction;
    }
    Mode mode = Mode::Inactive;
    double inputHz = 0, outputHz = 0, step = 0, fraction = 0, drift = 0, lastPts = 0;
    uint64_t due = 0, last = 0;
    int correction = 0, previousDirection = 0, confirmations = 0;
};

// Render-thread-only next-unsubmitted-slot estimate, not scanout confirmation.
// Present(1) supplies bounded FIFO backpressure; this class never sleeps.
// Elapsed time only retires overdue slots after a stall. Source speed is unchanged.
class DisplayVsyncClock
{
public:
    void Reset()
    {
        const uint64_t nextSerial = scheduleSerial + 1;
        *this = {};
        scheduleSerial = nextSerial;
    }
    uint64_t ScheduleSerial() const { return scheduleSerial; }
    bool Active() const { return periodNs > 0.0; }
    bool Matches(uint64_t epoch, double hz) const
    {
        return Active() && generation == epoch && ValidRate(hz) &&
            std::abs(hz - refreshHz) <= (std::max)(0.05, refreshHz * 0.001);
    }
    static bool ValidRate(double hz)
    {
        return std::isfinite(hz) && hz >= 10.0 && hz <= 360.0;
    }
    void BeginSource(double pts, int64_t nowNs, uint64_t epoch, double hz,
        bool discontinuity, double timestampQuantumSeconds = 0.0,
        uint64_t sequence = 0, double progressiveHz = 0)
    {
        if (!std::isfinite(pts) || !ValidRate(hz)) { Reset(); return; }
        const bool plan = sequence && std::isfinite(progressiveHz) && progressiveHz >= 1;
        if (!Matches(epoch, hz) || discontinuity || plan != cadence.Active() ||
            (plan && (!cadence.Matches(progressiveHz) || !cadence.Continuous(sequence, pts))) ||
            pts < lastSourcePts || pts - lastSourcePts > 0.5)
        {
            cadence.Start(progressiveHz, hz, sequence, pts, 0);
            InvalidateFeedback();
            ++scheduleSerial;
            sourceOrigin = pts;
            wallOriginNs = nowNs;
            generation = epoch;
            refreshHz = hz;
            periodNs = 1e9 / hz;
            tick = 0;
        }
        // API timebase and device precision can differ. The captured DeckLink
        // PTS in the incident used a 10us grid despite its 1MHz API timebase.
        // Bound the uncertainty to 100us, far below a refresh interval.
        sourceTolerance = std::isfinite(timestampQuantumSeconds) ?
            (std::max)(1e-5, (std::min)(timestampQuantumSeconds, 1e-4)) : 1e-5;
        lastSourcePts = pts;
        SkipMissed(nowNs);
        if (plan && tick) {
            if (hz != refreshHz) {
                // Preserve the current slot's wall deadline and source time
                // while refining the duration of subsequent display slots.
                const auto deadline = DeadlineNs();
                const double source = SourcePts();
                refreshHz = hz;
                periodNs = 1e9 / hz;
                wallOriginNs = deadline - std::llround(tick * periodNs);
                sourceOrigin = source - tick / refreshHz;
            }
            cadence.Accept(sequence, pts, tick, hz);
        }
    }
    const ProgressiveCadence& Cadence() const { return cadence; }
    // Missed deadlines are retired, never repaid with a burst of presents.
    void SkipMissed(int64_t nowNs)
    {
        if (!Active() || nowNs <= DeadlineNs()) return;
        const double elapsedTicks = (nowNs - wallOriginNs) / periodNs;
        if (elapsedTicks >= static_cast<double>(tick) + 1.0)
            tick = static_cast<uint64_t>(std::floor(elapsedTicks + 1e-9));
    }
    int64_t DeadlineNs() const
    {
        return wallOriginNs + static_cast<int64_t>(std::llround(tick * periodNs));
    }
    // Leave bounded room for the configured presentation queue. This is a
    // work-ahead allowance, not permission to advance the clock indefinitely
    // when Present returns faster than the selected display cadence.
    int64_t SubmissionWaitNs(int64_t nowNs, unsigned presentationDepth) const
    {
        if (!Active()) return 0;
        const unsigned depth = (std::max)(1u, (std::min)(presentationDepth, 8u));
        const long double waitNs = static_cast<long double>(DeadlineNs()) -
            static_cast<long double>(nowNs) -
            static_cast<long double>(depth) * static_cast<long double>(periodNs);
        if (waitNs <= 0.0L) return 0;
        const long double maxNs = static_cast<long double>(
            (std::numeric_limits<int64_t>::max)());
        if (waitNs >= maxNs) return (std::numeric_limits<int64_t>::max)();
        return static_cast<int64_t>(std::ceil(waitNs));
    }
    double SourcePts() const { return sourceOrigin + tick / refreshHz; }
    double DecisionBandSeconds() const
    {
        // Raw capture phase can move by milliseconds, even with precise ticks.
        // Keep a bounded uncertainty band instead of toggling an entire refresh
        // because a timestamp moved across a binary boundary. At high refresh
        // rates the band remains at most one quarter of a display interval.
        return Active() ? (std::max)(sourceTolerance,(std::min)(0.003,0.25/refreshHz)) : sourceTolerance;
    }
    bool SourceDue(double pts, uint64_t sequence = 0) const
    {
        if (sequence && cadence.Active())
            return std::isfinite(pts) && cadence.Due(sequence, pts, tick);
        return !Active() || (std::isfinite(pts) && pts <= SourcePts() + DecisionBandSeconds());
    }
    // A conversion slot before the next source PTS must remain available
    // for a repeat. Only wait on capture time for a source-bearing slot.
    int64_t CaptureWaitNs(int64_t deadline, int64_t now, bool conversion, double pts, uint64_t sequence = 0) const
    {
        if (deadline <= now || (conversion && !SourceDue(pts, sequence))) return 0;
        return deadline - now;
    }
    bool CanRetireBefore(double nextPts, uint64_t sequence = 0) const
    {
        if (sequence && cadence.Active()) return cadence.MayRetire(sequence, nextPts, tick);
        // A merely eligible successor is not evidence that its predecessor is
        // stale. Require it to be unambiguously before the slot's other edge.
        return Active() && std::isfinite(nextPts) && nextPts < SourcePts() - DecisionBandSeconds();
    }
    void Submitted() { if (Active()) ++tick; }
    double SourceToleranceSeconds() const { return sourceTolerance; }
    bool HasFeedback() const { return feedback; }
    void InvalidateFeedback()
    {
        feedback = false;
        feedbackSamples = 0;
        lastSyncNs = 0;
        lastSyncRefresh = 0;
    }
    // mpv's guarded estimate of the last queued flip's display time. DXGI
    // counts are wrapping UINTs. Feedback disciplines only missed-slot timing;
    // it never changes the source origin or asserts that a flip was displayed.
    bool ObserveQueueTail(uint32_t lastPresent, uint32_t displayedPresent,
        uint32_t displayedRefresh, uint32_t syncRefresh, int64_t syncNs,
        int64_t nowNs, int64_t submittedNs, unsigned cap)
    {
        feedback=false;
        if (!Active() || !tick || !lastPresent || !displayedPresent ||
            !displayedRefresh || !syncRefresh || cap<1 || cap>8) return false;
        const int64_t maximumSampleAgeNs = std::max<int64_t>(250000000,
            static_cast<int64_t>(std::ceil(3.0 * periodNs)));
        if (syncNs <= 0 || syncNs > nowNs ||
            nowNs - syncNs > maximumSampleAgeNs) {
            InvalidateFeedback();
            return false;
        }
        const uint32_t queued=lastPresent-displayedPresent;
        const uint32_t elapsed=syncRefresh-displayedRefresh;
        if (queued>cap+1 || elapsed>cap+1 || queued<elapsed) return false;
        const int64_t tail=syncNs+static_cast<int64_t>(std::llround((queued-elapsed)*periodNs));
        if (tail<submittedNs || tail<nowNs-2*periodNs || tail>nowNs+(cap+2)*periodNs) return false;
        if (lastSyncNs && syncNs<lastSyncNs) { InvalidateFeedback(); return false; }
        if (syncNs!=lastSyncNs) {
            if (lastSyncNs) {
                const uint32_t refreshes=syncRefresh-lastSyncRefresh;
                const double measured=refreshes*1e9/static_cast<double>(syncNs-lastSyncNs);
                if (!refreshes || refreshes>32 ||
                    std::abs(measured-refreshHz)>(std::max)(0.2,refreshHz*0.02)) {
                    InvalidateFeedback(); return false;
                }
                ++feedbackSamples;
            }
            lastSyncNs=syncNs; lastSyncRefresh=syncRefresh;
        }
        if (feedbackSamples<2) return false;
        wallOriginNs=tail-static_cast<int64_t>(std::llround((tick-1)*periodNs));
        feedback=true;
        return true;
    }
private:
    ProgressiveCadence cadence;
    uint64_t generation = 0, tick = 0, scheduleSerial = 0;
    int64_t wallOriginNs = 0;
    double sourceOrigin = 0.0, lastSourcePts = 0.0;
    double refreshHz = 0.0, periodNs = 0.0, sourceTolerance = 1e-5;
    bool feedback=false;
    unsigned feedbackSamples=0;
    int64_t lastSyncNs=0;
    uint32_t lastSyncRefresh=0;
};

// Cached display repeats follow source timing, independently of queue readiness.
// A due head stays in the queue until dequeue-ready; the display keeps its last
// submitted image without an extra Present. Invalid timing cannot imply future.
inline bool ShouldPresentDisplayRepeat(const DisplayVsyncClock& clock,
    bool hasQueuedSource, bool headCadenceRepeat, double headSourcePts, uint64_t sequence = 0)
{
    return !hasQueuedSource ||
        (std::isfinite(headSourcePts) && !headCadenceRepeat &&
         !clock.SourceDue(headSourcePts, sequence));
}

// Shared by queue peeking and source acceptance. Once a timestamp domain is
// broken, keep a sequence/rate fallback anchored to the previous accepted PTS
// until the transport generation changes. Do not compare raw and fallback PTS.
class DisplaySourceClock
{
public:
    void Reset() { *this = {}; }
    bool Synthetic() const { return synthetic; }
    double Select(bool useRepeatCadence,double raw,uint64_t seq,double hz,
        uint64_t epoch,bool discontinuity)
    {
        if (useRepeatCadence) return Accept(raw,seq,hz,epoch,discontinuity);
        Reset();
        return std::isfinite(raw)?raw:static_cast<double>(seq)/hz;
    }
    double Preview(double raw, uint64_t seq, double hz, uint64_t epoch) const
    {
        if (!valid || epoch != generation)
            return std::isfinite(raw) ? raw : Fallback(seq, hz);
        if (seq == sequence) return normalized;
        const double step = seq > sequence ? Fallback(seq - sequence, hz) : NAN;
        const double delta = raw - rawPts;
        const bool plausible = !synthetic && std::isfinite(raw) &&
            std::isfinite(rawPts) && delta > 0 &&
            (!std::isfinite(step) || std::abs(delta-step) <= (std::max)(0.5,step*0.5));
        return plausible ? normalized + delta : normalized + step;
    }
    double Accept(double raw, uint64_t seq, double hz, uint64_t epoch, bool reset)
    {
        if (reset || epoch != generation) Reset();
        const double next = Preview(raw, seq, hz, epoch);
        if (valid && seq != sequence &&
            (!std::isfinite(raw) || !std::isfinite(rawPts) || raw <= rawPts ||
             (std::isfinite(next) && std::abs((raw-rawPts)-(next-normalized)) > 1e-7)))
            synthetic = true;
        if (!valid) synthetic = !std::isfinite(raw);
        if (std::isfinite(next)) {
            valid=true; generation=epoch; sequence=seq; normalized=next; rawPts=raw;
        }
        return next;
    }
private:
    static double Fallback(uint64_t seq, double hz)
    {
        return std::isfinite(hz) && hz > 0 ? static_cast<double>(seq)/hz : NAN;
    }
    bool valid=false, synthetic=false;
    uint64_t generation=0, sequence=0;
    double rawPts=0, normalized=0;
};

// A profile transition can compile shaders or block in the driver. Retire its
// timing estimate after one successful changed output, then anchor fresh on
// the next source. Failed presents must not consume this recovery request.
class DisplayCadenceTransition
{
public:
    void OutputChanged() { pending=true; }
    bool Presented(bool successful,bool timingActive) {
        if (!successful) return false;
        const bool restart=pending&&timingActive;
        pending=false;
        return restart;
    }
private:
    bool pending=false;
};
