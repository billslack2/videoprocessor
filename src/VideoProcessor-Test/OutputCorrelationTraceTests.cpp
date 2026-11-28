#include "pch.h"
#include "CppUnitTest.h"
#include <vprenderer/OutputCorrelationTrace.h>
#include <memory>
#include <string>
#include <vector>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace {
std::vector<std::string>* capturedOutputTrace = nullptr;
void __cdecl CaptureOutputTrace(const char* line) {
    if (capturedOutputTrace) capturedOutputTrace->emplace_back(line ? line : "");
}
struct OutputTraceCapture {
    std::vector<std::string> lines;
    OutputTraceCapture() { capturedOutputTrace = &lines; DebugLog::SetExternalSink(CaptureOutputTrace); }
    ~OutputTraceCapture() { DebugLog::SetExternalSink(nullptr); capturedOutputTrace = nullptr; }
    bool Contains(const char* text) const {
        for (const auto& line : lines) if (line.find(text) != std::string::npos) return true;
        return false;
    }
    bool RowContains(uint64_t output, const char* text) const {
        const std::string marker=" output=" + std::to_string(output) + " ";
        for (const auto& line : lines)
            if (line.find("VP output trace row:") != std::string::npos &&
                line.find(marker) != std::string::npos && line.find(text) != std::string::npos) return true;
        return false;
    }
};
OutputCorrelationTrace::Record OutputRecord(uint64_t generation,uint64_t output,uint64_t source) {
    OutputCorrelationTrace::Record record;
    record.present.generation=generation;
    record.present.sourceSequence=source;
    record.present.selectedSourceSequence=source;
    record.present.presentationEpoch=1;
    record.present.submitQpc=static_cast<int64_t>(output*10);
    record.output=output;
    record.qpcHz=1000;
    record.path="test";
    return record;
}
}

namespace VideoProcessorTest {
TEST_CLASS(OutputCorrelationTraceTests) {
public:
    TEST_METHOD(MatchesGpuAndSeparatesSameAndCrossOutputPeakRepeats) {
        OutputTraceCapture captured;
        auto trace=std::make_unique<OutputCorrelationTrace>();
        auto first=OutputRecord(1,1,10);
        first.gpuRequested=true;
        first.dispatchObserved=true;
        first.dispatch.callbackCount=1;
        first.dispatch.peakCount=2;
        first.dispatch.peakSources[0]=10;
        first.dispatch.peakSources[1]=10;
        first.dispatch.candidateTagged=2;
        trace->Observe(first,1);
        auto second=OutputRecord(1,2,11);
        second.gpuRequested=true;
        second.dispatchObserved=true;
        second.dispatch.peakCount=1;
        second.dispatch.peakSources[0]=10;
        second.dispatch.candidateUntagged=1;
        trace->Observe(second,2);
        AlphaD3D11FrameGpuTimer::Sample valid;
        valid.generation=1;valid.submissionSerial=1;valid.sourceSequence=10;valid.milliseconds=7;
        trace->ResolveGpu(valid);
        auto mismatched=valid;mismatched.submissionSerial=2;mismatched.sourceSequence=99;
        trace->ResolveGpu(mismatched);
        trace->Flush();
        trace.reset();
        Assert::IsTrue(captured.Contains("peak_same_source_cross_output_retained=1"));
        Assert::IsTrue(captured.Contains("peak_same_source_same_output_retained=1"));
        Assert::IsTrue(captured.Contains("peak_source_id_field_unknown=1"));
        Assert::IsTrue(captured.Contains("gpu_requested_retained=2 gpu_resolved_retained=1 gpu_unmatched_or_late=1"));
        Assert::IsTrue(captured.Contains("outputs_no_callback_retained=1"));
        Assert::IsTrue(captured.Contains("candidate_tagged_retained=2 candidate_untagged_retained=1"));
        Assert::IsTrue(captured.RowContains(1,"gpu_status=resolved"));
    }

    TEST_METHOD(OverwrittenSlotsDoNotAcceptOldGpuResults) {
        OutputTraceCapture captured;
        auto trace=std::make_unique<OutputCorrelationTrace>();
        for(uint64_t i=1;i<=OutputCorrelationTrace::Capacity+1;++i) {
            auto record=OutputRecord(1,i,i);
            record.gpuRequested=true;
            trace->Observe(record,1);
        }
        AlphaD3D11FrameGpuTimer::Sample old;
        old.generation=1;old.submissionSerial=1;old.sourceSequence=1;
        trace->ResolveGpu(old);
        auto current=old;current.submissionSerial=OutputCorrelationTrace::Capacity+1;
        current.sourceSequence=current.submissionSerial;current.milliseconds=1;
        trace->ResolveGpu(current);
        trace->Flush();
        trace.reset();
        Assert::IsTrue(captured.Contains("outputs=513 retained=512 overwritten=1"));
        Assert::IsTrue(captured.Contains("gpu_requested_retained=512 gpu_resolved_retained=1 gpu_unmatched_or_late=1"));
        Assert::IsTrue(captured.Contains("callback_unavailable_retained=512"));
    }

    TEST_METHOD(ContextResetAndCachedRepeatDoNotInventEvidence) {
        OutputTraceCapture captured;
        auto trace=std::make_unique<OutputCorrelationTrace>();
        auto first=OutputRecord(1,1,10);
        first.cueId=77;first.cueStatus=1;first.dispatchObserved=true;
        first.dispatch.callbackCount=1;first.subtitleFallback=true;
        trace->Observe(first,1);
        trace->Deferred(1,10,OutputCorrelationTrace::DeferReason::RenderFailed);
        trace->Deferred(1,11,OutputCorrelationTrace::DeferReason::SubmitFailed);
        auto next=OutputRecord(2,2,20);
        next.cueId=88;next.cueStatus=1;next.dispatchObserved=true;
        next.dispatch.callbackCount=1;
        trace->Observe(next,2);
        auto repeat=next.present;
        repeat.submitQpc=200;
        repeat.callbackQpc=repeat.enqueueQpc=repeat.dequeueQpc=42;
        trace->ObserveCachedRepeat(repeat,3,3);
        trace->Flush();
        trace.reset();
        Assert::IsTrue(captured.Contains("generation=1 first_source=10 last_source=11 attempts=2"));
        Assert::IsTrue(captured.Contains("render_failed=1 submit_failed=1"));
        Assert::IsTrue(captured.RowContains(3,"current_cue_id=0 current_cue_status=0"));
        Assert::IsTrue(captured.RowContains(3,"repeat=1 fallback=0"));
        Assert::IsTrue(captured.RowContains(3,"dispatch_hook_enabled=0"));
        Assert::IsTrue(captured.RowContains(3,"callback_qpc=0 enqueue_qpc=0 dequeue_qpc=0"));
        Assert::IsTrue(captured.RowContains(3,"gpu_status=not_sampled"));
    }
};
}
