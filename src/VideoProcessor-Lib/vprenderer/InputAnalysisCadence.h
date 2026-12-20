#pragma once
#include <cmath>
#include <cstdint>

// A single serial worker shares this interval between a full scan and any
// current-pixel verification. It is not permission to delay presentation.
struct SubtitleInputCadence {
    unsigned stride;
    double intervalMs;
    bool FullScan(uint64_t sequence) const {
        return stride==1 || sequence==0 || (sequence&1ULL)!=0;
    }
};

inline SubtitleInputCadence SubtitleAnalysisCadence(double inputHz,bool everyFrame)
{
    const bool valid=std::isfinite(inputHz) && inputHz>0;
    const unsigned stride=valid && inputHz>30.0 && !everyFrame ? 2u : 1u;
    return {stride,valid ? 1000.0*stride/inputHz : 0.0};
}

// Source sequence is shared by lookahead and presentation. Output repeats must
// never advance the phase; missing observations remain unknown, not "no text".
inline bool InputFrameAnalysisDue(double inputHz, uint64_t sourceSequence)
{
    return SubtitleAnalysisCadence(inputHz,false).FullScan(sourceSequence);
}
