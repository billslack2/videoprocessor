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

// Optional, separate export. These totals use the OSD's QPC cutoff, including
// when late Windows events arrive after a manual or HDMI reset.
struct DisplayCountersV1
{
    int64_t cutoff = 0, firstPresent = 0, lastPresent = 0;
    uint64_t displayed = 0, discarded = 0, repeated = 0, held = 0;
    uint64_t intervals = 0, gaps = 0, dxgiHeld = 0, dxgiIntervals = 0;
    uint32_t error = 0;
    bool fresh = false;
};

struct OutputTotals
{
    uint64_t dropped, repeated;
    enum class Coverage { VP, Partial, Observed } coverage;
};

inline OutputTotals DisplayTotals(uint64_t vpDrops, uint64_t vpRepeats, const DisplayCountersV1& d)
{
    // Never add DXGI and ETW for the same refresh. A missing Present ID alone
    // cannot prove a discard. DXGI can only witness individual adjacent holds.
    if (!d.displayed && !d.discarded)
        return {vpDrops, vpRepeats + d.dxgiHeld, d.dxgiIntervals ?
            OutputTotals::Coverage::Partial : OutputTotals::Coverage::VP};
    return {vpDrops + d.discarded, d.repeated + d.held,
        d.fresh && !d.gaps && d.intervals ? OutputTotals::Coverage::Observed : OutputTotals::Coverage::Partial};
}
