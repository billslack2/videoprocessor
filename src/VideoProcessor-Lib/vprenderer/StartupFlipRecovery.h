#pragma once
#include "PassiveDisplayStatistics.h"
#include <PresentationConfig.h>
#include <cmath>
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
    };
    enum class Result { Waiting, Normal, Recreate, Verified, StillHigh, Inconclusive };
    bool Pending() const { return pending; }
    bool Active(int64_t ticket) const { return ticket > 0 && (ticket > start || (ticket == start && open)); }
    bool Verifying() const { return open && attempted; }
    double Lead() const { return lead; }
    double Total() const { return total; }
    int64_t Ticket() const { return start; }
    const Submission& Last() const { return last; }
    bool SameRate(double captureHz, double displayHz) const {
        return PresentationConfig::MatchedCaptureRate(captureHz, displayHz) &&
            PresentationConfig::MatchedSourceRate(referenceHz, displayHz);
    }

    Result Observe(int64_t ticket, const Submission& i, const Delay& f, const DisplayCountersV1& c)
    {
        if (!Active(ticket) || pending) return Result::Waiting;
        if (start != ticket) {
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
        // Only the measured, matched progressive async path. Keep observing
        // while a real source surplus is resolved by the existing queue policy.
        if (!i.eligible || !o.generation || !o.epoch || !o.monitor || !o.chain || !i.source ||
            i.slots != 3 || o.reserve < 2 || i.depth != o.reserve ||
            !PresentationConfig::MatchedCaptureRate(i.captureHz, i.displayHz)) {
            ClearWindow();
            return Result::Waiting;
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
        const int band = Band(f);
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
            if (band == 2) return Finish(Result::StillHigh);
            const auto improved = [&](double delta) {
                const double frames = delta * i.displayHz / 1000.0;
                return frames >= 0.55 && frames <= 1.45;
            };
            return Finish(improved(oldLead-lead) && improved(oldTotal-total)
                ? Result::Verified : Result::Inconclusive);
        }
        if (band == 1) return Finish(Result::Normal);
        pending = true;
        return Result::Recreate;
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
    void Recreated(bool ok, const Output& replacement, int64_t now)
    {
        if (!attempted || !ok || replacement.epoch == last.output.epoch ||
            replacement.monitor != last.output.monitor || replacement.generation != last.output.generation ||
            replacement.reserve != last.output.reserve || replacement.viewport != last.output.viewport) {
            Finish(Result::Inconclusive);
            return;
        }
        last.output = replacement;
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
        return c.gaps == counts.gaps && c.discarded == counts.discarded &&
            c.held == counts.held && c.repeated == counts.repeated &&
            c.displayed >= counts.displayed && c.intervals >= counts.intervals;
    }
    bool Matches(const Delay& f, const DisplayCountersV1& c, int64_t now) const {
        const auto& o = last.output;
        // PresentMon v2.1 Hardware_Independent_Flip. Composed modes can
        // legitimately carry extra latency with the very same slot depth.
        return c.fresh && !c.error && c.intervals && c.cutoff == start && f.mode == 3 &&
            f.generation == o.generation && f.epoch == o.epoch && f.revision == o.revision &&
            f.viewport == o.viewport && f.chain == o.chain && f.source && f.source <= last.source &&
            f.swapEnd >= stableSince && f.screen > f.swapEnd && f.screen <= now &&
            now - f.screen <= 3 * last.frequency / 4;
    }
    int Band(const Delay& f) const {
        const double scale = last.displayHz / 1000.0;
        const double windows = f.leadMs * scale;
        const double submitted = (f.totalMs - f.leadMs) * scale - last.output.reserve;
        const double age = f.totalMs * scale - last.output.reserve;
        // The source age must independently corroborate about one extra
        // refresh on the presentation side. Reject ordinary phase drift.
        if (!(submitted >= 0.1 && submitted <= 1.05)) return 0;
        if (windows >= 3.55 && windows <= 4.15 && age >= 4.0 && age <= 5.0) return 2;
        if (windows >= 2.25 && windows <= 3.25 && age <= 3.95) return 1;
        return 0;
    }
    Submission last{};
    DisplayCountersV1 counts{};
    int64_t start=0, floor=0, stableSince=0, first=0, screen=0;
    uint64_t source=0, samples=0;
    double referenceHz=0;
    double lead=0, total=0, oldLead=0, oldTotal=0;
    int classification=0;
    bool open=false, pending=false, attempted=false;
};
