#pragma once
#include <PlaybackCounters.h>
#include <PresentationRates.h>
#include "PassiveDisplayProtocol.h"
#include "RefillPhase.h"
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <type_traits>

namespace PassiveDisplayStatistics
{
// Copy the previous render iteration's existing clock pair. Only the observer
// converts clock domains. A new generation must supply its own sample.
struct ClockPair
{
    uint64_t generation = 0;
    int64_t hardware = 0, ticksPerSecond = 0, before = 0, after = 0;
};
struct DisplayDelay
{
    uint64_t generation = 0, source = 0, epoch = 0, revision = 0, viewport = 0;
    uintptr_t chain = 0;
    int64_t swapEnd = 0, screen = 0;
    double leadMs = 0, totalMs = 0;
    uint32_t mode = 0;

    // Latest directly observed flip-mode transition on this output.
    // A worker publication can combine many display events.
    int64_t flipChange = 0;

    // Consecutive, individually matched sources on one direct output.
    int64_t offTargetSince = 0;
    int64_t phaseSince = 0; // consecutive single-refresh independent flips on one output
    int64_t stableSince = 0;
    double stableTotalMs = 0;
    bool needsReprime = false;
    size_t reserve = 0;
    // Same displayed source, in QPC time. Zero means no qualified evidence.
    double callbackToScreenMs = 0, callbackToDequeueMs = 0;
    // Internal observer evidence. A confirmed wait belongs to this draw.
    int64_t independentReturn = 0;
    double priorIndependentMs = 0, displayWaitMs = 0;

    // Same-chain one-refresh hold, invalidated by a missing or changed source.
    int64_t heldAt = 0;
    double preHoldMs = 0;

    // Startup-only proof. Never promote an overfull observation to a
    // settled reserve or make it available for ordinary scene learning.
    int64_t surplusSince = 0;
    size_t surplusReserve = 0;
    double surplusCallbackMs = 0, surplusDequeueMs = 0;

    // Scene-only evidence. Never label a short queue as settled.
    int64_t earlySince = 0;
    size_t earlyReserve = 0;
    ScanoutProgress progress{};
    bool uncertainPhase=false; // first timestamp of a confirmed two-refresh span

    // A sample belongs to exactly one output lifetime. Callers additionally
    // decide which modes, source range and age are appropriate for their use.
    bool MatchesOutput(uint64_t sourceGeneration, uint64_t outputEpoch,
        uint64_t outputRevision, uint64_t viewportSerial, uintptr_t swapchain) const
    {
        return generation == sourceGeneration && epoch == outputEpoch &&
            revision == outputRevision && viewport == viewportSerial && chain == swapchain;
    }

    bool Recent(int64_t now, int64_t maxAge) const
    {
        return screen > 0 && screen <= now && now - screen <= maxAge;
    }
};

// Numeric metadata travels with the existing intent until ETW matches it.
// No device queries or incident formatting on the presentation thread.
struct SubmissionTiming {
    uint64_t plannedDrop=0;
    double referenceMs=0;
    int64_t ready=0;
    float preparation=-1, render=-1, credit=-1, oldest=-1;
    uint32_t depth=0, slots=0, presentId=0;
    int adjustment=0;
    uint32_t state=0, confirmations=0;
};

struct OutputIntent
{
    uintptr_t swapchain;
    uint32_t threadId;
    uint64_t generation, outputEpoch, viewport;
    int64_t start, end;
    double hz;
    bool repeat, perRefresh;
    int64_t dxgiPrevious;
    uint32_t dxgiRefreshes;
    uint64_t source = 0, revision = 0;
    int64_t capture = -1;
    ClockPair clock{};
    bool plannedRepeat = false;
    size_t settledReserve = 0; // zero for ineligible submissions
    double slotWorkMs = -1; // qualified work through swap return, less intentional waits
    double drawWorkMs = -1, renderBudgetHz = 0; // active work before submission, for composed copies
    int64_t drawBegin = 0, drawEnd = 0;
    int64_t callback = 0, dequeue = 0;
    uint32_t screenSourceId = UINT32_MAX;
    bool requireSource = false; // shared or unresolved display path
    size_t startupReserve = 0; // only full or overfull, matched, source-driven film
    bool trackSources = false; // one progressive source per refresh only
    SubmissionTiming timing{};
    // The selected movie picture can lag this input and change mid-batch.
    // Only the renderer knows which draws came from the same input.
    uint64_t motionInput = 0;
    double motionSourceHz = 0;
    bool firstMotionDraw = false;
    double cadenceHz = 0; // input rate for source-paced, non-temporal output
};

struct ClockRejection
{
    uint64_t count = 0, generation = 0, source = 0;
    uint32_t expected = UINT32_MAX, received = UINT32_MAX;
    const char* reason = "";
    double intervalMs = 0, hz = 0, followingMs = -1;
};

inline DisplayDelay MeasureDelay(const OutputIntent& i, int64_t screen, int64_t hz, uint32_t mode)
{
    const auto& c = i.clock;
    if (!i.generation || !i.source || !mode || !i.swapchain || c.generation != i.generation ||
        hz <= 0 || c.ticksPerSecond <= 0 || i.capture < 0 || c.hardware <= 0 ||
        c.before <= 0 || c.after < c.before || c.after - c.before > hz / 500 ||
        i.start < c.after || i.start - c.after > hz / 4 || i.end < i.start || screen < i.start ||
        screen - i.start > hz) return {};
    const int64_t midpoint = c.before + (c.after - c.before) / 2;
    const double toSubmit = (c.hardware - i.capture) * 1000.0 / c.ticksPerSecond +
        (i.start - midpoint) * 1000.0 / hz;
    if (!(toSubmit >= 0 && toSubmit <= 2000)) return {};
    // A blocking Present can finish AFTER display. Keep the actual screen time.
    return {i.generation, i.source, i.outputEpoch, i.revision, i.viewport, i.swapchain,
        i.end, screen, screen > i.end ? (screen - i.end) * 1000.0 / hz : 0.0,
        toSubmit + (screen - i.start) * 1000.0 / hz, mode};
}

// The render thread can miss the exact change during a stall. Keep the
// worker's most recent same-output return independent of one missing clock
// pair. It can open a measurement window, never authorize a retirement.
struct FlipHistory {
    DisplayDelay last{};
    double reference=0, hz=0;
    int64_t referenceAt=0, returned=0, directSince=0;
    size_t directReserve=0;
    double directMs=0;
    void Record(DisplayDelay& f, double rate, int64_t ticks, size_t reserve) {
        if (!f.screen || !f.source || ticks<=0) return;
        if (!last.screen || f.screen<=last.screen || f.screen-last.screen>ticks ||
            f.source<=last.source || !PresentationConfig::MatchedSourceRate(hz,rate) ||
            !last.MatchesOutput(f.generation,f.epoch,f.revision,f.viewport,f.chain)) {
            *this={};
        }
        if (f.mode==3) {
            if (last.mode==4) returned=f.screen;
            if (returned && f.screen-returned<=ticks) {
                f.independentReturn=returned;
                if (referenceAt && returned>=referenceAt && returned-referenceAt<=10*ticks)
                    f.priorIndependentMs=reference;
            }
            // A short but steady presentation lead (e.g. 90 ms at 24 Hz)
            // is a valid before/after reference even when the absolute
            // startup delay classification is inconclusive. Keep the two
            // policies independent and require consecutive at-target sources.
            const double lead=f.leadMs*rate/1000.0;
            const double age=f.totalMs*rate/1000.0-reserve;
            if (!reserve || lead<1.5 || lead>3.4 || age<1.75 || age>4.25) {
                directSince=0;
            } else {
                if (!directSince || reserve!=directReserve || f.source!=last.source+1 ||
                    std::abs(directMs-f.totalMs)*rate>250 ||
                    std::abs((f.screen-last.screen)*rate/ticks-1.0)>0.30) {
                    directSince=f.screen;
                    directReserve=reserve;
                    directMs=f.totalMs;
                }
                if (f.screen-directSince>=ticks/2 && (!returned || f.screen-returned>ticks)) {
                    referenceAt=f.screen;
                    reference=f.totalMs;
                }
            }
        } else {
            directSince=0;
            returned=0;
            if (f.mode!=4) referenceAt=0;
        }
        last=f;
        hz=rate;
    }
};

inline bool ComposedCopy(uint32_t mode)
{
    return mode == 5 || mode == 6; // PresentMon Composed_Copy_GPU_GDI / CPU_GDI
}

// Worker-only. One sample per matched presentation. Only flip margins
// use the previous display event as the expected refresh anchor.
class HeadroomWindow
{
    struct Point {
        int64_t at;
        double submit, period, flip, sync, packetLag;
        double sourceMs = 0, sourcePeriod = 0;
    };
    // One open batch, owned by the observer. A boundary clears partial input.
    struct Batch {
        uint64_t input = 0;
        size_t index = 0;
        double period = 0, work = 0, tail = 0;
    } batch;
    double motionHz = 0;
    int64_t modeStart = 0;
    std::array<Point, 5120> points{}; // 10 s at the maximum supported 500 Hz
    size_t first = 0, count = 0;
    int64_t ticksPerSecond = 0;
    bool drawOnlyPath = false;
    int64_t recent[5]{};
    double lastWait = 0;

public:
    void Clear() {
        first = count = 0;
        motionHz = 0;
        modeStart = 0;
        batch = {};
        for (auto& t : recent) t=0;
        lastWait=0;
    }
    double LastDisplayWaitMs() const { return lastWait; }
    // A wait packet alone might be a transfer, not a display dependency.
    // Require the current render call, the same uninterrupted direct output,
    // and a release at one of that output's actual recent screen events.
    static double ConfirmedWait(const OutputIntent& i, const PassiveDisplayProtocol::Message& e,
                                int64_t screen, int64_t frequency) {
        if (e.mode != 3 || i.repeat || !i.perRefresh || i.drawBegin <= 0 ||
            i.drawEnd <= i.drawBegin || i.drawEnd > i.start || !screen || frequency <= 0 ||
            !e.waitBegin || e.waitEnd <= e.waitBegin || e.waitEnd > uint64_t(i.drawEnd) ||
            e.waitBegin < uint64_t(i.drawBegin) || !(i.hz >= 10 && i.hz <= 240)) return 0;
        const double delta=std::abs(double(int64_t(e.waitEnd)-screen)) * 1000.0 / frequency;
        const double ms=double(e.waitEnd-e.waitBegin) * 1000.0 / frequency;
        return delta <= 0.20 && ms >= 0.50 && ms <= 1000.0/i.hz &&
               ms < i.slotWorkMs && ms < i.drawWorkMs ? ms : 0;
    }

    void Record(const OutputIntent& i, const PassiveDisplayProtocol::Message& e,
        int64_t priorScreen, int64_t frequency, bool filmWork = false)
    {
        const auto at = static_cast<int64_t>(e.screen);
        const auto packet = static_cast<int64_t>(e.packetEnd);
        // Source-paced film has one draw per movie frame. A display slot
        // can be ready long before the next capture, so never charge its
        // idle time or treat that slot as a one-refresh deadline.
        const bool drawOnly = ComposedCopy(e.mode) || filmWork;
        const double hz = drawOnly ? i.renderBudgetHz : i.hz;
        const double work = drawOnly ? i.drawWorkMs : i.slotWorkMs;
        if (frequency <= 0 || priorScreen <= 0 || at <= priorScreen ||
            !(hz >= 10 && hz <= 500) || !(work >= 0) || !std::isfinite(work) ||
            !e.packetEnd || packet < static_cast<int64_t>(e.start) ||
            packet > at || at - packet > frequency) {
            Clear();
            return;
        }
        const double period = 1000.0 / hz;
        // Extend active draw work through packet completion. Refresh-paced
        // flip work already includes Present, so only add its uncovered tail.
        const auto covered = drawOnly ? i.start : i.end;
        const double tail = packet > covered ? (packet - covered) * 1000.0 / frequency : 0;
        if (frequency != ticksPerSecond || drawOnly != drawOnlyPath) Clear();
        for (size_t j=4; j; --j) recent[j]=recent[j-1];
        recent[0]=priorScreen;
        lastWait=0;
        for (auto t : recent) {
            lastWait=ConfirmedWait(i,e,t,frequency);
            if (lastWait > 0) break;
        }
        // Packet completion may overlap the following draw. Preserve that
        // latency for diagnostics without charging it to submission cost.
        const double submit = work - lastWait;
        if (frequency != ticksPerSecond || drawOnly != drawOnlyPath) {
            ticksPerSecond = frequency;
            drawOnlyPath = drawOnly;
        }
        const double flip = drawOnly ? 0 : period + (priorScreen - packet) * 1000.0 / frequency;
        while (count && (count == points.size() ||
                (at - points[first].at) / frequency >= 10)) {
            first = (first + 1) % points.size();
            --count;
        }
        const double inputHz = i.motionInput && i.motionSourceHz >= 1 && i.motionSourceHz <= 500
            ? i.motionSourceHz : 0;
        // Split the five-second display window on activation, bypass or rate
        // change without disturbing the legacy ten-second minima.
        if (!modeStart || (motionHz > 0) != (inputHz > 0) ||
            (inputHz && !PresentationConfig::MatchedSourceRate(motionHz, inputHz))) {
            modeStart = at;
            motionHz = inputHz;
            batch = {};
        }

        const size_t index = (first + count) % points.size();
        if (inputHz && !i.repeat) {
            if (i.firstMotionDraw) {
                // The next input closes a two- or three-draw batch (or any
                // other ratio). Charge submission work once per draw. Earlier
                // packet tails can overlap later draws; count only the last.
                if (batch.input && i.motionInput > batch.input) {
                    auto& start = points[batch.index];
                    start.sourceMs = batch.work + batch.tail;
                    start.sourcePeriod = batch.period;
                }
                batch = {i.motionInput, index, 1000.0 / inputHz};
            }
            if (batch.input == i.motionInput) {
                batch.work += submit;
                batch.tail = tail;
            } else batch = {}; // joined mid-picture or missed the first draw
        } else batch = {};
        points[index] = {at, submit, period, flip, lastWait, tail};
        ++count;
    }

    // Snapshot only on observer publication, never on the render thread.
    PresentationHeadroomV5 Snapshot() const
    {
        PresentationHeadroomV5 result{};
        result.smoothMotion = motionHz > 0;
        if (!count) return result;
        const auto newest = points[(first + count - 1) % points.size()].at;
        const auto add = [](PresentationHeadroomV2::Frame& average,
                             PresentationHeadroomV2::Frame& peak, double used, double period, uint32_t samples) {
            const double percent = 100.0 * used / period;
            if (!samples || used > peak.usedMs)
                peak = {used, percent, period - used};
            average.usedMs += used;
            average.usedPercent += percent;
            average.remainingMs += period - used;
        };
        for (size_t n = 0; n < count; ++n) {
            const auto& p = points[(first+n) % points.size()];
            const double throughPacket = p.submit + p.packetLag;
            const double remaining = p.period - throughPacket;
            // The legacy minima require real flip evidence.
            if (!drawOnlyPath) {
                if (!n || remaining < result.workMs) result.workMs = remaining;
                if (!n || p.flip < result.flipMs) result.flipMs = p.flip;
                ++result.samples;
            }
            if (p.at < modeStart || (newest - p.at) / ticksPerSecond >= 5) continue;
            if (result.smoothMotion && p.sourcePeriod > 0) {
                add(result.sourceAverage, result.sourcePeak, p.sourceMs, p.sourcePeriod, result.sourceSamples);
                ++result.sourceSamples;
            }

            // Keep cost, utilization and signed margin paired. Never combine
            // maxima from different submissions or add time queued for display.
            add(result.average, result.peak, throughPacket, p.period, result.frameSamples);
            if (!result.frameSamples || remaining < result.worstRemainingMs)
                result.worstRemainingMs = remaining;
            add(result.submitAverage, result.submitPeak, p.submit, p.period, result.frameSamples);
            result.displayWaitAverageMs += p.sync;
            result.packetLagAverageMs += p.packetLag;
            ++result.frameSamples;
        }
        for (auto* average : {&result.average, &result.submitAverage}) {
            average->usedMs /= result.frameSamples;
            average->usedPercent /= result.frameSamples;
            average->remainingMs /= result.frameSamples;
        }
        if (result.sourceSamples) {
            result.sourceAverage.usedMs /= result.sourceSamples;
            result.sourceAverage.usedPercent /= result.sourceSamples;
            result.sourceAverage.remainingMs /= result.sourceSamples;
        }
        result.displayWaitAverageMs /= result.frameSamples;
        result.packetLagAverageMs /= result.frameSamples;
        result.hasSubmission = true;
        result.hasWorstRemaining = true;
        return result;
    }
};

// Non-owning observer-thread tap. A gap never implies an omitted source.
struct MatchListener {
    virtual void Matched(const OutputIntent&, const PassiveDisplayProtocol::Message&,
        int64_t frequency, const DisplayCountersV2&, uint32_t cycles,
        uint64_t pairedSource, const DisplayDelay&) noexcept = 0;
protected:
    ~MatchListener() = default;
};

// One render producer and one observer worker. A full queue loses evidence,
// never video. The UI publishes only a reset boundary, never a ring index.
class Meter
{
    using Event = PassiveDisplayProtocol::Message;
    static constexpr uint32_t Capacity = 512;
    static_assert(std::is_trivially_copyable<OutputIntent>::value &&
        ATOMIC_INT_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2, "Lock-free x64 counters required");
    std::array<OutputIntent,Capacity> ring{};
    std::atomic<uint32_t> write{0};
    std::atomic<int64_t> lostAt{0};
    char separateProducerAndConsumer[64]{};
    std::atomic<uint32_t> read{0};
    std::atomic<int64_t> reset{0};

    struct Slot { OutputIntent intent{}; Event event{}; };
    std::array<Slot,Capacity> pending{};
    uint32_t head = 0, size = 0;
    // Present can complete on Windows before the render producer returns.
    std::array<Event,Capacity> early{};
    uint32_t earlySize = 0;
    OutputIntent previous{};
    uint32_t mode = 0;
    int64_t screen = 0, latestMatched = 0, flipChange = 0;
    DisplayCountersV2 totals{};
    DisplayCadenceV1 cadence{};
    bool cadenceAnchor = false;
    DisplayDelay delay{};
    ScanoutProgress progress{};
    FlipHistory flipHistory;
    HeadroomWindow headroom;

    static bool Matches(const OutputIntent& i, const Event& e)
    {
        return e.address == i.swapchain && e.threadId == i.threadId &&
            i.start <= static_cast<int64_t>(e.start) && static_cast<int64_t>(e.start) <= i.end;
    }

    MatchListener* listener=nullptr;
    ClockRejection rejected{};
    struct Recovery {
        uint64_t count=0, generation=0, source=0;
        double firstMs=0, secondMs=0;
    } recovered{};
    bool checking=false, justRecovered=false;
    int64_t candidate = 0;
    unsigned cleanIntervals = 0;
    void Boundary() {
        cadenceAnchor = false;
        cadence.ClearCurrent();
        checking=justRecovered=false;
        screen = flipChange = candidate = 0;
        cleanIntervals = 0;
        delay = {};
        headroom.Clear();
    }
    void Gap() { ++totals.gaps; Boundary(); }

    // Submit sequence and swapchain establish which frame this was, not
    // which display supplied its timestamp. Do this before publishing any
    // timing, including transient flip history and recovery evidence.
    bool AcceptClock(const OutputIntent& i, const Event& e, int64_t frequency, bool sameDisplay, bool confirmed)
    {
        const auto at = static_cast<int64_t>(e.screen);
        const auto reject = [&](const char* why, double interval = 0.0) {
            rejected = {rejected.count + 1, i.generation, i.source, i.screenSourceId,
                e.screenSourceId, why, interval, i.hz};
            // Keep the adjacent observation for diagnosis even if it
            // failed the identity or timing checks. Never extrapolate it.
            if (size>1 && frequency>0) {
                const auto& following=pending[(head+1)%Capacity].event;
                if (following.start && following.disposition==1 && following.screen>e.screen)
                    rejected.followingMs=(following.screen-e.screen)*1000./frequency;
            }
            Gap();
            flipHistory = {};
            return false;
        };
        if (i.requireSource && (i.screenSourceId == UINT32_MAX || e.screenSourceId == UINT32_MAX))
            return reject("unverified_source");
        if (i.screenSourceId != UINT32_MAX && e.screenSourceId != UINT32_MAX &&
            i.screenSourceId != e.screenSourceId)
            return reject("foreign_source");

        // Keep deliberate rate conversion and single-output timestamps.
        // They cannot establish a new shared-desktop clock.
        if (!i.requireSource || !i.perRefresh) {
            candidate = 0;
            cleanIntervals = 0;
            return true;
        }
        if (frequency <= 0 || !(i.hz >= 10 && i.hz <= 500)) return reject("invalid_clock");
        if (!sameDisplay || !candidate || !PresentationConfig::MatchedSourceRate(previous.hz, i.hz)) {
            Boundary();
            flipHistory = {};
        } else {
            // 33/50 ms alternating timestamps average to film rate. Check
            // each interval. Allow real integer holds, never round a foreign
            // interval into a held refresh. No wall-clock submission timing.
            const double periods = (at - candidate) * i.hz / frequency;
            const double nearest = std::round(periods);
            if (nearest < 1 || at - candidate > frequency / 4 ||
                (!confirmed && std::abs(periods - nearest) > 0.04))
                return reject("off_cadence", (at - candidate) * 1000.0 / frequency);
            if (cleanIntervals < 3) ++cleanIntervals;
        }
        candidate = at;
        if (cleanIntervals == 3) return true;
        // Reacquire on the observer only. Do not delay HDMI or reuse a
        // previous delay when observations are missing.
        previous = i;
        return false;
    }

    // Classify a fresh fullscreen queue without scheduling any frame.
    // Require agreement between presentation lead and source age before
    // advancing an already scheduled startup reset.
    static void TrackReserve(DisplayDelay& next, const DisplayDelay& prior,
        const OutputIntent& i, int64_t frequency)
    {
        if (!i.settledReserve || !i.perRefresh || i.repeat || next.mode != 3 ||
            !next.screen || !(i.hz >= 10 && i.hz <= 240) || frequency <= 0) return;
        const double period = 1000.0 / i.hz;
        // Accept the normal range of capture phases with three DXGI slots.
        // Both the presentation lead and the end-to-end age must be ordinary.
        const double age = next.totalMs / period - i.settledReserve;
        const double lead = next.leadMs / period;
        // Hardware capture timestamps precede delivery to VP. Normal
        // callback phase can straddle the four-period boundary.
        const bool normal = lead >= 2.25 && lead <= 3.40 && age >= 2.5 && age <= 4.25;
        const bool excess = lead >= 3.45 && lead <= 5 && age >= 3.65 && age <= 5.5;
        const bool shortQueue = lead >= 1.50 && lead <= 2.15 && age >= 1.75 && age <= 2.45;
        // During a matched film-rate switch the warm-up draw can hide a
        // queued refresh: 3.28 periods after Present, but 3.58 from dequeue.
        // Check the same source in QPC time. Require the configured FIFO
        // reserve, more than three full periods *after* Present and at least
        // a third of a period of margin to prime one refresh earlier.
        const bool timed = i.callback > 0 && i.callback < i.dequeue &&
            i.dequeue <= i.start && i.start <= next.screen;
        const bool film = PresentationConfig::MatchedSourceRate(24000.0/1001, i.hz) ||
            PresentationConfig::MatchedSourceRate(24.0, i.hz);
        const bool onTime = timed && film &&
            std::abs((i.dequeue - i.callback) * i.hz / frequency - i.settledReserve) < 0.125;
        const double fromDequeue = onTime ? (next.screen - i.dequeue) * i.hz / frequency : 0;
        const bool lateFlip = lead > 3.0 && lead <= 3.45 &&
            age >= 3.5 && age <= 4.25 && fromDequeue >= 3.0 + 1.0 / 3;
        // The same warm-up draw can also shorten the measured lead below
        // 2.25 while a full reserve and two display periods are intact.
        // Do not let the scheduled reset add a frame to a healthy start.
        // Measure both intervals in QPC. The hardware timestamp includes
        // delivery time and cannot distinguish a short queue from a full
        // one near the old 2.5-period boundary. Require two whole periods
        // from dequeue and reject an inconsistent capture-clock pair.
        const double delivery = onTime ? next.totalMs / period -
            (next.screen - i.callback) * i.hz / frequency : -1.0;
        const bool filmReady = lead >= 1.5 && fromDequeue >= 2.0 && fromDequeue <= 3.0 &&
            delivery >= 0 && delivery <= 0.25;
        // At 60 Hz a perfectly aligned queue can have < 2.15 refreshes
        // left at Present. Qualify the actual source instead of treating
        // draw time as a lost slot. Leave unsupported and unpaired samples
        // on the legacy bands, including their discontinuity protections.
        const bool matched = timed && RefillPhase::Supported(i.hz);
        const double callbackAge = matched ? (next.screen-i.callback)*i.hz/frequency : 0;
        const double transfer = next.totalMs/period-callbackAge;
        const double queued = matched ? (i.dequeue-i.callback)*i.hz/frequency-i.settledReserve : 0;
        // After a live output change, a full capture FIFO can arrive one
        // scanout too early. Require all three timestamps on this source
        // and prove exactly one later refresh lands in the normal band.
        if (matched && !film && next.phaseSince && !next.heldAt &&
            transfer>=0 && transfer<=0.35 && std::abs(queued)<0.125 &&
            age>=1.5 && age<=2.25 && lead>=1.25 && lead<=1.95 &&
            callbackAge-i.settledReserve>=1.25 &&
            RefillPhase::Outside(callbackAge*period,(queued+i.settledReserve)*period,i.settledReserve,i.hz) &&
            !RefillPhase::Outside((callbackAge+1)*period,(queued+i.settledReserve)*period,i.settledReserve,i.hz)) {
            next.earlyReserve=i.settledReserve;
            next.earlySince=prior.earlySince && prior.earlyReserve==next.earlyReserve &&
                next.phaseSince==prior.phaseSince && std::abs(next.totalMs-prior.totalMs)<0.05*period
                ? prior.earlySince : next.screen;
        }
        // A late slot changes both the draw and the apparent Present lead.
        // Do not lose the paired evidence in gaps between the legacy bands.
        const bool lateSlot = matched && callbackAge-i.settledReserve>3.0 &&
            RefillPhase::Outside(callbackAge*period,(queued+i.settledReserve)*period,
                i.settledReserve,i.hz);
        const bool paired = matched && transfer>=0 && transfer<=(film ? 0.25 : 0.35) &&
            ((!film && std::abs(queued)<0.125) || lateSlot) &&
            callbackAge-i.settledReserve>=1.75 && callbackAge-i.settledReserve<=4.25 &&
            lead>=1.5 && lead<=4.25;
        if (!normal && !filmReady && !paired && !excess && !shortQueue && !lateFlip) return;
        // QueryFullscreenQueue requires a full second of continuous,
        // same-output observations before advancing an existing reset.
        next.needsReprime = (!normal && !filmReady && (!paired || excess)) || lateFlip;
        next.reserve = i.settledReserve;
        // An interruption can put an already classified excess film flip
        // just beyond the 4.25-period paired window. Preserve its actual
        // callback times for scene recovery, without admitting it as normal.
        const bool timedExcess = excess && onTime && delivery>=0 && delivery<=0.25;
        if ((normal || filmReady || paired || lateFlip || timedExcess) && timed) {
            next.callbackToScreenMs = (next.screen - i.callback) * 1000.0 / frequency;
            next.callbackToDequeueMs = (i.dequeue - i.callback) * 1000.0 / frequency;
        }
        const bool same = prior.stableSince && prior.reserve == next.reserve &&
            prior.needsReprime == next.needsReprime &&
            prior.source + 1 == next.source && next.screen > prior.screen &&
            std::abs((next.screen - prior.screen) * i.hz / frequency - 1.0) <= 0.04 &&
            std::abs(prior.stableTotalMs - next.totalMs) <= period * 0.30;
        // This evidence is only used by the fullscreen startup decision.
        // It must not override ordinary scene or playback recovery policy.
        if (RefillPhase::Outside(next.callbackToScreenMs,next.callbackToDequeueMs,
                next.reserve,i.hz))
            next.offTargetSince = same && prior.offTargetSince ? prior.offTargetSince : next.screen;
        next.stableSince = same ? prior.stableSince : next.screen;
        next.stableTotalMs = same ? prior.stableTotalMs : next.totalMs;
    }

    // A source can be displayed a period late without a mode change or
    // FIFO surplus. Keep the exact preceding delay through an observer batch.
    // Never use a gap inferred from submission pacing or two unrelated clocks.
    static void TrackHold(DisplayDelay& next, const DisplayDelay& prior,
        const OutputIntent& i, int64_t frequency)
    {
        // Ordinary one-refresh playback has no hold to classify.
        const double elapsed = (next.screen-prior.screen)*i.hz/frequency;
        if (std::abs(elapsed-(prior.heldAt ? 1.0 : 2.0))>0.04 ||
            next.reserve != prior.reserve || next.callbackToScreenMs <= 0) return;
        const double period = 1000.0 / i.hz;
        const auto full = [&](const DisplayDelay& f) {
            return std::abs(f.callbackToDequeueMs/period-f.reserve)<0.125 &&
                RefillPhase::Target(f.totalMs,f.callbackToScreenMs,f.callbackToDequeueMs,f.reserve,i.hz,0);
        };
        const auto outside = [&](const DisplayDelay& f) {
            return RefillPhase::Outside(f.callbackToScreenMs,f.callbackToDequeueMs,f.reserve,i.hz);
        };
        if (!full(next) || !outside(next) ||
            next.callbackToScreenMs/period-next.reserve<=3.0) return;
        if (!prior.heldAt) {
            // Eight consecutive refreshes, at least four of them with
            // stable delay. Leave room for timestamp jitter at each edge.
            if (!prior.phaseSince || !prior.stableSince ||
                (prior.screen-prior.phaseSince)*i.hz/frequency < 7.5 ||
                (prior.screen-prior.stableSince)*i.hz/frequency < 3.5 ||
                prior.needsReprime || !full(prior) || outside(prior) ||
                std::abs((next.callbackToScreenMs-prior.callbackToScreenMs)/period-1.0)>0.10 ||
                std::abs((next.totalMs-prior.totalMs)/period-1.0)>0.10) return;
            next.heldAt=next.screen;
            next.preHoldMs=prior.totalMs;
        } else if (next.screen-prior.heldAt<=20*frequency &&
            std::abs((next.totalMs-prior.preHoldMs)/period-1.0)<=0.10) {
            next.heldAt=prior.heldAt;
            next.preHoldMs=prior.preHoldMs;
        }
    }

    // An isolated displacement of one ETW timestamp creates two opposite
    // errors. Validate both adjacent events in source order before accepting
    // either. Never infer a missing event or retime a measured screen tick.
    static bool DirectStep(const OutputIntent& prior, const Slot& slot) {
        const auto& i=slot.intent;
        const auto& e=slot.event;
        return e.start && !e.flags && e.mode==3 && e.disposition==1 && e.screen>=e.start &&
            prior.source && i.source && i.source==prior.source+1 && i.start>prior.end &&
            prior.trackSources && i.trackSources && prior.perRefresh && i.perRefresh &&
            !prior.repeat && !i.repeat && !i.plannedRepeat && !i.timing.plannedDrop &&
            i.swapchain==prior.swapchain && i.threadId==prior.threadId &&
            i.generation==prior.generation && i.outputEpoch==prior.outputEpoch &&
            i.viewport==prior.viewport && i.revision==prior.revision &&
            prior.requireSource && i.requireSource && i.screenSourceId!=UINT32_MAX &&
            i.screenSourceId==prior.screenSourceId && i.screenSourceId==e.screenSourceId &&
            i.hz>=10 && i.hz<=500 && std::abs(i.hz-prior.hz)<=i.hz*0.0005;
    }
    bool Suspect(const Slot& a, int64_t frequency) const {
        if (frequency<=0 || justRecovered || mode!=3 || cleanIntervals!=3 ||
            !screen || candidate!=screen || delay.screen!=screen || !progress.paired ||
            !DirectStep(previous,a)) return false;
        const auto at=static_cast<int64_t>(a.event.screen);
        if (at<=screen) return false;
        const double error=std::abs((at-screen)*a.intent.hz/frequency-1.);
        return error>0.04 && error<=0.09;
    }
    bool Compensates(const Slot& a, const Slot& b, int64_t frequency) const {
        if (!DirectStep(a.intent,b)) return false;
        const auto mid=static_cast<int64_t>(a.event.screen), end=static_cast<int64_t>(b.event.screen);
        if (end<=mid) return false;
        const auto scale=a.intent.hz/frequency;
        const double first=(mid-screen)*scale-1., second=(end-mid)*scale-1.;
        return first*second<0 && std::abs(second)<=0.09 && std::abs(first+second)<=0.02;
    }

    // The compositor can also supply the final screen timestamp of a copy.
    // Require the same identified output at both ends. Submission times and
    // queue delays cannot distinguish a long scanout from a late callback.
    static bool FilmPicture(const OutputIntent& i, const Event& e)
    {
        return !i.perRefresh && !i.repeat && !i.plannedRepeat && !i.timing.plannedDrop &&
            i.source && i.generation && i.screenSourceId != UINT32_MAX &&
            i.screenSourceId == e.screenSourceId &&
            (e.mode == 1 || e.mode == 3 || e.mode == 4 || e.mode == 8 || ComposedCopy(e.mode)) &&
            PresentationConfig::FilmTo60(i.cadenceHz, i.hz);
    }

    enum class Span { Ordinary, Middle, End };
    void Observe(const OutputIntent& i, const Event& e, int64_t frequency, Span span=Span::Ordinary)
    {
        if (e.flags || !e.mode || (e.disposition != 1 && e.disposition != 2) ||
            (e.disposition == 1 && (!e.screen || e.screen < e.start))) {
            Gap();
            return;
        }
        if (!totals.firstPresent) totals.firstPresent = e.start;
        totals.lastPresent = e.start;
        if (e.disposition == 2) {
            cadenceAnchor = false;
            cadence.ClearCurrent();
            delay = {};
            flipChange = 0;
            headroom.Clear();
            ++totals.discarded;
            if (listener) listener->Matched(i,e,frequency,totals,0,0,delay);
            return; // The last displayed image can still be on screen.
        }
        ++totals.displayed;
        if (i.repeat) {
            ++totals.repeated;
            if (i.plannedRepeat) ++totals.plannedRepeats;
        }
        const auto at = static_cast<int64_t>(e.screen);
        const bool sameDisplay = i.swapchain == previous.swapchain &&
            i.threadId == previous.threadId && i.generation == previous.generation &&
            i.outputEpoch == previous.outputEpoch && i.screenSourceId == previous.screenSourceId &&
            i.requireSource == previous.requireSource;
        const bool confirmed=span!=Span::Ordinary;
        if (!AcceptClock(i, e, frequency, sameDisplay, confirmed)) return;
        const bool sameOutput = sameDisplay && i.viewport == previous.viewport;
        const bool sameStream = screen && sameOutput && i.revision == previous.revision && at > screen &&
            // The measured rate can move slightly between publications.
            PresentationConfig::MatchedSourceRate(previous.hz, i.hz) &&
            frequency > 0 && at - screen <= frequency / 4;
        // Preserve the single-refresh observer's gap semantics. Derive the
        // independent film span before Gap() invalidates its previous screen.
        const bool film = FilmPicture(i, e);
        unsigned filmCycles = 0;
        const bool filmPair = film && cadenceAnchor && sameStream && mode == e.mode &&
            i.source == previous.source + 1 &&
            PresentationConfig::MatchedSourceRate(previous.cadenceHz, i.cadenceHz);
        if (filmPair) {
            const double periods = (at - screen) * i.hz / frequency;
            const double nearest = std::round(periods);
            if (nearest >= 1 && std::abs(periods - nearest) <= 0.04)
                filmCycles = static_cast<unsigned>(nearest);
        }
        const bool continuous = sameStream && i.perRefresh && previous.perRefresh;
        // Per-draw work remains measurable for 24p in a 60 Hz desktop window.
        // It supplies no evidence about flip transitions or held refreshes.
        const bool copyWork = sameStream && mode == e.mode && ComposedCopy(mode) &&
            PresentationConfig::MatchedSourceRate(previous.renderBudgetHz, i.renderBudgetHz);
        // PresentMon flip paths: legacy, independent, composed and hardware-composed independent.
        const auto flip = [](uint32_t m) { return m==1 || m==3 || m==4 || m==8; };
        // A matched film pair can measure work independently of the 2/3
        // phase. Preserve the gap for all refresh-based correction counters.
        const bool filmWork = filmPair && flip(mode) && !i.motionInput && !previous.motionInput &&
            PresentationConfig::MatchedSourceRate(i.cadenceHz, i.renderBudgetHz);
        const bool switched = continuous && mode != e.mode && flip(mode) && flip(e.mode);
        // A viewport publication invalidates measurements for the old
        // framing, but two directly observed, consecutive presents can still
        // prove their display interval. Keep the normal interval/hold test
        // below. Never carry headroom or reserve samples across the change.
        const bool viewChange = !sameOutput && sameDisplay && mode==3 && e.mode==3 &&
            i.viewport>previous.viewport && i.revision>previous.revision &&
            previous.source && i.source==previous.source+1 && !previous.repeat && !i.repeat &&
            previous.perRefresh && i.perRefresh && frequency>0 &&
            PresentationConfig::MatchedSourceRate(previous.hz,i.hz);
        if (screen && ((!sameOutput && !viewChange) || mode != e.mode)) Gap();
        uint32_t cycles=0;
        if (screen && previous.perRefresh && i.perRefresh && frequency > 0) {
            const double periods = (at - screen) * i.hz / frequency;
            const double nearest = std::round(periods);
            // Neither wall-clock submit gaps nor the clock-drift estimate
            // establish scanout. Reject a discontinuity or ambiguous phase.
            if (at > screen && at - screen <= frequency / 4 && nearest >= 1 &&
                nearest <= 128 && (confirmed || std::abs(periods - nearest) <= 0.04) &&
                std::abs(i.hz - previous.hz) <= i.hz * 0.005) {
                ++totals.intervals;
                cycles=static_cast<uint32_t>(nearest);
                totals.held += cycles - 1;
            } else Gap();
        } else if (screen && (!previous.perRefresh || !i.perRefresh)) {
            if (copyWork || filmWork) ++totals.gaps; // still no cadence evidence across unmatched rates
            else Gap();
        }
        if (screen && (copyWork || filmWork || (continuous && mode == e.mode && flip(mode))))
            headroom.Record(i, e, screen, frequency, filmWork);
        else
            headroom.Clear();
        // One missing capture-clock pair only invalidates that delay.
        // Preserve the actual display event across batched publications.
        if (switched) flipChange = at;
        else if (!continuous || mode != e.mode) flipChange = 0;
        auto next = MeasureDelay(i, at, frequency, e.mode);
        // Only a consecutive, matched, direct pair proves a source step.
        // Never infer a skip from missing ETW data or an elapsed CPU timer.
        progress.tracked=i.trackSources;
        progress.paired=i.trackSources && previous.trackSources && continuous &&
            cycles && mode==3 && e.mode==3 && previous.source && i.source>=previous.source &&
            PresentationConfig::MatchedSourceRate(previous.hz,i.hz) &&
            (!i.repeat || i.source==previous.source);
        if (progress.paired) {
            const auto advance=i.source-previous.source;
            if (advance!=1 || cycles!=1) {
                ++progress.serial;
                progress.skipped+=advance>1 ? advance-1 : 0;
                progress.reused+=advance==0 ? 1 : 0;
                progress.held+=cycles-1;
                progress.priorSource=previous.source;
                progress.source=i.source;
                progress.refreshes=cycles;
                progress.screen=at;
                progress.plannedRepeat=i.repeat && i.plannedRepeat;
            }
        }
        next.uncertainPhase=span==Span::Middle;
        if (next.screen) next.progress=progress;
        if (listener) listener->Matched(i,e,frequency,totals,cycles,
            progress.paired ? previous.source : 0,next);
        const bool paired = continuous && screen && next.screen && delay.screen == screen &&
            e.mode == 3 && mode == 3 && !i.repeat && !previous.repeat && previous.source &&
            i.source == previous.source+1;
        if (paired && (confirmed || std::abs((at-screen)*i.hz/frequency-1.0) <= 0.04))
            next.phaseSince = delay.phaseSince ? delay.phaseSince : screen;
        if (i.settledReserve && continuous && !switched)
            TrackReserve(next, delay, i, frequency);
        if (paired && i.screenSourceId!=UINT32_MAX && i.screenSourceId==e.screenSourceId)
            TrackHold(next, delay, i, frequency);
        if (i.startupReserve && next.phaseSince && !switched && i.perRefresh &&
            i.screenSourceId != UINT32_MAX && i.screenSourceId == e.screenSourceId &&
            i.callback > 0 && i.callback < i.dequeue && i.dequeue <= i.start) {
            const double callback=(next.screen-i.callback)*1000.0/frequency;
            const double dequeue=(i.dequeue-i.callback)*1000.0/frequency;
            if (RefillPhase::StartupSurplus(next.totalMs,next.leadMs,callback,dequeue,i.startupReserve,i.hz)) {
                next.surplusReserve=i.startupReserve;
                next.surplusCallbackMs=callback;
                next.surplusDequeueMs=dequeue;
                next.surplusSince=delay.surplusSince && delay.surplusReserve==i.startupReserve &&
                    std::abs(next.totalMs-delay.totalMs)*i.hz < 100.0 ?
                    delay.surplusSince : next.screen;
            }
        }
        if (next.screen) next.displayWaitMs=headroom.LastDisplayWaitMs();
        if (i.perRefresh && !i.repeat) flipHistory.Record(next,i.hz,frequency,i.settledReserve);
        else flipHistory={};
        delay = next;
        if (delay.screen) delay.flipChange = flipChange;
        cadenceAnchor = film;
        if (film) {
            cadence.sourceHz = i.cadenceHz;
            cadence.displayHz = i.hz;
            cadence.eligible = filmCycles != 0;
            if (filmCycles) {
                ++cadence.intervals;
                // The 2/3 phase is unknown and may slip with clock offset.
                // Only the portion past three refreshes is provably extra.
                if (filmCycles > 3) cadence.extraRefreshes += filmCycles - 3;
            }
        } else cadence.ClearCurrent();
        previous = i;
        screen = at;
        mode = e.mode;
        // Gap() also separates modes and viewports. A qualified interval
        // on the very same physical output still proves the clock.
        if (i.perRefresh && i.requireSource) {
            candidate = at;
            cleanIntervals = 3;
        }
    }

    void Pop() { head = (head + 1) % Capacity; --size; }
    void ApplyReset()
    {
        const auto floor = reset.load(std::memory_order_acquire);
        if (floor == totals.cutoff) return;
        head = size = earlySize = 0;
        latestMatched = 0;
        totals = {};
        totals.cutoff = floor;
        cadence = {};
        progress = {};
        flipHistory={};
        Boundary();
    }

public:
    void Listen(MatchListener* sink) noexcept { listener=sink; }
    bool SubmitIntent(const OutputIntent& i) noexcept
    {
        const auto n = write.load(std::memory_order_relaxed);
        if (n - read.load(std::memory_order_acquire) == Capacity) {
            lostAt.store(i.end, std::memory_order_release);
            return false;
        }
        ring[n % Capacity] = i;
        write.store(n + 1, std::memory_order_release);
        return true;
    }
    void RequestReset(int64_t qpc) { reset.store(qpc, std::memory_order_release); }
    int64_t Cutoff() const { return reset.load(std::memory_order_acquire); }

    // All remaining calls belong to the background consumer.
    DisplayCountersV2 Snapshot() const {
        auto result = totals;
        result.hasPlannedRepeats = true;
        return result;
    }
    DisplayCadenceV1 Cadence() const { return cadence; }
    PresentationHeadroomV5 Headroom() const { return headroom.Snapshot(); }
    double LastDisplayWaitMs() const { return headroom.LastDisplayWaitMs(); }
    DisplayDelay LatestDelay() const { return checking ? DisplayDelay{} : delay; }
    const auto& RecoveredClock() const { return recovered; }
    const ClockRejection& RejectedClock() const { return rejected; }
    void ReportGap()
    {
        ApplyReset();
        head = size = earlySize = 0;
        latestMatched = 0;
        Gap();
    }
    void ObserveEvent(const Event& e)
    {
        ApplyReset();
        if (static_cast<int64_t>(e.start) < totals.cutoff || !e.start || !e.address ||
            static_cast<int64_t>(e.start) <= totals.lastPresent) return;
        for (uint32_t n = 0; n < size; ++n) {
            auto& slot = pending[(head+n) % Capacity];
            if (Matches(slot.intent, e)) {
                slot.event = e;
                if (slot.intent.start > latestMatched) latestMatched = slot.intent.start;
                return;
            }
        }
        if (earlySize == Capacity) { Gap(); earlySize = 0; }
        early[earlySize++] = e;
    }
    void Drain(int64_t frequency, bool trace = true)
    {
        ApplyReset();
        const auto lost = lostAt.exchange(0, std::memory_order_acquire);
        if (lost && lost >= totals.cutoff) ReportGap();
        auto n = read.load(std::memory_order_relaxed);
        const auto limit = write.load(std::memory_order_acquire);
        while (n != limit) {
            const auto i = ring[n++ % Capacity];
            if (i.start < totals.cutoff || (lost && i.start <= lost)) continue;
            if (!i.swapchain || i.start <= 0 || i.end < i.start) { Gap(); continue; }
            if (i.perRefresh && i.dxgiPrevious >= totals.cutoff && i.dxgiRefreshes) {
                ++totals.dxgiIntervals;
                totals.dxgiHeld += i.dxgiRefreshes - 1;
            }
            if (!trace) continue;
            if (size == Capacity) { Pop(); Gap(); }
            auto& slot = pending[(head+size++) % Capacity];
            slot = {i, {}};
            for (uint32_t k = 0; k < earlySize;) {
                const auto& event = early[k];
                if (static_cast<int64_t>(event.start) > i.end) { ++k; continue; }
                if (Matches(i,event)) {
                    slot.event = event;
                    if (i.start > latestMatched) latestMatched = i.start;
                }
                early[k] = early[--earlySize];
            }
        }
        read.store(n, std::memory_order_release);
        while (size) {
            const auto& slot = pending[head];
            if (slot.event.start) {
                checking=false;
                if (Suspect(slot,frequency)) {
                    const auto& next=pending[(head+1)%Capacity];
                    if (size<2 || !next.event.start) {
                        if (size<2 || latestMatched-next.intent.end<=frequency/4) {
                            checking=true;
                            break; // observer metadata only, bounded by the normal ETW loss policy
                        }
                    } else if (Compensates(slot,next,frequency)) {
                        const auto mid=static_cast<int64_t>(slot.event.screen);
                        recovered={recovered.count+1,slot.intent.generation,slot.intent.source,
                            (mid-screen)*1000./frequency,(static_cast<int64_t>(next.event.screen)-mid)*1000./frequency};
                        Observe(slot.intent,slot.event,frequency,Span::Middle);
                        Observe(next.intent,next.event,frequency,Span::End);
                        justRecovered=true;
                        Pop(); Pop();
                        continue;
                    }
                }
                justRecovered=false;
                Observe(slot.intent, slot.event, frequency);
            }
            // Windows delivers ETW in batches, sometimes over two seconds
            // late. Advance only on matched video event time, never because
            // the wall clock advanced while waiting for a batch. With no
            // events the UI marks stale data and the fixed ring bounds memory.
            else if (frequency > 0 && latestMatched - slot.intent.end > frequency / 4) Gap();
            else break; // Resolve out-of-order evidence in submission order.
            Pop();
        }
    }
};
}
