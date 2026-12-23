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

// A gap loses evidence. A drop or repeat may already have changed the delay.
// The caller must separately check the observation cutoff and counter freshness.
inline bool DisplayEventsUnchanged(const DisplayCountersV1& previous, const DisplayCountersV1& current)
{
    return previous.gaps == current.gaps && previous.discarded == current.discarded &&
        previous.held == current.held && previous.repeated == current.repeated;
}

struct DisplayCountersV2 : DisplayCountersV1
{
    uint64_t plannedRepeats = 0;
    bool hasPlannedRepeats = false;
};

// Optional V9 output. Cadence observations share the display cutoff but
// are separate from playback correction and single-refresh hold counters.
struct DisplayCadenceV1
{
    double sourceHz = 0, displayHz = 0;
    uint64_t intervals = 0, extraRefreshes = 0;
    bool eligible = false;

    // Keep session totals available for the OSD's manual reset baseline.
    void ClearCurrent()
    {
        sourceHz = displayHz = 0;
        eligible = false;
    }
};

// Ten-second minima may come from different presentations.
struct PresentationHeadroomV1
{
    double workMs = 0, flipMs = 0;
    uint32_t samples = 0;
};

// Five-second frame statistics follow the legacy minima in the V5 layout.
// Compute the fraction for each frame at its own output rate.
struct PresentationHeadroomV2 : PresentationHeadroomV1
{
    struct Frame {
        double usedMs = 0, usedPercent = 0, remainingMs = 0;
    };
    Frame average{}, peak{};
    uint32_t frameSamples = 0; // newest five seconds of display events
};

// Optional V6 export. Keep the complete V5 prefix and its packet-inclusive
// values for older hosts. The two latencies belong to the same matched
// submissions but can overlap work and must not be summed as throughput.
struct PresentationHeadroomV3 : PresentationHeadroomV2
{
    Frame submitAverage{}, submitPeak{};
    double displayWaitAverageMs = 0, packetLagAverageMs = 0;
    bool hasSubmission = false;

    const Frame& OsdAverage() const { return hasSubmission ? submitAverage : average; }
    const Frame& OsdPeak() const { return hasSubmission ? submitPeak : peak; }
};

// V7 adds the least time left on any one completed frame in the same
// five seconds. The longest frame need not have the smallest margin when
// the measured budget moves. V5/V6 callers retain their original layout.
struct PresentationHeadroomV4 : PresentationHeadroomV3
{
    double worstRemainingMs = 0;
    bool hasWorstRemaining = false;
};

// V8 keeps the original per-output measurements and adds work grouped by
// incoming picture. Old hosts receive only their requested prefix.
struct PresentationHeadroomV5 : PresentationHeadroomV4
{
    Frame sourceAverage{}, sourcePeak{};
    uint32_t sourceSamples = 0;
    bool smoothMotion = false;
};

// Optional observer export. No queue-derived or predicted delay values.
struct ObservedVideoDelayV1
{
    DisplayCountersV1 counts{};
    uint64_t generation=0, epoch=0, revision=0, viewport=0, source=0;
    uintptr_t chain=0, monitor=0;
    int64_t frequency=0, screen=0;
    uint32_t mode=0;
    double hz=0, totalMs=0;
};

// Optional V2 presentation export. Both delay components belong to the
// observed frame. Zero reference means the correction policy has no
// applicable learned baseline. V1 readers and the action API are unchanged.
struct ObservedPresentationV2 : ObservedVideoDelayV1
{
    double presentMs = 0, referenceMs = 0;
};

// Same-source scanout evidence, retained through batched observer delivery.
// An extra hold and a skipped source may occur in the very same interval.
struct ScanoutProgress
{
    uint64_t serial=0, skipped=0, reused=0, held=0;
    uint64_t priorSource=0, source=0;
    int64_t screen=0;
    uint32_t refreshes=0;
    bool tracked=false, paired=false, plannedRepeat=false;
    bool Matches(int direction, uint64_t requested) const {
        if (!requested || !priorSource || refreshes!=1) return false;
        if (direction<0) return priorSource+1==requested && source==requested+1;
        return direction>0 && plannedRepeat && priorSource==requested && source==requested;
    }
};
struct SceneAdjustment
{
    enum State : uint32_t { None, Checking, Verified, Unconfirmed };
    int direction=0;
    State state=None;
    uint64_t source=0;
};
struct ObservedPresentationV3 : ObservedPresentationV2
{
    ScanoutProgress progress{};
    SceneAdjustment adjustment{};
};

struct OutputBreakdown
{
    uint64_t plannedDrops, plannedRepeats, unplannedDrops, unplannedRepeats;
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

inline OutputBreakdown SplitOutput(uint64_t vpDrops, uint64_t vpRepeats,
    uint64_t sceneDrops, uint64_t sceneRepeats, const DisplayCountersV2& d)
{
    // Subtract like from like. A delayed/discarded scene presentation cannot
    // consume a Windows hold. The V1 fallback can only classify VP repeats.
    const auto totals = DisplayTotals(vpDrops, vpRepeats, d);
    const auto pd = sceneDrops < vpDrops ? sceneDrops : vpDrops;
    const bool observed = d.displayed || d.discarded;
    const auto repeats = observed ? d.repeated : vpRepeats;
    const auto planned = observed && d.hasPlannedRepeats ? d.plannedRepeats : sceneRepeats;
    const auto pr = planned < repeats ? planned : repeats;
    return {pd, pr, totals.dropped - pd, totals.repeated - pr};
}
