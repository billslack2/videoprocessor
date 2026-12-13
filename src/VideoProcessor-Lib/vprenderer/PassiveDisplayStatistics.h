#pragma once
#include <PlaybackCounters.h>
#include "PassiveDisplayProtocol.h"
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <type_traits>

namespace PassiveDisplayStatistics
{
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
    int64_t screen = 0, latestMatched = 0;
    DisplayCountersV1 totals{};

    static bool Matches(const OutputIntent& i, const Event& e)
    {
        return e.address == i.swapchain && e.threadId == i.threadId &&
            i.start <= static_cast<int64_t>(e.start) && static_cast<int64_t>(e.start) <= i.end;
    }

    void Boundary() { screen = 0; }
    void Gap() { ++totals.gaps; Boundary(); }

    void Observe(const OutputIntent& i, const Event& e, int64_t frequency)
    {
        if (e.flags || !e.mode || (e.disposition != 1 && e.disposition != 2) ||
            (e.disposition == 1 && (!e.screen || e.screen < e.start))) {
            Gap();
            return;
        }
        if (!totals.firstPresent) totals.firstPresent = e.start;
        totals.lastPresent = e.start;
        if (e.disposition == 2) {
            ++totals.discarded;
            return; // The last displayed image can still be on screen.
        }
        ++totals.displayed;
        if (i.repeat) ++totals.repeated;
        const auto at = static_cast<int64_t>(e.screen);
        const bool same = mode == e.mode && i.swapchain == previous.swapchain &&
            i.threadId == previous.threadId && i.generation == previous.generation &&
            i.outputEpoch == previous.outputEpoch && i.viewport == previous.viewport;
        if (screen && !same) Gap();
        if (screen && previous.perRefresh && i.perRefresh && frequency > 0) {
            const double periods = (at - screen) * i.hz / frequency;
            const double nearest = std::round(periods);
            // Neither wall-clock submit gaps nor the clock-drift estimate
            // establish scanout. Reject a discontinuity or ambiguous phase.
            if (at > screen && at - screen <= frequency / 4 && nearest >= 1 &&
                nearest <= 128 && std::abs(periods - nearest) <= 0.30 &&
                std::abs(i.hz - previous.hz) <= i.hz * 0.005) {
                ++totals.intervals;
                totals.held += static_cast<uint64_t>(nearest) - 1;
            } else Gap();
        } else if (screen && (!previous.perRefresh || !i.perRefresh)) Gap();
        previous = i;
        screen = at;
        mode = e.mode;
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
        Boundary();
    }

public:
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
    DisplayCountersV1 Snapshot() const { return totals; }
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
            if (slot.event.start) Observe(slot.intent, slot.event, frequency);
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
