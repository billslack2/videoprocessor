#pragma once
#include <cstdint>

// Worker only. Saturate the delay, never exhaust a playback-session budget.
class DisplayObserverRetry {
    unsigned failures = 0;
    uint64_t healthySince = 0;
public:
    void Health(uint64_t now, bool healthy) {
        if (!healthy) { healthySince = 0; return; }
        if (!healthySince) healthySince = now;
        if (now - healthySince >= 30000) failures = 0;
    }
    unsigned BackoffSeconds() {
        healthySince = 0;
        const unsigned delay = 1u << failures;
        if (failures < 5) ++failures;
        return delay;
    }
};
