#pragma once
#include <cstdint>

// Optional plugin export. Keep V1 immutable and never change IVideoRenderer's ABI.
struct PlaybackCountersV1
{
    uint64_t overflowDrops = 0;
    uint64_t recoveryDrops = 0;
    uint64_t longSubmissions = 0;
    uint64_t twoRefresh = 0;
    uint64_t repeatPresents = 0;
    bool flipActive = false;
    bool statsAvailable = false;
};
