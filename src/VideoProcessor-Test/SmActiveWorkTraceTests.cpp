#include "pch.h"
#include "CppUnitTest.h"
#include <vprenderer/SmActiveWorkTrace.h>
#include <cstdint>
#include <limits>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace {
using Trace = SmActiveWorkTrace;

Trace::Context Context() {
    Trace::Context c{};
    c.generation=1;c.viewport=2;c.processingEpoch=3;c.outputContract=4;
    c.displayGeneration=5;c.sourceFormat=6;c.analysisDomain=7;c.policy=8;c.continuity=9;
    c.targetTransfer=10;c.targetPrimaries=11;c.targetRepresentation=12;c.targetLevels=13;c.targetProfile=14;
    c.subtitleMode=3;c.mixing=true;c.nativeComposition=false;c.peakEnabled=true;
    return c;
}

Trace::Event Event(const Trace::Context& context,uint64_t output,bool repeat,double active) {
    Trace::Event e{};
    e.context=context;e.source=1+(output*2)/5;e.sourceFrame=100+e.source;
    e.floor=output/2;e.selected=e.floor;e.output=output;e.submission=output;
    e.submitQpc=1000000+static_cast<int64_t>(output)*16680;e.qpcHz=1000000;
    e.repeat=repeat;e.activeMs=active;e.preRenderMs=active*0.1;e.renderLockWaitMs=active*0.05;
    e.preparationMs=active*0.2;e.renderMs=active*0.65;e.swapMs=0.25;e.displayBudgetMs=16.68;
    return e;
}
}

namespace Tests {
TEST_CLASS(SmActiveWorkTraceTests) {
public:
    TEST_METHOD(ClassifiesInsertedAndCadenceRepeatsLikeTheOnScreenMetric) {
        Assert::IsFalse(Trace::IsRepeat(false,false));
        Assert::IsTrue(Trace::IsRepeat(true,false));
        Assert::IsTrue(Trace::IsRepeat(false,true));
        Assert::IsTrue(Trace::IsRepeat(true,true));
    }

    TEST_METHOD(EmissionGateLimitsFrequencyAndHandlesRollbackAndFinalDrain) {
        Trace::EmissionGate gate;
        Assert::IsTrue(gate.Allow(100));
        Assert::IsFalse(gate.Allow(100));
        Assert::IsFalse(gate.Allow(100+Trace::EmissionIntervalMs-1));
        Assert::IsTrue(gate.Allow(100+Trace::EmissionIntervalMs));
        // The one shutdown drain must not reset the normal throttle clock.
        Assert::IsTrue(gate.Allow(101+Trace::EmissionIntervalMs,true));
        Assert::IsFalse(gate.Allow(101+Trace::EmissionIntervalMs));
        Assert::IsTrue(gate.Allow(100+2*Trace::EmissionIntervalMs));
        Assert::IsTrue(gate.Allow(5)); // clock rollback starts a fresh interval
        Assert::IsFalse(gate.Allow(5));
        Assert::IsTrue(gate.Allow(5+Trace::EmissionIntervalMs));
    }

    TEST_METHOD(ContextChurnKeepsDrainingBoundedAndCountsLostReports) {
        Trace trace;Trace::EmissionGate gate;auto context=Context();
        size_t emitted=0;Trace::Report report{};
        for(uint64_t i=0;i<121;++i) {
            // A distinct context for every 60-Hz output forces a window close.
            context.viewport=i+1;
            trace.Observe(Event(context,i+1,false,20.0),i*16);
            if(gate.Allow(i*16)) {
                size_t thisDrain=0;
                while(thisDrain<Trace::MaxReportsPerDrain && trace.PopReport(report)) {
                    ++thisDrain;++emitted;
                }
                Assert::IsTrue(thisDrain<=Trace::MaxReportsPerDrain);
            }
        }
        Assert::IsTrue(emitted<=1+1920/Trace::EmissionIntervalMs);
        Assert::IsTrue(trace.ReportDropCount()>0,L"Dropped context reports must be counted");
        trace.Flush();Assert::IsTrue(gate.Allow(1921,true));
        size_t finalDrained=0;while(trace.PopReport(report))++finalDrained;
        Assert::IsTrue(finalDrained<=Trace::ReportCapacity);
    }

    TEST_METHOD(ReportsIndependentNewAndRepeatMaximaForTwentyFourToSixty) {
        Trace trace;const auto context=Context();
        // 48 new sources and 72 repeated outputs over a 2s 24-to-60 sequence.
        // The selected floor advances independently of the incoming-repeat flag.
        for(uint64_t i=0;i<120;++i) {
            const bool fresh=i%5==0 || i%5==2;
            double active=fresh?12.0:1.0;
            if(i==50)active=28.0;
            if(i==80)active=31.0;
            if(i==31)active=17.5;
            auto event=Event(context,i+1,!fresh,active);
            if(i==80) {event.floor=999;event.selected=998;}
            trace.Observe(event,1000+i*16);
        }
        trace.Flush();Trace::Report report{};
        Assert::IsTrue(trace.PopReport(report));
        Assert::AreEqual(uint64_t(48),report.newCount);
        Assert::AreEqual(uint64_t(72),report.reuseCount);
        Assert::AreEqual(uint64_t(48),report.newValidCount);
        Assert::AreEqual(uint64_t(72),report.reuseValidCount);
        Assert::AreEqual(uint64_t(0),report.newInvalidCount);
        Assert::AreEqual(uint64_t(0),report.reuseInvalidCount);
        Assert::AreEqual(611.0,report.newActiveTotalMs,0.00001);
        Assert::AreEqual(88.5,report.reuseActiveTotalMs,0.00001);
        Assert::AreEqual(611.0/48.0,report.newActiveTotalMs/report.newValidCount,0.00001);
        Assert::AreEqual(88.5/72.0,report.reuseActiveTotalMs/report.reuseValidCount,0.00001);
        Assert::AreEqual(uint64_t(2),report.newOverBudget);
        Assert::AreEqual(uint64_t(1),report.reuseOverBudget);
        Assert::IsTrue(report.hasPeakNew && report.hasPeakReuse);
        Assert::AreEqual(31.0,report.peakNew.activeMs,0.00001);
        Assert::AreEqual(uint64_t(81),report.peakNew.output);
        Assert::AreEqual(uint64_t(999),report.peakNew.floor);
        Assert::AreEqual(uint64_t(998),report.peakNew.selected);
        Assert::AreEqual(17.5,report.peakReuse.activeMs,0.00001);
        Assert::AreEqual(uint64_t(32),report.peakReuse.output);
        Assert::IsTrue(report.peakNew.previousGapKnown && report.peakNew.nextGapKnown);
        Assert::AreEqual(16.68,report.peakNew.previousGapMs,0.00001);
        Assert::AreEqual(16.68,report.peakNew.nextGapMs,0.00001);
        Assert::IsFalse(trace.PopReport(report));
    }

    TEST_METHOD(EachContextChangeRetiresThePreviousWindow) {
        for(int changed=0;changed<18;++changed) {
            Trace trace;auto old=Context();auto next=old;
            trace.Observe(Event(old,1,false,30.0),100);
            switch(changed) {
            case 0:++next.generation;break;case 1:++next.viewport;break;
            case 2:++next.processingEpoch;break;case 3:++next.outputContract;break;
            case 4:++next.displayGeneration;break;case 5:++next.sourceFormat;break;
            case 6:++next.analysisDomain;break;case 7:++next.policy;break;
            case 8:++next.continuity;break;case 9:++next.subtitleMode;break;
            case 10:next.nativeComposition=true;break;case 11:next.mixing=false;break;
            case 12:++next.targetTransfer;break;case 13:++next.targetPrimaries;break;
            case 14:++next.targetRepresentation;break;case 15:++next.targetLevels;break;
            case 16:++next.targetProfile;break;case 17:next.peakEnabled=false;break;
            }
            trace.Observe(Event(next,2,false,10.0),120);
            Trace::Report report{};Assert::IsTrue(trace.PopReport(report));
            Assert::AreEqual(30.0,report.peakNew.activeMs,0.00001);
            Assert::AreEqual(uint64_t(1),report.newCount);
            trace.Flush();
            if(next.mixing) {
                Assert::IsTrue(trace.PopReport(report));
                Assert::AreEqual(10.0,report.peakNew.activeMs,0.00001);
                Assert::AreEqual(uint64_t(1),report.newCount);
                Assert::IsFalse(report.peakNew.previousGapKnown);
            }
            Assert::IsFalse(trace.PopReport(report));
        }
    }

    TEST_METHOD(ClockRollbackDoesNotMergeOldAndNewWork) {
        Trace trace;const auto context=Context();
        trace.Observe(Event(context,1,false,28.0),100);
        trace.Observe(Event(context,2,false,11.0),99);
        Trace::Report report{};Assert::IsTrue(trace.PopReport(report));
        Assert::AreEqual(28.0,report.peakNew.activeMs,0.00001);
        trace.Flush();Assert::IsTrue(trace.PopReport(report));
        Assert::AreEqual(11.0,report.peakNew.activeMs,0.00001);
        Assert::IsFalse(report.peakNew.previousGapKnown);
        Assert::IsFalse(trace.PopReport(report));
    }

    TEST_METHOD(BoundedReportQueueCountsDropsInsteadOfOverwritingOldEvidence) {
        Trace trace;auto context=Context();
        for(size_t i=0;i<Trace::ReportCapacity+2;++i) {
            context.generation=static_cast<uint64_t>(i+1);
            trace.Observe(Event(context,static_cast<uint64_t>(i+1),false,20.0+i),100+i);
        }
        trace.Flush();
        Assert::AreEqual(uint64_t(2),trace.ReportDropCount());
        Trace::Report report{};
        for(size_t i=0;i<Trace::ReportCapacity;++i) {
            Assert::IsTrue(trace.PopReport(report));
            Assert::AreEqual(static_cast<uint64_t>(i+1),report.context.generation);
        }
        Assert::IsFalse(trace.PopReport(report));
    }

    TEST_METHOD(UnknownBudgetsAndInvalidTimingsDoNotInventOverrunsOrPeaks) {
        Trace trace;const auto context=Context();
        auto unknownBudget=Event(context,1,false,30.0);unknownBudget.displayBudgetMs=0;
        auto invalid=Event(context,2,true,2.0);
        invalid.activeMs=std::numeric_limits<double>::quiet_NaN();invalid.displayBudgetMs=0;
        auto exactBudget=Event(context,3,false,16.68);
        auto infinite=Event(context,4,true,2.0);
        infinite.activeMs=std::numeric_limits<double>::infinity();
        auto negative=Event(context,5,true,2.0);negative.activeMs=-1.0;
        auto validZero=Event(context,6,true,0.0);
        validZero.displayBudgetMs=std::numeric_limits<double>::infinity();
        trace.Observe(unknownBudget,1);trace.Observe(invalid,2);trace.Observe(exactBudget,3);
        trace.Observe(infinite,4);trace.Observe(negative,5);trace.Observe(validZero,6);trace.Flush();
        Trace::Report report{};Assert::IsTrue(trace.PopReport(report));
        Assert::AreEqual(uint64_t(2),report.newCount);Assert::AreEqual(uint64_t(4),report.reuseCount);
        Assert::AreEqual(uint64_t(2),report.newValidCount);Assert::AreEqual(uint64_t(1),report.reuseValidCount);
        Assert::AreEqual(uint64_t(0),report.newInvalidCount);Assert::AreEqual(uint64_t(3),report.reuseInvalidCount);
        Assert::AreEqual(46.68,report.newActiveTotalMs,0.00001);
        Assert::AreEqual(0.0,report.reuseActiveTotalMs,0.00001);
        Assert::AreEqual(uint64_t(1),report.newBudgetKnown);Assert::AreEqual(uint64_t(0),report.reuseBudgetKnown);
        Assert::AreEqual(uint64_t(0),report.newOverBudget);Assert::AreEqual(uint64_t(0),report.reuseOverBudget);
        Assert::IsTrue(report.hasPeakNew && report.hasPeakReuse);
        Assert::AreEqual(0.0,report.peakReuse.activeMs,0.00001);
    }

    TEST_METHOD(EmptyOrEntirelyInvalidSamplesDoNotInventAPeak) {
        Trace trace;Trace::Report report{};Trace::GpuResult gpu{};
        trace.Flush();Assert::IsFalse(trace.PopReport(report));Assert::IsFalse(trace.PopGpuResult(gpu));
        const auto context=Context();
        auto a=Event(context,1,false,1.0),b=Event(context,2,false,1.0),c=Event(context,3,false,1.0);
        a.activeMs=std::numeric_limits<double>::quiet_NaN();
        b.activeMs=std::numeric_limits<double>::infinity();c.activeMs=-1.0;
        trace.Observe(a,1);trace.Observe(b,2);trace.Observe(c,3);trace.Flush();
        Assert::IsTrue(trace.PopReport(report));
        Assert::AreEqual(uint64_t(3),report.newCount);
        Assert::AreEqual(uint64_t(0),report.newValidCount);
        Assert::AreEqual(uint64_t(3),report.newInvalidCount);
        Assert::AreEqual(uint64_t(0),report.newBudgetKnown);
        Assert::AreEqual(0.0,report.newActiveTotalMs,0.00001);
        Assert::IsFalse(report.hasPeakNew || report.hasPeakReuse);
    }

    TEST_METHOD(CachedSubmissionTracksGapsWithoutInventingWork) {
        Trace trace;const auto context=Context();
        auto first=Event(context,1,false,28.0),third=Event(context,3,false,12.0);
        trace.Observe(first,100);
        const auto cached=Event(context,2,true,0);
        trace.ObserveCachedSubmit(context.generation,context.viewport,cached.output,
            cached.submitQpc,cached.qpcHz,116);
        trace.Observe(third,133);trace.Flush();
        Trace::Report report{};Assert::IsTrue(trace.PopReport(report));
        Assert::AreEqual(uint64_t(2),report.newCount);Assert::AreEqual(uint64_t(0),report.reuseCount);
        Assert::IsTrue(report.peakNew.nextGapKnown);
        Assert::AreEqual(16.68,report.peakNew.nextGapMs,0.00001);
        Assert::AreEqual(uint64_t(0),trace.UnboundCachedCount());
    }

    TEST_METHOD(CachedOnlyOutputsCloseAStaleWorkWindowWithoutNewSourceWork) {
        Trace trace;const auto context=Context();
        auto slow=Event(context,1,false,28.0);trace.Observe(slow,1000);
        Trace::Report report{};
        for(uint64_t i=1;i<=140;++i) {
            const auto cached=Event(context,i+1,true,0);
            trace.ObserveCachedSubmit(context.generation,context.viewport,cached.output,
                cached.submitQpc,cached.qpcHz,1000+i*17);
        }
        Assert::IsTrue(trace.PopReport(report),L"A cached-only period left the slow-source window open");
        Assert::AreEqual(uint64_t(1),report.newCount);
        Assert::AreEqual(uint64_t(0),report.reuseCount);
        Assert::AreEqual(28.0,report.peakNew.activeMs,0.00001);
        Assert::IsTrue(report.peakNew.nextGapKnown);
        Assert::AreEqual(16.68,report.peakNew.nextGapMs,0.00001);
        Assert::IsFalse(trace.PopReport(report));
    }

    TEST_METHOD(WrongContextCachedSubmissionNeverSuppliesGapEvidence) {
        Trace trace;const auto context=Context();
        trace.Observe(Event(context,1,false,28.0),100);
        const auto cached=Event(context,2,true,0);
        trace.ObserveCachedSubmit(context.generation+1,context.viewport,cached.output,
            cached.submitQpc,cached.qpcHz,116);
        trace.Observe(Event(context,3,false,12.0),133);trace.Flush();
        Trace::Report report{};Assert::IsTrue(trace.PopReport(report));
        Assert::AreEqual(uint64_t(1),trace.UnboundCachedCount());
        Assert::IsFalse(report.peakNew.nextGapKnown);
        Assert::AreEqual(uint64_t(2),report.newCount);Assert::AreEqual(uint64_t(0),report.reuseCount);
    }

    TEST_METHOD(MissingOutputOrReversedQpcDoesNotInventAValidGap) {
        Trace trace;const auto context=Context();
        trace.Observe(Event(context,1,false,10.0),100);
        auto peak=Event(context,3,false,30.0);
        trace.Observe(peak,130); // output 2 was not observed
        auto next=Event(context,4,true,1.0);
        next.submitQpc=peak.submitQpc-1; // cannot measure a backwards clock
        trace.Observe(next,146);trace.Flush();
        Trace::Report report{};Assert::IsTrue(trace.PopReport(report));
        Assert::AreEqual(uint64_t(3),report.peakNew.output);
        Assert::IsFalse(report.peakNew.previousGapKnown);
        Assert::IsFalse(report.peakNew.nextGapKnown);
    }

    TEST_METHOD(GpuSamplesRequireExactGenerationSourceAndSubmission) {
        Trace trace;auto context=Context();
        auto peak=Event(context,1,false,28.0);peak.gpuRequested=true;
        trace.Observe(peak,100);
        Trace::GpuSample sample{};sample.generation=context.generation;
        sample.source=peak.source+1;sample.submission=peak.submission;sample.totalMs=23.0;
        trace.ResolveGpu(sample);
        ++context.viewport;trace.Observe(Event(context,2,false,10.0),120);
        Trace::Report report{};Assert::IsTrue(trace.PopReport(report));
        Assert::IsTrue(report.peakNew.gpuStatus==Trace::GpuStatus::Pending);
        Trace::GpuResult result{};Assert::IsFalse(trace.PopGpuResult(result));
        sample.source=peak.source;sample.generation=peak.context.generation+1;
        trace.ResolveGpu(sample);Assert::IsFalse(trace.PopGpuResult(result));
        sample.generation=peak.context.generation;sample.submission=peak.submission+1;
        trace.ResolveGpu(sample);Assert::IsFalse(trace.PopGpuResult(result));
        sample.submission=peak.submission;trace.ResolveGpu(sample);
        Assert::IsTrue(trace.PopGpuResult(result));
        Assert::IsTrue(result.status==Trace::GpuStatus::Resolved);
        Assert::AreEqual(peak.source,result.event.source);
        Assert::AreEqual(peak.submission,result.event.submission);
        Assert::AreEqual(23.0,result.gpu.totalMs,0.00001);
        trace.ResolveGpu(sample);Assert::IsFalse(trace.PopGpuResult(result));
    }

    TEST_METHOD(PreviouslyResolvedGpuAttachesToThePeakWithoutExtraResult) {
        Trace trace;const auto context=Context();
        auto peak=Event(context,1,false,28.0);peak.gpuRequested=true;
        Trace::GpuSample sample{};sample.generation=context.generation;sample.source=peak.source;
        sample.submission=peak.submission;sample.totalMs=11.0;trace.ResolveGpu(sample);
        trace.Observe(peak,100);trace.Flush();
        Trace::Report report{};Assert::IsTrue(trace.PopReport(report));
        Assert::IsTrue(report.peakNew.gpuStatus==Trace::GpuStatus::Resolved);
        Assert::AreEqual(11.0,report.peakNew.gpu.totalMs,0.00001);
        Trace::GpuResult result{};Assert::IsFalse(trace.PopGpuResult(result));
    }

    TEST_METHOD(UnrequestedGpuSampleCannotMakeAReportedFrameLookMeasured) {
        Trace trace;const auto context=Context();
        auto peak=Event(context,1,false,28.0);
        Trace::GpuSample sample{};sample.generation=context.generation;sample.source=peak.source;
        sample.submission=peak.submission;sample.totalMs=11.0;trace.ResolveGpu(sample);
        trace.Observe(peak,100);trace.Flush();
        Trace::Report report{};Assert::IsTrue(trace.PopReport(report));
        Assert::IsTrue(report.peakNew.gpuStatus==Trace::GpuStatus::NotRequested);
        Trace::GpuResult result{};Assert::IsFalse(trace.PopGpuResult(result));
    }

    TEST_METHOD(WrappedGpuSampleSlotNeverSuppliesAnotherSubmission) {
        Trace trace;auto context=Context();
        auto peak=Event(context,1,false,28.0);peak.gpuRequested=true;
        Trace::GpuSample first{};first.generation=context.generation;first.source=peak.source;
        first.submission=peak.submission;first.totalMs=11.0;trace.ResolveGpu(first);
        auto newer=first;newer.submission+=Trace::GpuSampleCapacity;newer.totalMs=99.0;
        trace.ResolveGpu(newer);
        trace.Observe(peak,100);++context.viewport;
        trace.Observe(Event(context,2,false,1.0),120);
        Trace::Report report{};Assert::IsTrue(trace.PopReport(report));
        Assert::IsTrue(report.peakNew.gpuStatus==Trace::GpuStatus::Pending);
        trace.Flush();Trace::GpuResult result{};Assert::IsTrue(trace.PopGpuResult(result));
        Assert::IsTrue(result.status==Trace::GpuStatus::Unavailable);
        Assert::AreEqual(peak.submission,result.event.submission);
    }

    TEST_METHOD(PendingGpuCapacityEvictsOldestAndFlushMarksUnknown) {
        Trace trace;auto context=Context();Trace::Report report{};
        for(size_t i=0;i<Trace::PendingCapacity+1;++i) {
            context.generation=static_cast<uint64_t>(i+1);
            auto event=Event(context,static_cast<uint64_t>(i+1),false,28.0);
            event.gpuRequested=true;trace.Observe(event,100+i);
            while(trace.PopReport(report)) {}
        }
        // Force the last requested event to close while keeping the trace alive.
        ++context.generation;trace.Observe(Event(context,Trace::PendingCapacity+2,false,1.0),200);
        while(trace.PopReport(report)) {}
        Assert::AreEqual(uint64_t(1),trace.PendingEvictedCount());
        Trace::GpuResult result{};Assert::IsTrue(trace.PopGpuResult(result));
        Assert::IsTrue(result.status==Trace::GpuStatus::Evicted);
        Assert::AreEqual(uint64_t(1),result.event.context.generation);
        trace.Flush();size_t unavailable=0;
        while(trace.PopGpuResult(result)) {
            Assert::IsTrue(result.status==Trace::GpuStatus::Unavailable);++unavailable;
        }
        Assert::AreEqual(Trace::PendingCapacity,unavailable);
        Assert::AreEqual(uint64_t(0),trace.GpuResultDropCount());
    }

    TEST_METHOD(BoundedGpuResultQueueCountsDroppedLateReports) {
        Trace trace;auto context=Context();Trace::Report report{};
        const size_t pendingWindows=Trace::PendingCapacity+Trace::GpuResultCapacity+2;
        for(size_t i=0;i<pendingWindows;++i) {
            context.generation=static_cast<uint64_t>(i+1);
            auto event=Event(context,static_cast<uint64_t>(i+1),false,28.0);
            event.gpuRequested=true;trace.Observe(event,100+i);
            while(trace.PopReport(report)) {}
        }
        ++context.generation;trace.Observe(Event(context,pendingWindows+1,false,1.0),200);
        while(trace.PopReport(report)) {}
        Assert::AreEqual(uint64_t(Trace::GpuResultCapacity+2),trace.PendingEvictedCount());
        Assert::AreEqual(uint64_t(2),trace.GpuResultDropCount());
        Trace::GpuResult result{};
        for(size_t i=0;i<Trace::GpuResultCapacity;++i) {
            Assert::IsTrue(trace.PopGpuResult(result));
            Assert::IsTrue(result.status==Trace::GpuStatus::Evicted);
            Assert::AreEqual(static_cast<uint64_t>(i+1),result.event.context.generation);
        }
        Assert::IsFalse(trace.PopGpuResult(result));
    }
};
}
