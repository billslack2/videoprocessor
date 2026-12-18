#pragma once

#include <array>
#include <cstdint>
#include <cstddef>

// Render-thread only. Retain metadata, never surfaces. Emit at most one history
// row per submission in normal operation, delayed to collect async GPU samples.
// Generation and output transitions drain marked rows without waiting for GPU.
class AlphaRecoveryHistory
{
public:
    static constexpr size_t Capacity = 16;
    static constexpr size_t Before = 6, After = 4;
    // Diagnostic only. Durations are wall time. Lookahead is within preRender,
    // upload within preparation. A cached repeat has no new source stages.
    struct Stages {
        double previewWait=-1, dequeueWait=-1, preRender=-1, lookahead=-1, renderLock=-1;
        double preparation=-1, upload=-1, render=-1;
        double eligibility=-1, resume=-1;
        bool transferHit=false, transferFallback=false;
        const char* transferMiss="none"; // static reason, never a source reference
        // Subset of the raw over-budget counter only. Count neither lock
        // contention nor time to wake after becoming eligible as queue wait.
        double WithoutQueueWait(double work) const
        {
            return eligibility > 0 && eligibility <= previewWait && previewWait <= work
                ? work - eligibility : work;
        }
        bool WithinBudgetWithoutQueueWait(double work, double budget) const
        {
            return budget > 0 && work > budget && WithoutQueueWait(work) <= budget;
        }
    };
    struct Row {
        uint64_t generation = 0, epoch = 0, serial = 0, source = 0, frame = 0;
        uint64_t trigger = 0;
        const char* reason = nullptr;
        int64_t submitQpc = 0, timestamp = 0;
        uint32_t present = 0, displayed = 0, sync = 0, refresh = 0;
        bool repeat = false, stats = false, disjoint = false, bypass = false;
        size_t depth = 0;
        double oldest = 0, callbackAge = 0, enqueueAge = 0, gap = 0;
        double credit = 0, pacing = 0, requestedHold = 0, work = 0, swap = 0;
        double gpu = -1, core = -1;
        bool slotTimeout = false;
        double softwareMs = 0;
        int64_t readyQpc=0, swapEndQpc=0, qpcHz=0;
        uint64_t selectedSource=0;
        Stages stages{};
    };

    template<class Emit>
    void Push(const Row& row, Emit emit)
    {
        if (count && (row.generation != generation || row.epoch != epoch ||
            row.serial != last + 1))
            Flush(emit);
        generation = row.generation;
        epoch = row.epoch;
        last = row.serial;
        auto& slot = rows[last % Capacity];
        if (slot.reason) emit(slot);
        slot = row;
        if (following) {
            slot.trigger = trigger;
            slot.reason = reason;
            --following;
        }
        if (count < Capacity) ++count;
    }

    // Only override a single age-based removal. The check runs at render
    // completion, when a new arrival can add a frame to the dequeue sample.
    // No wait, timer, or dependency on optional DXGI statistics.
    bool CanKeepReadyHead(uint64_t gen, uint64_t outputEpoch, uint64_t serial,
        uint64_t head, size_t depth, size_t target, size_t capacity,
        double ageMs, double periodMs, double cycleMs, double matchedThresholdMs = 0) const
    {
        if (gen != generation || outputEpoch != epoch || serial != last ||
            count < Before + 1 || depth <= target || depth >= capacity ||
            depth - target > 3 || !(periodMs > 0) ||
            !(cycleMs > 0 && cycleMs < 1.5 * periodMs) ||
            !(ageMs > 0)) return false;
        const auto& current = rows[last % Capacity];
        if (current.source + 1 != head || current.depth + 2 < depth ||
            current.depth > depth || !(current.oldest > 0)) return false;

        // At the capture boundary the same head can be six periods old with
        // six or seven entries, depending on which thread took the lock first.
        // Treat the still-pending arrival like the arrived one only near the
        // stale threshold, with room for it and a sub-period render cycle.
        if (ageMs > (depth - 1 + 0.125) * periodMs) {
            if (!(matchedThresholdMs > 0 && ageMs >= matchedThresholdMs &&
                  ageMs <= matchedThresholdMs + periodMs / 8 &&
                  ageMs >= (depth - 0.125) * periodMs && ageMs <= (depth + 0.125) * periodMs &&
                  current.depth == depth && capacity - depth >= 2 &&
                  cycleMs < periodMs && current.oldest <= ageMs &&
                  ageMs - current.oldest < periodMs)) return false;
        }
        const auto& first = rows[(last - Before) % Capacity];
        // Reject a growing backlog even when each individual gap is small.
        if (current.oldest > first.oldest + 0.25 * periodMs ||
            current.depth > first.depth + 1) return false;
        double elapsed = 0;
        for (size_t i = 0; i <= Before; ++i) {
            const auto& row = rows[(last - i) % Capacity];
            if (row.repeat || row.slotTimeout || row.bypass ||
                row.source + i != current.source || !(row.oldest > 0) ||
                row.depth > target + 2 || row.depth + 2 < depth) return false;
            if (i == Before) break;
            if (!(row.gap > 0 && row.gap < 1.5 * periodMs)) return false;
            elapsed += row.gap;
        }
        return elapsed >= (Before - 0.25) * periodMs &&
               elapsed <= (Before + 0.25) * periodMs;
    }

    // A single repeat spends a refresh without draining the capture queue.
    // Protect at most one borderline head once distinct frames are advancing
    // again. Never carry this allowance across a reset, a stall or a full FIFO.
    bool KeepAfterRepeat(uint64_t gen, uint64_t outputEpoch, uint64_t serial,
        uint64_t head, size_t depth, size_t target, size_t capacity,
        double ageMs, double thresholdMs, double periodMs, double cycleMs)
    {
        if (gen != generation || outputEpoch != epoch || last != serial ||
            count < Before + 1 || depth <= target || depth >= capacity ||
            depth - target > 3 || !(cycleMs > 0 && cycleMs < periodMs) ||
            !(ageMs >= thresholdMs && ageMs <= thresholdMs + periodMs / 8 &&
              ageMs <= (depth - 1 + 0.125) * periodMs)) return false;
        const auto& current = rows[last % Capacity];
        const auto& first = rows[(last - Before) % Capacity];
        if (current.source + 1 != head || first.repeat || current.depth > first.depth + 1 ||
            current.depth > depth || current.depth + 1 < depth ||
            current.oldest > first.oldest + 1.125 * periodMs) return false;
        uint64_t repeated = 0;
        double elapsed = 0;
        for (size_t i = 0; i <= Before; ++i) {
            const auto& row = rows[(last - i) % Capacity];
            if (row.bypass || row.slotTimeout || !(row.swap >= 0 && row.swap < periodMs)) return false;
            if (row.repeat) {
                if (i < 2 || repeated || row.serial == protectedRepeat) return false;
                repeated = row.serial;
            } else if (!(row.oldest > 0 && row.oldest < thresholdMs) ||
                       row.depth > target + 2 || row.depth + 2 < depth) return false;
            if (i == Before) break;
            const auto& prev = rows[(last - i - 1) % Capacity];
            if (row.source != prev.source + (row.repeat ? 0 : 1) ||
                !(row.gap > 0 && row.gap < 1.5 * periodMs)) return false;
            elapsed += row.gap;
        }
        if (!repeated || elapsed < (Before - 0.25) * periodMs ||
            elapsed > (Before + 0.25) * periodMs) return false;
        protectedRepeat = repeated;
        return true;
    }

    // A single long direct draw can cross the stale threshold just as
    // the compositor releases a slot. No waiting or capacity increase:
    // the caller must acquire the next real credit immediately, or use
    // normal recovery. A second slow draw fails the history test.
    bool CanDrainAfterDraw(uint64_t gen, uint64_t outputEpoch, uint64_t serial,
        uint64_t head, size_t queued, size_t target, size_t capacity,
        double age, double stale, double period, double cycle) const
    {
        if (!gen || !outputEpoch || gen != generation || outputEpoch != epoch ||
            !serial || serial != last || count < Before + 1 || target < 2 ||
            queued != target + 2 || queued >= capacity || capacity - queued < 2 ||
            !(period > 0 && cycle >= period * 1.5 && cycle < period * 2) ||
            !(age >= stale && age < stale + period && age < queued * period)) return false;
        const auto& draw = rows[last % Capacity];
        if (draw.source + 1 != head || draw.depth != target ||
            !(draw.gap >= period * 1.5 && draw.gap <= period * 2.125) ||
            !(draw.stages.render >= period * 1.5 && draw.stages.render <= draw.work) ||
            !(draw.work - draw.stages.render < period * 0.5)) return false;
        double elapsed = 0;
        for (size_t i=0; i<=Before; ++i) {
            const auto& r=rows[(last-i)%Capacity];
            if (r.repeat || r.bypass || r.slotTimeout || r.source+i != draw.source ||
                r.source != r.selectedSource || r.depth != target ||
                !(r.credit >= 0 && r.credit < period/8 && r.swap >= 0 && r.swap < period/8) ||
                !(r.oldest > 0 && r.oldest < stale)) return false;
            if (i) {
                if (!(r.gap > period*0.75 && r.gap < period*1.25 &&
                      r.work > 0 && r.work < period*1.25)) return false;
                elapsed += r.gap;
            }
        }
        const auto& first=rows[(last-Before)%Capacity];
        return draw.oldest <= first.oldest + period/4 &&
            elapsed >= (Before-0.25)*period && elapsed <= (Before+0.25)*period;
    }

    // One isolated slot timeout after steady one-to-one delivery. The
    // existing steady-progress exception deliberately rejects any bypass.
    // A local credit wait must account for the long gap, and the submitted
    // frame must be inexpensive. Flip statistics may belong to another output.
    // No future sample, retry, or deadline extension is needed. The bypass
    // stays in history, so the very next decision cannot reuse this exception.
    bool CanKeepAfterCoveredGap(uint64_t gen, uint64_t outputEpoch, uint64_t serial,
        uint64_t head, size_t depth, size_t target, size_t capacity,
        double ageMs, double thresholdMs, double periodMs, double cycleMs) const
    {
        if (gen != generation || outputEpoch != epoch || last != serial ||
            count < Before + 1 || depth <= target || depth - target > 2 ||
            capacity <= depth || capacity - depth < 2 ||
            !(periodMs > 0 && cycleMs > 0 && cycleMs < periodMs) ||
            !(ageMs >= thresholdMs && ageMs <= thresholdMs + periodMs / 8 &&
              ageMs <= (depth + 0.125) * periodMs)) return false;
        const auto& current = rows[last % Capacity];
        if (!current.bypass || !current.slotTimeout || current.source + 1 != head ||
            current.depth != depth || !(current.credit > 0) ||
            !(current.gap >= 1.5 * periodMs && current.gap <= 3 * periodMs) ||
            !(current.credit <= current.gap && current.gap - current.credit < 1.5 * periodMs) ||
            !(current.oldest > 0 && current.oldest <= ageMs)) return false;
        double priorElapsed = 0;
        for (size_t i=0; i<=Before; ++i) {
            const auto& r=rows[(last-i)%Capacity];
            if (r.repeat || r.source+i != current.source || !(r.swap >= 0 && r.swap < periodMs))
                return false;
            if (i && (r.bypass || r.slotTimeout || r.depth > target+1 ||
                !(r.oldest > 0 && r.oldest < thresholdMs))) return false;
            if (i==Before) break;
            if (i) {
                if (!(r.gap > 0 && r.gap < 1.5 * periodMs)) return false;
                priorElapsed+=r.gap;
            }
        }
        const auto& prior=rows[(last-1)%Capacity];
        const auto& first=rows[(last-Before)%Capacity];
        return prior.depth <= first.depth && prior.oldest <= first.oldest + 0.25 * periodMs &&
            priorElapsed >= (Before-1.25)*periodMs && priorElapsed <= (Before-0.75)*periodMs;
    }

    void Resolve(uint64_t gen, uint64_t source, uint64_t serial, double total, double core)
    {
        auto& row = rows[serial % Capacity];
        if (serial && row.generation == gen && row.source == source && row.serial == serial) {
            row.gpu = total;
            row.core = core;
        }
    }

    // Keep incident recording independent of the optional refresh clock.
    // A slow source on a faster output has intentional gaps between presents.
    static bool TraceSubmitGap(double gapMs, double displayPeriodMs, bool refreshClock,
        bool matchedSource, bool temporal, bool repeat)
    {
        return displayPeriodMs > 0 && gapMs > 1.5 * displayPeriodMs &&
            (refreshClock || (matchedSource && !temporal && !repeat));
    }

    // The ordinary gap throttle must never hide a subsequent recovery.
    bool Mark(uint64_t gen, uint64_t serial, uint64_t nowMs, const char* cause, bool recovery)
    {
        if (!count || generation != gen || serial != last) return false;
        auto& next = recovery ? nextRecovery : nextGap;
        if (nowMs < next) return false;
        next = nowMs + 2000;
        if (!recovery && following) return false;
        reason = cause;
        trigger = last;
        following = After;
        for (size_t i = 0; i < count && i <= Before; ++i) {
            auto& row = rows[(last - i) % Capacity];
            if (!row.reason || recovery) {
                row.trigger = last;
                row.reason = cause;
            }
        }
        return true;
    }

    template<class Emit>
    void Flush(Emit emit)
    {
        for (size_t i = count; i > 0; --i) {
            const auto& row = rows[(last - (i - 1)) % Capacity];
            if (row.reason) emit(row);
        }
        *this = {};
    }

private:
    std::array<Row, Capacity> rows{};
    size_t count = 0, following = 0;
    uint64_t last = 0, generation = 0, epoch = 0, trigger = 0;
    uint64_t nextGap = 0, nextRecovery = 0, protectedRepeat = 0;
    const char* reason = nullptr;
};
