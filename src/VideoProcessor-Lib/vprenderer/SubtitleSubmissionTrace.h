#pragma once
#include "FramingIncidentEvent.h"

// Facts about the selected packet. No pixel or frame ownership, no effect on presentation.
namespace SubtitleSubmission {
struct Decision {
    uint64_t cue=0;
    bool measured=false, pendingVerified=false, accepted=false, prepared=false, absent=false;
};
struct Entry {
    FramingIncident::Sample geometry;
    ActivePictureFrameIdentity identity;
    Decision decision;
    uint64_t layerSource=0, serial=0, presentId=0;
    bool Visible() const {return layerSource && layerSource==geometry.selectedSource;}
    bool Valid() const {
        return geometry.submitted && serial && geometry.selectedSource &&
            identity.acceptedSequence==geometry.selectedSource &&
            identity.transportGeneration==geometry.context.sourceGeneration &&
            identity.rendererGeneration==geometry.context.rendererGeneration &&
            identity.analysisDomainKey==geometry.context.domain &&
            identity.sourceFormatGeneration==geometry.context.formatGeneration &&
            (!layerSource || Visible());
    }
};
inline AnalysisDiagnosticRecordV1 Record(const Entry& e,const void* instance) noexcept {
    const auto d=e.Valid()?e.decision:Decision{};
    auto r=AnalysisTraceRecord(e.identity,instance,"subtitle-submit",
        !e.Valid()?"selected-unknown":e.Visible()?"composed":d.absent?"confirmed-absent":
        d.accepted?"accepted-without-layer":d.pendingVerified?"pending-rejected":
        d.measured?"no-accepted-cue":"measurement-unavailable");
    r.policyGeneration=e.geometry.context.policyGeneration;
    r.continuityGeneration=e.geometry.context.continuityGeneration;
    r.counters[0]=e.geometry.currentSource;r.counters[1]=e.geometry.selectedSource;
    r.counters[2]=d.cue;r.counters[3]=e.layerSource;r.counters[4]=e.serial;r.counters[5]=e.presentId;
    r.flags=(d.measured?1u:0u)|(d.pendingVerified?2u:0u)|(d.accepted?4u:0u)|
        (d.prepared?8u:0u)|(d.absent?16u:0u)|(e.Valid()?32u:0u)|(e.Valid()&&e.Visible()?64u:0u);
    for(int i=0;i<4;++i) {
        r.displayed[i]=static_cast<int32_t>(std::lround(e.geometry.source[i]));
        r.metrics[i]=e.geometry.target[i];
    }
    return r;
}
class History {
public:
    void Reset() noexcept {previous={};middle={};}
    // A missing layer between two submitted layers is an observation, never proof
    // that the source contained text. Repeats and changes of context break the run.
    bool Observe(const Entry& now,FramingIncident::Result& gap,ActivePictureFrameIdentity& missing) noexcept {
        if(!now.Valid() || now.geometry.discontinuity) {Reset();return false;}
        if(!Adjacent(middle,now))Reset();
        const bool found=previous.Visible() && !middle.Visible() && now.Visible();
        if(found) {
            gap.triggered=true;
            gap.reasons=previous.decision.cue && previous.decision.cue==now.decision.cue?16u:32u;
            gap.previous=previous.geometry;gap.current=middle.geometry;missing=middle.identity;
        }
        previous=middle;middle=now;
        return found;
    }
private:
    static bool Adjacent(const Entry& a,const Entry& b) noexcept {
        return a.serial && b.serial==a.serial+1 &&
            b.geometry.selectedSource==a.geometry.selectedSource+1 &&
            a.identity.sourceFrameNumber && b.identity.sourceFrameNumber==a.identity.sourceFrameNumber+1 &&
            b.identity.captureTimestamp>a.identity.captureTimestamp &&
            b.identity.viewportGeneration==a.identity.viewportGeneration &&
            FramingIncident::SameContext(a.geometry.context,b.geometry.context);
    }
    Entry previous{},middle{};
};
}
