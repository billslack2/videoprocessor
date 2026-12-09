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

    void Resolve(uint64_t gen, uint64_t source, uint64_t serial, double total, double core)
    {
        auto& row = rows[serial % Capacity];
        if (serial && row.generation == gen && row.source == source && row.serial == serial) {
            row.gpu = total;
            row.core = core;
        }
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
    uint64_t nextGap = 0, nextRecovery = 0;
    const char* reason = nullptr;
};
