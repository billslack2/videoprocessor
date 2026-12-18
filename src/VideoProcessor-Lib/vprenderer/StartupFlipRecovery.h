#pragma once
#include "PassiveDisplayStatistics.h"
#include <PresentationRates.h>
#include <cmath>
#include <algorithm>
#include <cstddef>

// A bounded startup check, not a playback clock. One ticket is issued at the
// live warm-up boundary. A new chain, queue, viewport or F12 cannot issue one.
class StartupFlipRecovery
{
public:
    using Delay = PassiveDisplayStatistics::DisplayDelay;
    struct Output {
        uint64_t generation, epoch, revision, viewport;
        uintptr_t chain, monitor;
        size_t reserve;
        bool Same(const Output& b) const {
            return generation == b.generation && epoch == b.epoch && revision == b.revision &&
                viewport == b.viewport && chain == b.chain && monitor == b.monitor && reserve == b.reserve;
        }
    };
    struct Submission {
        Output output;
        uint64_t source;
        int64_t now, frequency;
        double captureHz, displayHz;
        size_t depth;
        unsigned slots;
        bool eligible;
        double callbackAgeMs = 0; // capture callback to submission, independent of the observer
    };
    // First submitted source after input acquisition, a real surface
    // replacement/resize or an observed flip-mode change. An OSD reset,
    // queue edit, crop or same-size resize notification cannot re-arm it.
    class EarlyReserve
    {
        uint64_t signal = 0, lastSource = 0;
        int64_t first = 0, frequency = 0, closed = 0;
        Output output{};
        double referenceHz = 0;
        unsigned streak = 0;
        uintptr_t chain = 0, monitor = 0;
        int width = 0, height = 0;
        const char* reason = nullptr;
        int64_t signalUntil = 0;
        unsigned startupRepairs = 0;
        // The last wait before a depth change can already be late. Use
        // the median of three consecutive at-target ages on this output.
        Output baseline{};
        double baselineHz = 0, ages[3]{};
        uint64_t baselineSource = 0;
        unsigned baselineCount = 0;

    public:
        void Surface(const Output& o, int w, int h, int64_t now, int64_t ticks, bool enabled = true)
        {
            if (!enabled || !o.chain || !o.monitor || w <= 0 || h <= 0) return;
            if (chain && (chain != o.chain || monitor != o.monitor || width != w || height != h))
                Begin("surface_change",now,ticks);
            chain=o.chain; monitor=o.monitor; width=w; height=h;
        }

        void Flip(int64_t at, int64_t ticks, bool enabled = true)
        {
            if (enabled && at > first && at > closed) Begin("flip_change",at,ticks);
        }

        void Begin(const char* why, int64_t now, int64_t ticks)
        {
            reason = why;
            first = now;
            frequency = ticks;
            ClearEvidence();
        }

        bool Active(uint64_t input, int64_t now, int64_t ticks, bool startupEnabled)
        {
            if (input > signal) {
                signal = input;
                baselineSource = 0;
                baselineCount = 0;
                // A new signal invalidates checks from the previous input.
                // A later flip or surface change can still open its own check.
                if (!startupEnabled) {
                    Complete(now);
                    return false;
                }
                Begin("signal_start",now,ticks);
                startupRepairs = 0;
                signalUntil = now + 5 * ticks;
            }
            if (input != signal || !first) return false;
            if (ticks <= 0 || frequency != ticks || now < first ||
                (now >= signalUntil && now - first >= ticks))
                Complete(now);
            return first != 0;
        }

        const char* Reason() const { return reason; }
        void ClearEvidence() { streak = 0; }
        // A prime or stall repair can precede fullscreen reveal. Discard
        // its evidence and late mode notifications without losing the rest
        // of the signal window. Never reuse evidence across a repair.
        void Recovered(int64_t now) { closed = now; baselineSource = 0; baselineCount = 0; ClearEvidence(); }
        void Complete(int64_t now) { first = signalUntil = 0; Recovered(now); }

        // A second held refresh can arrive after the first correction.
        // Recheck only inside the original signal window and only from
        // fresh submissions. A later surface/flip change gets one repair.
        void Repaired(int64_t now)
        {
            if (now < signalUntil && ++startupRepairs < 3)
                Recovered(now);
            else
                Complete(now);
        }

        // A delayed notification can arrive after the source queue grew.
        // Record only at-target samples, never use raw depth after Present.
        void AtTarget(const Output& o, uint64_t source, double hz, double oldestMs)
        {
            const double age = oldestMs * hz / 1000.0;
            if (o.reserve < 2 || !(age >= o.reserve - 1.0 && age <= o.reserve)) return;
            if (!baselineCount || source != baselineSource+1 || !baseline.Same(o) ||
                !PresentationConfig::MatchedSourceRate(baselineHz,hz)) {
                baseline = o;
                baselineHz = hz;
                baselineCount = 0;
            }
            baselineSource = source;
            ages[0] = ages[1];
            ages[1] = ages[2];
            ages[2] = age;
            if (baselineCount < 3) ++baselineCount;
        }

        // A full extra frame can land at 4.45 periods instead of 4.95.
        // Ignore boundary jitter. Require a near-frame jump on this output,
        // or stronger persistence if there is no clean at-target baseline.
        bool Observe(const Output& o, uint64_t source, double hz, size_t depth,
            double oldestMs, bool reliable)
        {
            if (!first || !reliable || !source || !o.generation || !o.epoch || !o.monitor ||
                !o.chain || o.reserve < 2 || depth <= o.reserve ||
                !(oldestMs * hz >= (o.reserve + 0.125) * 1000.0)) {
                ClearEvidence();
                return false;
            }
            if (!streak || !output.Same(o) || source != lastSource + 1 ||
                !PresentationConfig::MatchedSourceRate(referenceHz,hz)) {
                streak = 0;
                output = o;
                referenceHz = hz;
            }
            lastSource = source;
            const double age = oldestMs * hz / 1000.0;
            const bool recent = baselineCount == 3 && source > baselineSource &&
                source - baselineSource <= hz && baseline.Same(o) &&
                PresentationConfig::MatchedSourceRate(baselineHz,hz);
            const double baselineAge = (std::max)((std::min)(ages[0],ages[1]),
                (std::min)(ages[2],(std::max)(ages[0],ages[1])));
            if (recent && age < baselineAge + 0.75) {
                ClearEvidence();
                return false;
            }
            return ++streak >= (recent || age >= o.reserve + 0.5 ? 4u : 8u);
        }
    };

    enum class Result { Waiting, Normal, CheckReserve, CheckSpare, CheckSource, Verified, StillHigh, Inconclusive };
    bool Pending() const { return pending; }
    bool SourcePending() const { return sourcePending; }
    bool CanAdvanceSource(int64_t ticket, const Output& output, uint64_t submittedSource,
                          size_t queued, double oldestMs, double hz) const {
        if (!sourcePending || ticket != start || !open || attempted || !output.Same(last.output) ||
            submittedSource != last.source || !SameRate(hz,hz) || queued != output.reserve+1) return false;
        const double age = oldestMs * hz / 1000.0;
        return age >= output.reserve && age < output.reserve+1;
    }
    void CheckedSource(bool advanced, int64_t now) {
        if (!sourcePending) return;
        sourcePending = false;
        if (!advanced) { Finish(Result::Inconclusive); return; }
        attempted = sourceAttempt = true;
        oldLead = lead;
        oldTotal = total;
        floor = now;
        ClearWindow();
    }
    // Independent flip can have one extra source already in the draw, even
    // with a normal DXGI lead and exactly the requested number still queued.
    static int DelayBand(const Delay& f, double hz, size_t reserve) {
        const double scale = hz / 1000.0;
        const double windows = f.leadMs * scale;
        const double submitted = (f.totalMs - f.leadMs) * scale - reserve;
        const double age = f.totalMs * scale - reserve;
        const bool normalLead = windows >= 2.25 && windows <= 3.25;
        // The capture clock starts before VP receives the frame. A settled
        // queue can therefore straddle the upper edge of the normal band.
        // Only admit that edge when the SAME displayed source left the FIFO
        // at the expected depth and reached scanout within the reserve, one
        // in-flight draw and three presentation slots. Never subtract this
        // delivery interval from the actual delay learned by scene correction.
        if (normalLead && f.mode == 3 && f.reserve == reserve && !f.needsReprime &&
            f.stableSince > 0 && f.stableSince < f.screen && submitted > 0 &&
            age <= 4.25 && f.callbackToScreenMs > 0) {
            const double delivery = (f.totalMs - f.callbackToScreenMs) * scale;
            const double queued = f.callbackToDequeueMs * scale - reserve;
            const double displayed = f.callbackToScreenMs * scale - reserve;
            const double inFlight = displayed - windows - queued;
            if (delivery >= 0 && delivery <= 0.25 && std::abs(queued) < 0.125 &&
                displayed < 4.0 && inFlight >= 0 && inFlight <= 1.0) return 1;
        }
        if (normalLead && submitted >= 1.15 &&
            submitted <= 2.05 && age >= 4.05 && age <= 5.0) return 3;
        if (!(submitted >= 0.1 && submitted <= 1.05)) return 0;
        if (windows >= 3.55 && windows <= 4.15 && age >= 4.0 && age <= 5.0) return 2;
        if (normalLead && age <= 3.95) return 1;
        return 0;
    }
    bool AllowsLearning(int64_t ticket, const Delay& f, double hz, size_t reserve) const {
        // Outside the startup path the scene controller still needs fresh,
        // self-consistent observations. Never restore an unverified extra frame.
        if (Active(ticket)) return false;
        return f.mode != 3 || DelayBand(f,hz,reserve) == 1;
    }
    double SampleLead() const { return sampleLead; }
    double SampleTotal() const { return sampleTotal; }
    bool Active(int64_t ticket) const { return ticket > 0 && (ticket > start || (ticket == start && open)); }
    bool Verifying() const { return open && attempted; }
    double Lead() const { return lead; }
    double Total() const { return total; }
    int64_t Ticket() const { return start; }
    const Submission& Last() const { return last; }
    bool SameRate(double captureHz, double displayHz) const {
        return PresentationConfig::SameCaptureMode(captureHz, displayHz, referenceHz);
    }

    Result Observe(int64_t ticket, const Submission& i, const Delay& f, const DisplayCountersV1& c)
    {
        if (!Active(ticket) || pending || sourcePending) return Result::Waiting;
        const bool firstAfterWarmup = start != ticket;
        if (firstAfterWarmup) {
            *this = {};
            start = ticket;
            open = true;
            floor = start;
        }
        const auto& o = i.output;
        if (c.cutoff && c.cutoff != ticket) return Finish(Result::Inconclusive);
        if (i.frequency <= 0 || i.now < floor || i.now - floor > (attempted ? 10 : 16) * i.frequency)
            return Finish(Result::Inconclusive);
        if (last.now && (!last.output.Same(o) || last.frequency != i.frequency || i.now <= last.now))
            return Finish(Result::Inconclusive);
        // Both clocks can switch together before the output epoch changes.
        // Never combine measurements or verify a repair across a rate switch.
        if (referenceHz && !SameRate(i.captureHz, i.displayHz))
            return Finish(Result::Inconclusive);
        if (last.source && i.source != last.source + 1) ClearWindow();
        last = i;
        // The initial prime can settle before fullscreen reveal. At the
        // live boundary only, hand a remaining surplus to the bounded queue
        // policy. Never turn later drift or a slow startup sample into a trim.
        if (!i.eligible || !o.generation || !o.epoch || !o.monitor || !o.chain || !i.source ||
            i.slots != 3 || o.reserve < 2 ||
            !PresentationConfig::MatchedCaptureRate(i.captureHz, i.displayHz)) {
            ClearWindow();
            return Result::Waiting;
        }
        if (i.depth != o.reserve) {
            ClearWindow();
            return firstAfterWarmup && i.depth > o.reserve && i.now - start <= i.frequency / 4
                ? Result::CheckReserve : Result::Waiting;
        }
        if (!referenceHz) referenceHz = i.displayHz;
        if (!stableSince) stableSince = i.now;
        // A busy publisher cannot block a frame or supply a vote.
        if (!c.fresh || (f.swapEnd > 0 && f.swapEnd < stableSince)) return Result::Waiting;
        if (!Matches(f,c,i.now) || (screen && (f.screen < screen || f.source < source ||
            f.screen - screen > i.frequency * 3 / 2 || !Continuous(c)))) {
            ClearWindow();
            return Result::Waiting;
        }
        if (screen && (f.screen == screen || f.source == source)) return Result::Waiting;
        sampleLead = f.leadMs;
        sampleTotal = f.totalMs;
        const int band = Band(f);
        if (band == 3) {
            // Confirm from a second clock. Ordinary queue jitter or an old
            // clock pair alone cannot authorize throwing away a live source.
            const double age = i.callbackAgeMs * i.displayHz / 1000.0 - o.reserve;
            if (!(age >= 1.0 && age < 2.0)) { ClearWindow(); return Result::Waiting; }
        }
        if (!band || (samples && band != classification)) {
            ClearWindow();
            return Result::Waiting;
        }
        if (!samples) first = f.screen;
        screen = f.screen;
        source = f.source;
        counts = c;
        classification = band;
        lead += (f.leadMs - lead) / ++samples;
        total += (f.totalMs - total) / samples;
        // Count distinct display reports in screen time, not UI ticks,
        // submissions, or a burst of delayed trace messages.
        if (samples < 4 || screen - first < 3 * i.frequency) return Result::Waiting;
        if (attempted) {
            if (band != 1) return Finish(Result::StillHigh);
            const auto improved = [&](double delta) {
                const double frames = delta * i.displayHz / 1000.0;
                return frames >= 0.55 && frames <= 1.45;
            };
            const bool leadOk = sourceAttempt ?
                std::abs(oldLead-lead) * i.displayHz <= 350.0 : improved(oldLead-lead);
            return Finish(leadOk && improved(oldTotal-total)
                ? Result::Verified : Result::Inconclusive);
        }
        if (band == 1) return Finish(Result::Normal);
        if (band == 3) {
            sourcePending = true;
            return Result::CheckSource;
        }
        pending = true;
        return Result::CheckSpare;
    }

    // Consume only at the next pre-dequeue safe point after checking the
    // actual containing monitor, queue head, and the latest observer publication.
    bool Take(int64_t ticket, int64_t now, const Delay& f, const DisplayCountersV1& c, bool current)
    {
        if (!pending) return false;
        pending = false;
        if (!current || ticket != start || now < last.now || now-last.now > last.frequency/10 ||
            now - start > 16 * last.frequency ||
            !Matches(f,c,now) || !Continuous(c) || f.screen < screen ||
            f.source < source || Band(f) != 2) {
            Finish(Result::Inconclusive);
            return false;
        }
        attempted = true;
        oldLead = lead;
        oldTotal = total;
        return true;
    }
    void CheckedSpare(bool retired, const Output& current, int64_t now)
    {
        if (!attempted || !retired || !last.output.Same(current)) {
            Finish(Result::Inconclusive);
            return;
        }
        floor = now;
        ClearWindow();
    }

private:
    void ClearWindow() {
        first = screen = stableSince = 0;
        source = samples = 0;
        total = lead = 0;
    }
    Result Finish(Result r) { open = pending = false; return r; }
    bool Continuous(const DisplayCountersV1& c) const {
        return DisplayEventsUnchanged(counts, c) &&
            c.displayed >= counts.displayed && c.intervals >= counts.intervals;
    }
    bool Matches(const Delay& f, const DisplayCountersV1& c, int64_t now) const {
        const auto& o = last.output;
        // PresentMon v2.1 Hardware_Independent_Flip. Composed modes can
        // legitimately carry extra latency with the very same slot depth.
        return c.fresh && !c.error && c.intervals && c.cutoff == start && f.mode == 3 &&
            f.MatchesOutput(o.generation, o.epoch, o.revision, o.viewport, o.chain) &&
            f.source && f.source <= last.source && f.swapEnd >= stableSince &&
            f.screen > f.swapEnd && f.Recent(now, 3 * last.frequency / 4);
    }
    int Band(const Delay& f) const {
        return DelayBand(f,last.displayHz,last.output.reserve);
    }
    double sampleLead = 0, sampleTotal = 0;
    bool sourcePending = false, sourceAttempt = false;
    Submission last{};
    DisplayCountersV1 counts{};
    int64_t start=0, floor=0, stableSince=0, first=0, screen=0;
    uint64_t source=0, samples=0;
    double referenceHz=0;
    double lead=0, total=0, oldLead=0, oldTotal=0;
    int classification=0;
    bool open=false, pending=false, attempted=false;
};
