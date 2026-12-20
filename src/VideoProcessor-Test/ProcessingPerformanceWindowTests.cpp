#include "pch.h"
#include "CppUnitTest.h"
#include <vprenderer/ProcessingPerformanceWindow.h>
#include <limits>
using namespace Microsoft::VisualStudio::CppUnitTestFramework;
namespace Tests {
TEST_CLASS(ProcessingPerformanceWindowTests) {
public:
    TEST_METHOD(SourcePreparationAndRepeatedDrawsKeepIndependentDenominators) {
        ProcessingPerformanceWindow meter;const ProcessingPerformanceWindow::Context context{1,2,3};
        // Two seconds of 24 Hz sources on a 60 Hz output. Only real preparation
        // calls enter that mean; 72 cheap repeats cannot dilute their cost.
        for(uint64_t output=0;output<120;++output) {
            const bool fresh=output%5==0 || output%5==2;
            const uint64_t tick=output*2000/120;
            if(fresh)meter.RecordPreparation(context,tick,output==0?10.0:2.0,1.0);
            meter.RecordDraw(context,tick,!fresh,fresh?12.0:0.5,fresh?4.0:0.25);
        }
        Assert::IsFalse(meter.Snapshot(1999).available);
        meter.PublishIfDue(2000);const auto value=meter.Snapshot(2000);
        Assert::IsTrue(value.available);Assert::AreEqual(uint64_t(2000),value.windowMilliseconds);
        Assert::AreEqual(uint64_t(48),value.preparationCalls);
        Assert::AreEqual(uint64_t(48),value.sourceDraws);Assert::AreEqual(uint64_t(72),value.reusedDraws);
        Assert::IsTrue(value.preparation.splitAvailable && value.sourceDraw.splitAvailable &&
            value.reusedDraw.splitAvailable);
        Assert::AreEqual(1.0,value.preparation.cpuAverageMs);
        Assert::AreEqual(4.0,value.sourceDraw.cpuAverageMs);
        Assert::AreEqual(8.0,value.sourceDraw.waitAverageMs);
        Assert::AreEqual(0.25,value.reusedDraw.cpuAverageMs);
        Assert::AreEqual(0.25,value.reusedDraw.waitAverageMs);
        Assert::AreEqual(104.0/48.0,value.preparation.wall.average,0.000001);
        Assert::AreEqual(10.0,value.preparation.wall.peak);Assert::AreEqual(12.0,value.sourceDraw.wall.average);
        Assert::AreEqual(0.5,value.reusedDraw.wall.average);Assert::AreEqual(0.5,value.reusedDraw.wall.peak);
    }
    TEST_METHOD(ThreadTicksAreAggregatedBeforeComputingWait) {
        ProcessingPerformanceWindow meter;const ProcessingPerformanceWindow::Context context{1,2,3};
        using Cpu=ProcessingPerformanceWindow::ThreadCpu;
        Assert::AreEqual(15.625,Cpu{156250}.Since(Cpu{0}));
        Assert::AreEqual(-1.0,Cpu{10}.Since(Cpu{12}));
        Assert::AreEqual(-1.0,Cpu{42}.Since(Cpu{}));
        Assert::AreEqual(-1.0,Cpu::Sum(-1.0,5.0));
        Assert::AreEqual(5.0,Cpu::Sum(3.0,2.0));
        meter.RecordDraw(context,0,false,10.0,15.625);
        meter.RecordDraw(context,50,false,10.0,0.0);
        meter.RecordPreparation(context,100,1.0,15.625);
        meter.RecordDraw(context,150,true,5.0,1.0);
        meter.RecordDraw(context,2000,true,5.0,-1.0);
        const auto value=meter.Snapshot(2000);
        Assert::IsTrue(value.sourceDraw.splitAvailable);
        Assert::AreEqual(7.8125,value.sourceDraw.cpuAverageMs);
        Assert::AreEqual(2.1875,value.sourceDraw.waitAverageMs);
        Assert::IsFalse(value.preparation.splitAvailable);
        Assert::IsFalse(value.reusedDraw.splitAvailable);
        Assert::AreEqual(5.0,value.reusedDraw.wall.average);
        Assert::AreEqual(1.0,value.preparation.wall.peak);
    }
    TEST_METHOD(ContextChangesAndAgeNeverExposePreviousModeCosts) {
        for(int changed=0;changed<3;++changed) {
            ProcessingPerformanceWindow meter;ProcessingPerformanceWindow::Context context{1,2,3};
            meter.RecordPreparation(context,100,90,0.0);meter.RecordDraw(context,2100,false,20,0.0);
            Assert::IsTrue(meter.Snapshot(2100).available);
            if(changed==0)++context.generation;if(changed==1)++context.processingEpoch;if(changed==2)++context.mode;
            meter.RecordDraw(context,2101,true,1,0.0);
            Assert::IsFalse(meter.Snapshot(2101).available);
            meter.PublishIfDue(4101);const auto next=meter.Snapshot(4101);
            Assert::IsTrue(next.available);Assert::AreEqual(uint64_t(0),next.preparationCalls);
            Assert::AreEqual(uint64_t(0),next.sourceDraws);Assert::AreEqual(uint64_t(1),next.reusedDraws);
            Assert::AreEqual(1.0,next.reusedDraw.wall.average);
            Assert::IsTrue(meter.Snapshot(8101).available);Assert::IsFalse(meter.Snapshot(8102).available);
            Assert::IsFalse(meter.Snapshot(4100).available);
        }
    }
    TEST_METHOD(PreparationWithoutSuccessfulSubmissionAndZeroCostStayTruthful) {
        ProcessingPerformanceWindow meter;const ProcessingPerformanceWindow::Context context{1,1,1};
        meter.RecordPreparation(context,0,0,0.0);meter.RecordPreparation(context,2000,4,0.0);
        const auto value=meter.Snapshot(2000);
        Assert::IsTrue(value.available);Assert::AreEqual(uint64_t(2),value.preparationCalls);
        Assert::AreEqual(2.0,value.preparation.wall.average);Assert::AreEqual(4.0,value.preparation.wall.peak);
        Assert::AreEqual(uint64_t(0),value.sourceDraws);Assert::AreEqual(uint64_t(0),value.reusedDraws);
    }
    TEST_METHOD(PublicationWindowsDoNotCarryPriorPeaksOrInvalidDurations) {
        ProcessingPerformanceWindow meter;const ProcessingPerformanceWindow::Context context{1,1,1};
        meter.RecordDraw(context,0,false,100,0.0);meter.PublishIfDue(2000);
        meter.RecordDraw(context,2001,false,3,0.0);meter.RecordDraw(context,2002,true,0,0.0);
        meter.RecordPreparation(context,2003,std::numeric_limits<double>::quiet_NaN(),0.0);
        meter.RecordPreparation(context,2004,std::numeric_limits<double>::infinity(),0.0);
        meter.RecordPreparation(context,2005,-1,0.0);
        meter.PublishIfDue(4000);const auto value=meter.Snapshot(4000);
        Assert::AreEqual(uint64_t(0),value.preparationCalls);Assert::AreEqual(uint64_t(1),value.sourceDraws);
        Assert::AreEqual(3.0,value.sourceDraw.wall.peak);Assert::AreEqual(0.0,value.reusedDraw.wall.average);
        Assert::AreEqual(uint64_t(1),value.reusedDraws);
        meter.RecordDraw(context,3,false,8,0.0);Assert::IsFalse(meter.Snapshot(4000).available);
    }
};
}
