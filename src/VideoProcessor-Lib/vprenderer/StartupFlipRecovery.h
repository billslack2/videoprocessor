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
    // Read the actual output after warmup, independently of the earlier
    // fullscreen prime. A stats reset is a boundary, not a delay reference.
    class SettledQueue {
        int64_t start=0, deadline=0, after=0;
        Output bound{};
        double rate=0, before=0, baseline=0;
        unsigned attempts=0;
        static constexpr unsigned MaxAttempts=3;
        uint64_t last=0, candidate=0;
        bool done=false, reported=false;
        int64_t lateSince=0, limitScreen=0;
        DisplayCountersV1 lateCounts{};
    public:
        bool ReportRequest() {
            if (reported) return false;
            reported=true;
            return true;
        }
        // A refused advance is not a step. Carry only the measured episode
        // across the startup boundary and require a new display observation.
        bool LateReference(int64_t ticket,const Output& o,double hz,int64_t now,int64_t frequency,
                           const Delay& f,const DisplayCountersV1& c,int preference) const {
            if (!limitScreen || preference || ticket!=start || frequency<=0 || now>deadline ||
                !bound.Same(o) || !PresentationConfig::MatchedSourceRate(rate,hz) ||
                !c.fresh || c.error || c.cutoff!=ticket || !DisplayEventsUnchanged(lateCounts,c) ||
                c.displayed<=lateCounts.displayed || f.source<=last || f.screen<=limitScreen ||
                f.mode!=3 || f.reserve!=o.reserve || f.heldAt || f.offTargetSince!=lateSince ||
                !f.MatchesOutput(o.generation,o.epoch,o.revision,o.viewport,o.chain) ||
                !f.Recent(now,frequency/2) || f.phaseSince<start || f.phaseSince>lateSince ||
                f.stableSince<start || f.stableSince>lateSince) return false;
            const double period=1000./hz;
            const auto t=RefillPhase::Target(f.totalMs,f.callbackToScreenMs,
                f.callbackToDequeueMs,o.reserve,hz,preference);
            return t.retry && std::abs(t.error-period)<=t.tolerance && f.leadMs>=2*period &&
                f.callbackToDequeueMs/period-o.reserve<1 && std::abs(f.totalMs-before)<=0.10*period;
        }
        bool Watching(int64_t ticket,int64_t now) const {
            return ticket>0 && (ticket>start || (ticket==start && !done && now<deadline));
        }
        enum class Result { Waiting, Keep, Advance, Verified, Unverified, Stable, Limit };
        Result Observe(int64_t ticket,const Submission& i,const Delay& f,
                       const DisplayCountersV1& c,int preference) {
            candidate=0;
            if (!Watching(ticket,i.now) || i.frequency<=0 || i.now<ticket) return Result::Waiting;
            if (ticket>start) {
                *this={};
                start=ticket;
                deadline=start+30*i.frequency;
            }
            const auto& o=i.output;
            if (!i.eligible || i.now>=deadline || i.now-start<2*i.frequency ||
                !o.monitor || !o.chain || !o.generation || !o.epoch || i.slots!=3 ||
                i.depth!=o.reserve || !PresentationConfig::MatchedCaptureRate(i.captureHz,i.displayHz) ||
                !c.fresh || c.error || c.cutoff!=start || f.mode!=3 || !f.source ||
                f.source>=i.source || f.source<=last || f.reserve!=o.reserve ||
                !f.MatchesOutput(o.generation,o.epoch,o.revision,o.viewport,o.chain) ||
                !f.Recent(i.now,i.frequency/2) || f.phaseSince<start || f.stableSince<start ||
                f.screen-f.phaseSince<i.frequency || f.screen-f.stableSince<i.frequency ||
                (after && (f.stableSince<after || f.screen-after<i.frequency || !bound.Same(o) ||
                    !PresentationConfig::MatchedSourceRate(rate,i.displayHz)))) return Result::Waiting;
            const double period=1000./i.displayHz;
            const auto t=RefillPhase::Target(f.totalMs,f.callbackToScreenMs,
                f.callbackToDequeueMs,o.reserve,i.displayHz,preference);
            // Target enforces the lower reserve bound. A display wait can
            // consume the rest of this capture interval with the FIFO full.
            if (!t || f.callbackToDequeueMs/period-o.reserve>=1.0) return Result::Waiting;
            last=f.source;
            const bool inRange=!t.retry && std::abs(t.error)<=t.tolerance;
            // A confirmed extra refresh can land inside the tolerance at
            // both ends. Only restore a previously observed safe phase.
            if (baseline && (!bound.Same(o) || !PresentationConfig::MatchedSourceRate(rate,i.displayHz)))
                baseline=0;
            const bool slipped=baseline && !preference &&
                std::abs((f.totalMs-baseline)/period-1)<=0.10 &&
                f.totalMs-period>=t.center-0.5*period;
            if (after) {
                after=0;
                if (inRange && !slipped && std::abs((before-f.totalMs)/period-1)<=0.10) {
                    baseline=f.totalMs;
                    return Result::Verified;
                }
                // Require another independent sample before a retry. Never
                // move the original deadline or spend a retry on stale data.
                return Result::Unverified;
            }
            if (inRange && !slipped) {
                const bool first=!baseline;
                baseline=f.totalMs;
                bound=o;
                rate=i.displayHz;
                if (f.screen-f.phaseSince>=10*i.frequency && f.screen-f.stableSince>=10*i.frequency) {
                    done=true;
                    return Result::Stable;
                }
                return first ? Result::Keep : Result::Waiting;
            }
            if ((!slipped && (!t.retry || f.offTargetSince<start || f.screen-f.offTargetSince<i.frequency)) ||
                std::abs(t.error-period)>t.tolerance || f.leadMs<2*period) return Result::Waiting;
            if (attempts>=MaxAttempts || deadline-i.now<2*i.frequency) {
                if (!attempts && !preference && t.retry && !f.heldAt && lateSince>=start &&
                    f.offTargetSince==lateSince && f.screen-lateSince>=2*i.frequency &&
                    bound.Same(o) && PresentationConfig::MatchedSourceRate(rate,i.displayHz) &&
                    DisplayEventsUnchanged(lateCounts,c) && std::abs(f.totalMs-before)<=0.10*period) {
                    limitScreen=f.screen;
                    lateCounts=c;
                }
                done=true;
                return Result::Limit;
            }
            lateSince=t.retry && !preference ? f.offTargetSince : 0;
            lateCounts=c;
            candidate=i.source;
            bound=o;
            rate=i.displayHz;
            before=f.totalMs;
            return Result::Advance;
        }
        bool Ready(uint64_t source) const { return source && candidate==source && !after && !done; }
        unsigned Attempts() const { return attempts; }
        void Advanced(int64_t now) {
            if (!candidate || done || after || now>=deadline) return;
            ++attempts;
            reported=false;
            after=now;
            candidate=0;
        }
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
        bool InSignalWindow(int64_t now) const { return signalUntil && now<signalUntil; }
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
        // In matched 24p, Present can have just over two periods left
        // even when the same source met the full FIFO and scanout target.
        // Admit only the early half of the automatic target on a stable
        // independent flip. Keep the measured age, including delivery.
        if (windows >= 2.0 && windows < 2.25 && hz < 30 && f.mode == 3 &&
            f.reserve == reserve && !f.needsReprime && !f.uncertainPhase &&
            !f.heldAt && !f.offTargetSince && f.phaseSince > 0 && f.phaseSince < f.screen &&
            f.stableSince > 0 && f.stableSince < f.screen &&
            std::abs(f.stableTotalMs - f.totalMs) * scale <= 0.05) {
            const auto target = RefillPhase::Target(f.totalMs, f.callbackToScreenMs,
                f.callbackToDequeueMs, reserve, hz, 0);
            const double queued = f.callbackToDequeueMs * scale - reserve;
            if (target && !target.retry && target.error <= 0 && target.error * scale >= -0.5 &&
                std::abs(queued) < 0.125 && f.callbackToScreenMs - f.callbackToDequeueMs >= f.leadMs)
                return 1;
        }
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

// A later change to Independent Flip can move two refreshes from Windows
// into the source queue. Preserve the startup policy's single live ticket.
// Follow only the observed transition, never a high queue in isolation.
class FlipTransitionRecovery
{
    using Submission = StartupFlipRecovery::Submission;
    using Delay = StartupFlipRecovery::Delay;
    using Output = StartupFlipRecovery::Output;
    Output output{};
    int64_t frequency=0, cutoff=0, lastScreen=0, edge=0;
    uint64_t lastSource=0, expected=0, minimumSource=0, approved=0;
    uint32_t mode=0;
    double hz=0;
    int64_t deadline=0, floor=0, first=0;
    unsigned samples=0, retired=0;
    bool highWindow=false;
    double initialMs=0, initialLead=0, previousMs=0, previousLead=0, referenceMs=0;
    bool drawPressure=false;
    DisplayCountersV1 counts{};

    void ClearVotes() { samples=0; first=0; approved=0; }
    void Close() { deadline=0; ClearVotes(); }

public:
    bool Active() const { return deadline != 0; }
    int64_t Edge() const { return edge; }
    unsigned Retired() const { return retired; }
    bool WaitingForReturn() const { return mode==4 && lastScreen; }
    bool ConfirmedDrawWait(uint64_t source) const {
        return Active() && approved && approved==source && drawPressure;
    }

    // Sample both sides of the change. A batched publication may no longer
    // carry the one-shot flipChange timestamp. Never bridge a reset, a
    // different monitor/output lifetime or an extended observation gap.
    const char* Observe(const Submission& i, const Delay& f, const DisplayCountersV1& c,
                        bool enabled, bool startup)
    {
        approved=0;
        const auto& o=i.output;
        const bool wasActive=Active();
        if (!enabled || !i.eligible || !o.generation || !o.epoch || !o.chain || !o.monitor ||
            !i.source || i.slots!=3 || o.reserve<2 || i.frequency<=0 ||
            !PresentationConfig::MatchedCaptureRate(i.captureHz,i.displayHz)) {
            Close();
            lastScreen=0;
            return wasActive ? "ineligible" : nullptr;
        }
        if (Active() && (startup || i.source!=expected || i.now<=floor || i.now>deadline ||
            !output.Same(o) || frequency!=i.frequency ||
            !PresentationConfig::MatchedSourceRate(hz,i.displayHz))) {
            const bool expired=i.now>deadline;
            Close();
            lastScreen=0;
            return expired ? "expired" : "interrupted";
        }
        expected=i.source+1;
        // A failed try-lock provides no evidence and cannot approve a trim.
        if (!c.fresh) return nullptr;
        if (c.error || c.cutoff<=0 || f.swapEnd<c.cutoff || f.screen<=f.swapEnd ||
            !f.source || f.source>i.source || !f.Recent(i.now,i.frequency*3/4) ||
            !f.MatchesOutput(o.generation,o.epoch,o.revision,o.viewport,o.chain)) {
            Close();
            lastScreen=0;
            return wasActive ? "unmatched" : nullptr;
        }
        const bool same=lastScreen && output.Same(o) && cutoff==c.cutoff && frequency==i.frequency &&
            PresentationConfig::MatchedSourceRate(hz,i.displayHz);
        const bool duplicate=same && f.screen==lastScreen && f.source==lastSource;
        const bool continuous=same && f.screen>lastScreen && f.source>lastSource &&
            f.screen-lastScreen<=i.frequency*3/4;
        const bool changed=continuous && mode==4 && f.mode==3;
        const int64_t transition=(std::max)(f.flipChange,f.independentReturn);
        const bool marked=transition>edge && transition>=c.cutoff && transition<=f.screen &&
            i.now-transition<=i.frequency;
        const bool interrupted=Active() && ((!continuous && !duplicate) || f.mode!=3 ||
            !DisplayEventsUnchanged(counts,c) || c.displayed<counts.displayed || c.intervals<counts.intervals);
        output=o; frequency=i.frequency; hz=i.displayHz; cutoff=c.cutoff;
        lastScreen=f.screen; lastSource=f.source; mode=f.mode; counts=c;
        if (marked || (changed && f.screen>edge)) {
            edge=marked ? transition : f.screen;
            referenceMs=f.independentReturn==edge ? f.priorIndependentMs : 0;
            Close();
            retired=0;
            if (mode==3 && !startup) {
                deadline=i.now+5*frequency;
                floor=i.now;
                minimumSource=i.source+1;
            }
            return marked ? "observed" : "mode_pair";
        }
        if (interrupted) { Close(); return "discontinuity"; }
        if (!Active() || f.source<minimumSource || f.swapEnd<floor) return nullptr;

        // Confirm the source-side delay independently of queue depth. The
        // callback age can straddle reserve+1 at the capture boundary.
        const double scale=hz/1000.0;
        const double lead=f.leadMs*scale;
        const double age=f.totalMs*scale-o.reserve;
        const double callback=i.callbackAgeMs*scale-o.reserve;
        // On film the driver can block inside the draw instead of at
        // the waitable slot. Compare the same output before and after
        // composition. A short GPU transfer alone cannot prove this wait.
        const double delta=(f.totalMs-referenceMs)*scale;
        const bool stepped=referenceMs>0 && delta>=0.65 && delta<=2.35;
        const bool normal=StartupFlipRecovery::DelayBand(f,hz,o.reserve)==1 && !stepped;
        // TrackReserve's callback fields only exist inside the normal
        // startup band. Use this source's confirmed wait plus the current
        // submission's callback age even when the excess exceeds that band.
        drawPressure=stepped && f.displayWaitMs*scale>=0.25 && f.displayWaitMs*scale<=1.0;
        // At 24 Hz the Epson can have only 2.32 periods of presentation
        // lead. An extra queued source then fits below the in-flight delay
        // threshold. Require both a real surplus and a full callback period.
        const bool queuedExtra=i.depth>o.reserve && callback>=1.0;
        // A return can add a period on each side of Present. With an
        // elevated presentation lead, only retire an independently proven
        // FIFO surplus. Never pay for the Windows delay with another skip.
        const bool splitDelay=lead>3.25 && lead<=4.25 && queuedExtra && age-lead>=1.15;
        const bool excess=lead>=2.25 && (lead<=3.25 || splitDelay) &&
            (age>=4.05 || queuedExtra || stepped) && age<=6.0 &&
            age-lead>=(stepped ? 0.95 : 1.15) && age-lead<=3.05 && callback>=0.75 && callback<3 &&
            (!referenceMs || stepped) &&
            i.depth>=o.reserve && i.depth<=o.reserve+2 && !normal;
        // Film may still spend a refresh in the draw. A matched callback
        // to dequeue measurement isolates the queue from that cost.
        const bool onTime=f.callbackToDequeueMs>0 && std::abs(f.callbackToDequeueMs*scale-o.reserve)<0.125;
        const bool restored=retired && i.depth==o.reserve && callback>=-0.25 &&
            (callback<0.75 || (onTime && callback<1.125)) &&
            lead>=2.25 && lead<=4.25 && age-lead>=0 && age-lead<=1.25;
        const bool high=excess && !restored;
        if (!high && !normal && !restored) { ClearVotes(); return nullptr; }
        if (samples && (highWindow!=high || std::abs(initialMs-f.totalMs)*scale>0.25 ||
            std::abs(initialLead-f.leadMs)*scale>0.35)) ClearVotes();
        if (!samples) {
            if (duplicate) return nullptr;
            first=f.screen; initialMs=f.totalMs; initialLead=f.leadMs; highWindow=high;
        }
        // The next capture can arrive between observer publications. It
        // can supply a safe queue head, never an extra display vote.
        if (!duplicate) ++samples;
        if (samples<4 || f.screen-first<frequency/2) return nullptr;
        if (retired) {
            // Only a one-period source-side improvement can justify a
            // second step. A change in compositor latency cannot.
            const double improvement=(previousMs-initialMs)*scale;
            if (improvement<0.55 || improvement>1.45 || std::abs(previousLead-initialLead)*scale>0.35) {
                Close();
                return "unverified";
            }
        }
        if (normal) { Close(); return retired ? "normal_after_repair" : "normal"; }
        if (restored) { Close(); return "reserve_restored_extra_delay"; }
        if (retired==2) { Close(); return "still_high"; }
        approved=i.source;
        return nullptr;
    }

    bool CanRetire(const Output& o, uint64_t source, size_t depth, size_t queued,
                   double oldestMs, double displayHz, bool reliable) const
    {
        // Only spend a source which has actually arrived. A raw depth of
        // reserve+1 on its own is normal between capture and dequeue.
        return reliable && Active() && approved && source==approved && output.Same(o) &&
            PresentationConfig::MatchedSourceRate(hz,displayHz) &&
            depth>=o.reserve && queued>=depth && queued>o.reserve &&
            oldestMs*displayHz>=o.reserve*1000.0 && oldestMs*displayHz<(o.reserve+2.0)*1000.0;
    }

    void Repaired(uint64_t submitted, int64_t now)
    {
        if (!Active() || !approved || approved!=submitted) return;
        previousMs=initialMs;
        previousLead=initialLead;
        ++retired;
        minimumSource=expected=submitted+2; // skip exactly the retired head
        floor=now;
        ClearVotes();
    }
};
