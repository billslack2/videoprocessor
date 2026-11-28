#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// Observation only. A candidate does not decide whether a crop is correct and
// never changes, delays, or blocks a live source submission.
namespace FramingIncident {
using Rect = std::array<float, 4>;
struct Context {
    uint64_t sourceGeneration=0, viewportEpoch=0, formatGeneration=0, domain=0,
        rendererGeneration=0, policyGeneration=0, continuityGeneration=0, presentationContract=0;
};
struct Sample {
    bool submitted=false, discontinuity=false;
    Context context;
    uint64_t currentSource=0, selectedSource=0;
    Rect source{}, target{};
    bool nativeAvailable=false;
    std::array<int,4> nativeBounds{};
};
struct Result {
    bool triggered=false;
    uint32_t reasons=0; // 1 = source geometry, 2 = target geometry, 4 = native changed, 8 = small A-B-A
    uint32_t oscillationSamples=0; // submitted-output intervals from A to returned A
    uint32_t oscillationEdges=0; // 1=left, 2=top, 4=right, 8=bottom
    Sample previous, current, oscillationStart;
};
class Detector {
public:
    void Reset() noexcept { valid_=false; reference_={}; runValid_=false; runHasB_=false; runAge_=0; }
    Result Observe(const Sample& current) noexcept {
        Result result;
        if (!current.submitted || !ValidRect(current.source) || !ValidRect(current.target)) return result;
        if (!valid_ || current.discontinuity || !SameContext(reference_.context,current.context)) {
            valid_=true;reference_=current;StartRun(current);return result;
        }
        const bool sourceChanged=MaterialChange(reference_.source,current.source);
        const bool targetChanged=MaterialChange(reference_.target,current.target);
        if (sourceChanged || targetChanged) {
            result.triggered=true;result.previous=reference_;result.current=current;
            result.reasons=(sourceChanged?1u:0u)|(targetChanged?2u:0u) |
                (NativeChanged(reference_,current)?4u:0u);
            reference_=current;StartRun(current);return result;
        }
        if (TrackSmallOscillation(current,result)) reference_=current;
        return result;
    }
private:
    static bool SameContext(const Context& a,const Context& b) noexcept {
        return a.sourceGeneration==b.sourceGeneration && a.viewportEpoch==b.viewportEpoch &&
            a.formatGeneration==b.formatGeneration && a.domain==b.domain &&
            a.rendererGeneration==b.rendererGeneration && a.policyGeneration==b.policyGeneration &&
            a.continuityGeneration==b.continuityGeneration && a.presentationContract==b.presentationContract;
    }
    static bool ValidRect(const Rect& r) noexcept {
        return std::isfinite(r[0]) && std::isfinite(r[1]) && std::isfinite(r[2]) &&
            std::isfinite(r[3]) && r[2]>r[0] && r[3]>r[1];
    }
    static bool MaterialChange(const Rect& before,const Rect& after) noexcept {
        const float width=before[2]-before[0], height=before[3]-before[1];
        const float dx=std::max(2.0f,width*0.01f),dy=std::max(2.0f,height*0.01f);
        return std::abs(after[0]-before[0])>=dx || std::abs(after[2]-before[2])>=dx ||
            std::abs(after[1]-before[1])>=dy || std::abs(after[3]-before[3])>=dy ||
            std::abs((after[2]-after[0])-width)>=dx ||
            std::abs((after[3]-after[1])-height)>=dy;
    }
    static bool NativeChanged(const Sample& a,const Sample& b) noexcept {
        return a.nativeAvailable!=b.nativeAvailable ||
            (a.nativeAvailable && b.nativeAvailable && a.nativeBounds!=b.nativeBounds);
    }
    static bool SameSampledSourceRect(const Rect& a,const Rect& b) noexcept {
        for (size_t i=0;i<4;++i) if (std::abs(a[i]-b[i])>0.5f) return false;
        return true;
    }
    static bool SeparateSmallSourceRect(const Rect& a,const Rect& b) noexcept {
        for (size_t i=0;i<4;++i) if (std::abs(a[i]-b[i])>=2.0f) return true;
        return false;
    }
    static uint32_t ReturningSourceEdges(const Rect& a,const Rect& b,const Rect& current) noexcept {
        uint32_t mask=0;
        for (size_t i=0;i<4;++i)
            if (std::abs(a[i]-b[i])>=2.0f && std::abs(a[i]-current[i])<=0.5f)
                mask|=1u<<i;
        return mask;
    }
    void StartRun(const Sample& current) noexcept {
        runValid_=true;runHasB_=false;runAge_=0;runA_=current;runB_={};
    }
    bool TrackSmallOscillation(const Sample& current,Result& result) noexcept {
        // Count submitted outputs, not input identities: an SM repeat can
        // itself change geometry. Compress equal runs to tolerate holds.
        if (!runValid_) { StartRun(current);return false; }
        if (++runAge_>24) { StartRun(current);return false; }
        if (!runHasB_) {
            if (SameSampledSourceRect(runA_.source,current.source)) {
                StartRun(current);return false;
            }
            if (SeparateSmallSourceRect(runA_.source,current.source)) {
                runB_=current;runHasB_=true;return false;
            }
            StartRun(current);return false;
        }
        if (SameSampledSourceRect(runB_.source,current.source)) {
            runB_=current;return false;
        }
        const uint32_t returningEdges=ReturningSourceEdges(runA_.source,runB_.source,current.source);
        if (returningEdges) {
            result.triggered=true;result.previous=runB_;result.current=current;
            result.oscillationStart=runA_;result.oscillationSamples=runAge_;
            result.oscillationEdges=returningEdges;
            result.reasons=8u|(NativeChanged(runB_,current)?4u:0u);
            StartRun(current);return true;
        }
        if (SeparateSmallSourceRect(runB_.source,current.source)) {
            runA_=runB_;runB_=current;runAge_=1;return false;
        }
        StartRun(current);return false;
    }
    bool valid_=false;
    Sample reference_;
    bool runValid_=false,runHasB_=false;
    uint32_t runAge_=0;
    Sample runA_,runB_;
};
} // namespace FramingIncident
