#include "pch.h"
#include "CppUnitTest.h"
#include <vprenderer/OutputIncidentTrace.h>
#include <memory>
#include <string>
#include <vector>
#include <limits>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;
namespace {
std::vector<std::string>* incidentSink=nullptr;
void __cdecl CaptureIncident(const char* line) {if(incidentSink)incidentSink->emplace_back(line?line:"");}
struct Capture {
    std::vector<std::string> lines;
    Capture(){incidentSink=&lines;DebugLog::SetExternalSink(CaptureIncident);}
    ~Capture(){DebugLog::SetExternalSink(nullptr);incidentSink=nullptr;}
    bool Has(const char* text) const {for(const auto& s:lines)if(s.find(text)!=std::string::npos)return true;return false;}
    bool Row(uint64_t output,const char* text) const {
        const auto marker=" output="+std::to_string(output)+" ";
        for(const auto& s:lines)if(s.find("VP incident row:")!=std::string::npos && s.find(marker)!=std::string::npos && s.find(text)!=std::string::npos)return true;
        return false;
    }
    size_t Count(const char* text) const {size_t n=0;for(const auto& s:lines)n+=s.find(text)!=std::string::npos?1:0;return n;}
};
OutputIncidentTrace::Record Output(uint64_t n) {
    OutputIncidentTrace::Record r;
    r.processId=1;r.rendererInstance="renderer-a";r.attemptId=n;r.contextFingerprint=19;r.attemptOutcome=1;
    r.base.output=n;r.base.present.generation=2;r.base.present.presentationEpoch=3;
    r.base.present.sourceSequence=n;r.base.present.selectedSourceSequence=n;r.base.present.submitQpc=static_cast<int64_t>(n*100);
    r.base.outputContract=5;r.base.processingEpoch=4;r.base.qpcHz=1000;r.base.dispatchObserved=true;
    return r;
}
void Peak(OutputIncidentTrace::Record& r,uint64_t source=9,uint64_t packet=100,uint64_t input=100,int field=-2) {
    r.base.dispatch.peakCount=1;r.base.dispatch.peakSources[0]=source;r.base.dispatch.peakSignatures[0]=packet;
    r.base.dispatch.peakInputSignatures[0]=input;r.base.dispatch.peakFields[0]=field;
}
}
namespace VideoProcessorTest {
TEST_CLASS(OutputIncidentTraceTests) {
public:
    TEST_METHOD(EnabledTraceReportsZeroTriggerWindow) {
        Capture captured;auto trace=std::make_unique<OutputIncidentTrace>();
        for(uint64_t i=1;i<=6;++i)trace->Observe(Output(i),(i-1)*1000);
        Assert::AreEqual(size_t(1),captured.Count("VP incident enabled:"));
        Assert::IsTrue(captured.Has("elapsed_ms=5000 final=0 observed_bound_attempts=5 fallback_triggers=0 duplicate_observed_key_triggers=0 accepted=0 merged=0 dropped_quota=0 dropped_busy=0"));
        Assert::IsFalse(captured.Has("VP incident begin:"));
        trace->Flush();
        Assert::IsTrue(captured.Has("elapsed_ms=0 final=1 observed_bound_attempts=1 fallback_triggers=0"));
    }
    TEST_METHOD(FallbackRetainsBoundedBeforeAndAfterAndDrainsIncrementally) {
        Capture captured;auto trace=std::make_unique<OutputIncidentTrace>();
        for(uint64_t i=1;i<=22;++i){auto r=Output(i);r.base.subtitleFallback=i==12;r.floorCueStatus=i==12?2:0;
            r.floorSourceFactFound=i==12;r.floorProofSource=i==12?88:0;trace->Observe(r,i);}
        Assert::IsTrue(captured.Has("VP incident begin:"));
        Assert::IsTrue(captured.Has("first=3 last=21"));
        Assert::IsTrue(captured.Count("VP incident row:")<19); // Rate-limited drain is still in progress.
        trace->Flush();
        Assert::AreEqual(size_t(19),captured.Count("VP incident row:"));
        Assert::AreEqual(size_t(19),captured.Count("VP incident details:"));
        Assert::IsTrue(captured.Row(12,"floor_status=2 floor_fact_found=1"));
        Assert::IsTrue(captured.Row(12,"floor_proof_source=88"));
        Assert::IsTrue(captured.Row(3,"gpu_status=not_sampled"));
    }
    TEST_METHOD(DuplicateNeedsMatchingPacketInputFieldAndContext) {
        Capture captured;auto trace=std::make_unique<OutputIncidentTrace>();
        auto a=Output(1);Peak(a);trace->Observe(a,1);
        auto b=Output(2);Peak(b,9,100,101);trace->Observe(b,2);
        auto c=Output(3);Peak(c,9,100,100,-1);trace->Observe(c,3);
        auto d=Output(4);Peak(d);d.base.processingEpoch=9;trace->Observe(d,4);
        auto e=Output(5);Peak(e);e.base.processingEpoch=9;e.rendererInstance="renderer-b";trace->Observe(e,5);
        trace->Flush();Assert::IsFalse(captured.Has("VP incident begin:"));
    }
    TEST_METHOD(FallbackAndMergedDuplicateAreReportedSeparately) {
        Capture captured;auto trace=std::make_unique<OutputIncidentTrace>();
        auto first=Output(1);Peak(first);trace->Observe(first,1);
        auto fallback=Output(2);fallback.base.subtitleFallback=true;trace->Observe(fallback,2);
        auto again=Output(3);Peak(again);trace->Observe(again,3);
        for(uint64_t i=4;i<=20;++i)trace->Observe(Output(i),i);
        trace->Flush();
        Assert::IsTrue(captured.Has("fallback=1 duplicate_peak_same_observed_key=1"));
        Assert::IsTrue(captured.Has("duplicate_source=9 duplicate_packet=100 duplicate_input=100 duplicate_field=-2"));
        Assert::IsTrue(captured.Has("merged_duplicate=1"));
        Assert::IsTrue(captured.Has("missing_before=8"));
    }
    TEST_METHOD(CachedRepeatDoesNotInventProofOrSplitSameContext) {
        Capture captured;auto trace=std::make_unique<OutputIncidentTrace>();
        auto first=Output(1);first.base.subtitleFallback=true;first.floorCueStatus=2;first.floorSourceFactFound=true;trace->Observe(first,1);
        auto present=first.base.present;present.sourceSequence=3;present.callbackQpc=present.enqueueQpc=present.dequeueQpc=123;
        trace->ObserveCachedRepeat(present,2,2,2);
        for(uint64_t i=3;i<=14;++i)trace->Observe(Output(i),i);
        trace->Flush();
        Assert::IsTrue(captured.Row(2,"cached_display_repeat=1"));
        Assert::IsTrue(captured.Row(2,"context_inherited=1"));
        Assert::IsTrue(captured.Row(2,"floor_status=0 floor_fact_found=0"));
        Assert::IsTrue(captured.Row(2,"dispatch_hook=0"));
        Assert::IsTrue(captured.Row(2,"callback_qpc=0 enqueue_qpc=0 dequeue_qpc=0"));
        Assert::IsTrue(captured.Row(2,"gpu_status=not_sampled"));
        Assert::IsTrue(captured.Has("end=complete"));
    }
    TEST_METHOD(GpuSampleMatchesAndMismatchStaysUnknown) {
        Capture captured;auto trace=std::make_unique<OutputIncidentTrace>();
        auto first=Output(1);first.base.subtitleFallback=true;first.base.gpuRequested=true;trace->Observe(first,1);
        AlphaD3D11FrameGpuTimer::Sample gpu{};gpu.generation=2;gpu.sourceSequence=88;gpu.submissionSerial=1;gpu.milliseconds=7.5;
        trace->ResolveGpu(gpu);gpu.sourceSequence=1;trace->ResolveGpu(gpu);
        for(uint64_t i=2;i<=12;++i)trace->Observe(Output(i),i);
        trace->Flush();Assert::IsTrue(captured.Row(1,"gpu_status=resolved gpu_ms=7.500"));
        Assert::IsTrue(captured.Has("gpu_unmatched=1"));
    }
    TEST_METHOD(UnsubmittedAttemptsInheritOnlyBoundContextAndNeverClaimPresent) {
        Capture captured;auto trace=std::make_unique<OutputIncidentTrace>();
        trace->ObserveUnsubmitted(2,3,10,100,1,4,7,0,1); // no observed context
        trace->ObserveUnsubmitted(2,3,10,100,1,2,8,2,1); // accepted black-clear, identity unbound
        auto first=Output(2);first.base.subtitleFallback=true;trace->Observe(first,2);
        trace->ObserveUnsubmitted(2,3,11,101,3,4,7,0,3);
        trace->ObserveUnsubmitted(2,3,12,102,4,2,8,2,4); // accepted black-clear
        for(uint64_t i=5;i<=15;++i)trace->Observe(Output(i),i);
        trace->Flush();
        Assert::IsTrue(captured.Row(0,"outcome=4 unsubmitted_reason=7 frame_submit_state=0 outcome_scope=attempt_not_display_drop"));
        Assert::IsTrue(captured.Row(0,"outcome=2 unsubmitted_reason=8 frame_submit_state=2"));
        Assert::IsTrue(captured.Row(0,"present_id_known=0 present_id=0"));
        Assert::IsTrue(captured.Row(0,"context_inherited=1"));
        Assert::IsTrue(captured.Row(0,"source=11 source_frame=101 floor=0"));
        Assert::IsTrue(captured.Row(0,"selected=0 selected_packet=0"));
        Assert::IsTrue(captured.Row(0,"gpu_status=not_sampled"));
        Assert::IsTrue(captured.Has("unbound_unsubmitted=2 unbound_accepted_black_clear=1"));
    }
    TEST_METHOD(IncidentsAreCappedAndLossIsReported) {
        Capture captured;auto trace=std::make_unique<OutputIncidentTrace>();
        for(uint64_t i=1;i<=240;++i){auto r=Output(i);r.base.subtitleFallback=(i==1||i==70||i==140||i==210);trace->Observe(r,1);}
        trace->Flush();Assert::AreEqual(size_t(3),captured.Count("VP incident begin:"));
        Assert::IsTrue(captured.Has("quota_dropped=1"));
    }
    TEST_METHOD(MaximumIdentifiersKeepWholeIncidentDetails) {
        Capture captured;auto trace=std::make_unique<OutputIncidentTrace>();
        auto r=Output(1);r.base.subtitleFallback=true;const uint64_t v=(std::numeric_limits<uint64_t>::max)();
        r.rendererInstance="00000000-1111-2222-3333-444444444444";r.attemptId=v;r.contextFingerprint=v;
        r.sourceRendererCreations=v;r.sourceRendererHistoryFlushes=v;r.floorSignature=v;r.selectedSignature=v;
        r.floorProofSource=r.floorProofGeneration=r.floorProofPolicy=r.floorProofContinuity=r.floorProofFormat=v;
        r.floorProofViewport=r.floorProofContract=r.floorProofSourceFrame=r.floorProofCaptureTimestamp=r.floorProofAnalysisDomain=v;
        auto& b=r.base;b.output=v;b.processingEpoch=v;b.displayGeneration=v;b.outputContract=v;b.preFallbackSource=v;
        auto& present=b.present;present.generation=present.presentationEpoch=present.sourceSequence=present.sourceFrameNumber=v;
        present.selectedSourceSequence=present.subtitleSourceSequence=v;
        present.captureTimestamp=present.callbackQpc=present.enqueueQpc=present.dequeueQpc=present.submitQpc=(std::numeric_limits<int64_t>::max)();
        b.swapEndQpc=b.qpcHz=(std::numeric_limits<int64_t>::max)();
        auto& d=r.base.dispatch;d.candidateDetailCount=8;d.peakCount=8;
        for(size_t i=0;i<8;++i){auto& c=d.candidateDetails[i];c.source=c.packetSignature=c.inputSignature=c.mixSignature=v;
            c.field=-2;c.offset=12.34;c.status=DeadlineDispatchTrace::CandidateStatus::Admitted;
            d.peakSources[i]=d.peakSignatures[i]=d.peakInputSignatures[i]=v;d.peakFields[i]=-2;}
        trace->Observe(r,1);trace->Flush();
        Assert::IsTrue(captured.Has("candidate_scope=post_support_filter"));
        Assert::IsTrue(captured.Has("truncated=0"));
        Assert::IsTrue(captured.Has("peak_last_available_ms="));
        for(const auto& line:captured.lines)Assert::IsTrue(line.size()<4095);
    }
};
}
