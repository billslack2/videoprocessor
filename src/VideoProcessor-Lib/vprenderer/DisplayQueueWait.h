#pragma once
#include <cstdint>

// Runs only on the display observer's ETW consumer thread. A wait can be
// enqueued by the driver on another thread. Require a subsequent packet on
// that context from the Present thread before attributing any blocked time.
class DisplayQueueWait {
    struct Pending {
        uint64_t context=0, queued=0, blocked=0, released=0;
        uint32_t sequence=0, thread=0;
    };
    Pending slots[16]{};
    unsigned next=0;
public:
    struct Interval { uint64_t begin=0, end=0; };
    void Submit(uint64_t at, uint64_t context, uint32_t sequence, uint32_t thread, bool wait) {
        if (!at || !context || !thread) return;
        if (wait) {
            slots[next++ % 16] = {context,at,0,0,sequence,0};
            return;
        }
        for (auto& p : slots) {
            if (p.context != context || p.released || at <= p.queued) continue;
            // The driver may enqueue multiple packets before VP itself.
            p.thread=thread;
            p.blocked=at;
        }
    }
    void Complete(uint64_t at, uint64_t context, uint32_t sequence) {
        for (auto& p : slots)
            if (p.context && p.context == context && p.sequence == sequence && !p.released) {
                if (!p.blocked || at <= p.blocked) p = {};
                else p.released=at;
            }
    }
    Interval Present(uint64_t at, uint32_t thread) {
        Interval result{};
        for (auto& p : slots) {
            if (p.thread != thread || !p.released || p.released > at) continue;
            if (p.released-p.blocked > result.end-result.begin)
                result = {p.blocked,p.released};
            p={};
        }
        return result;
    }
};
