#pragma once
#include "FramingIncidentDetector.h"
#include <AnalysisDiagnosticHooks.h>

namespace FramingIncident {
// Values describe the successful output and the associated current input. The
// separately selected source can differ when temporal rendering is active.
struct EventInput {
    ActivePictureFrameIdentity currentIdentity, selectedIdentity;
    const void* instance=nullptr;
    uint64_t policyGeneration=0, continuityGeneration=0, latestObservationSequence=0, mode=0, owner=0;
    uint32_t width=0, height=0;
    bool discontinuity=false, cadenceRepeat=false, temporal=false, safeBoundary=false;
    bool hardCutCandidate=false, hardCutConfirmed=false, nls=false, observationAvailable=false;
    ActivePictureBounds latestObservation;
    double currentPts=0, outputPts=0, selectedPts=0;
};
inline AnalysisDiagnosticRecordV1 MakeEvent(const Result& change,const EventInput& input) noexcept {
    auto incident=AnalysisTraceRecord(input.currentIdentity,input.instance,"possible-framing-incident",
        (change.reasons&16u)?"one-frame-same-cue-gap":
        (change.reasons&32u)?"one-frame-cue-transition-gap":
        (change.reasons&8u)?"small-source-geometry-oscillation":"material-submitted-geometry-change");
    incident.kind=AnalysisDiagnosticRecordKindV1::Event;
    incident.sourceWidth=input.width;incident.sourceHeight=input.height;
    incident.policyGeneration=input.policyGeneration;incident.continuityGeneration=input.continuityGeneration;
    incident.discontinuity=input.discontinuity?1u:0u;incident.cadenceRepeat=input.cadenceRepeat?1u:0u;
    for (int i=0;i<4;++i) {
        incident.previous[i]=static_cast<int32_t>(std::lround(change.previous.source[i]));
        incident.displayed[i]=static_cast<int32_t>(std::lround(change.current.source[i]));
        incident.candidate[i]=change.previous.nativeBounds[i];
        incident.published[i]=change.current.nativeBounds[i];
        incident.metrics[i]=change.previous.target[i];incident.metrics[4+i]=change.current.target[i];
    }
    AnalysisTraceRect(incident.measured,input.latestObservation);
    incident.resultCode=static_cast<int32_t>(change.reasons);
    incident.counters[0]=change.current.currentSource;
    incident.counters[1]=change.current.selectedSource;
    incident.counters[2]=change.previous.selectedSource;
    const auto& selected=input.selectedIdentity;const auto& current=input.currentIdentity;
    const bool selectedIdentityMatches=change.current.selectedSource &&
        selected.acceptedSequence==change.current.selectedSource && selected.sourceFrameNumber && selected.captureTimestamp &&
        selected.transportGeneration==current.transportGeneration && selected.sourceFormatGeneration==current.sourceFormatGeneration &&
        selected.analysisDomainKey==current.analysisDomainKey && selected.viewportGeneration==current.viewportGeneration &&
        selected.rendererGeneration==current.rendererGeneration;
    incident.counters[3]=selectedIdentityMatches?input.selectedIdentity.sourceFrameNumber:0;
    incident.counters[4]=selectedIdentityMatches?input.selectedIdentity.captureTimestamp:0;
    incident.counters[5]=input.latestObservationSequence;
    incident.counters[6]=input.mode;incident.counters[7]=input.owner;
    incident.flags=(change.previous.nativeAvailable?1u:0u)|(change.current.nativeAvailable?2u:0u)|
        (input.temporal?4u:0u)|(input.safeBoundary?8u:0u)|(input.hardCutCandidate?16u:0u)|
        (input.hardCutConfirmed?32u:0u)|(selectedIdentityMatches?64u:0u)|(input.nls?128u:0u)|
        (current.acceptedSequence==change.current.currentSource?256u:0u)|(input.observationAvailable?512u:0u);
    incident.metrics[8]=input.currentPts;incident.metrics[9]=input.outputPts;incident.metrics[10]=input.selectedPts;
    if (change.reasons&8u) {
        incident.metrics[11]=change.oscillationSamples;
        for (int i=0;i<4;++i) {
            incident.metrics[12+i]=change.oscillationStart.source[i];
            incident.metrics[16+i]=change.oscillationStart.target[i];
        }
        incident.metrics[20]=change.oscillationEdges;
    }
    AnalysisTraceText(incident.detail,"possible; previous=baseline-or-B; displayed=current; candidate/published=native if flagged; m0-7=target; reason8 m11=span m12-15=A source m16-19=A target m20=edge mask");
    if(change.reasons&48u)
        AnalysisTraceText(incident.detail,"possible gap at displayed source; see subtitle-submit before/after; pixels may be unavailable");
    return incident;
}
} // namespace FramingIncident
