#include "pch.h"
#include "CppUnitTest.h"

#include <vprenderer/AlphaPresentationTelemetry.h>
#include <vprenderer/SwapchainOutputProbe.h>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests
{
	TEST_CLASS(AlphaPresentationTelemetryTests)
	{
	public:
		TEST_METHOD(ScreenClockRequiresAUniqueActiveSource)
		{
			DISPLAYCONFIG_PATH_INFO paths[3]{};
			paths[1].sourceInfo.id=1;
			paths[2].sourceInfo.id=1;
			using SwapchainOutputProbe::UniqueSourceId;
			Assert::IsTrue(UniqueSourceId(paths,1,0)==0 && UniqueSourceId(paths,2,1)==1);
			Assert::IsTrue(UniqueSourceId(paths,2,2)==UINT32_MAX && UniqueSourceId(nullptr,1,0)==UINT32_MAX);
			Assert::IsTrue(UniqueSourceId(paths,3,1)==UINT32_MAX); // cloned
			paths[2].sourceInfo.adapterId.LowPart=7;
			Assert::IsTrue(UniqueSourceId(paths,3,1)==UINT32_MAX); // same ID, different GPU
		}

		static AlphaPresentationRecord Record(
			uint64_t sequence, uint64_t generation = 1)
		{
			AlphaPresentationRecord record;
			record.generation = generation;
			record.sourceSequence = sequence;
			record.presentId = static_cast<uint32_t>(sequence);
			return record;
		}

		static AlphaDxgiPresentationSample Sample(
			uint32_t count, int64_t qpc, uint64_t generation = 1)
		{
			AlphaDxgiPresentationSample sample;
			sample.generation = generation;
			sample.timingStatus = AlphaPresentationTimingStatus::Available;
			sample.available = true;
			sample.presentCount = count;
			sample.presentRefreshCount = count;
			sample.syncRefreshCount = count;
			sample.syncQpc = qpc;
			sample.qpcFrequency = 1000;
			return sample;
		}

        TEST_METHOD(DelayEstimateUsesCaptureOfSelectedPixelsAndTargetPeriod)
        {
            AlphaOsdDelayEstimate estimate;
            auto record = Record(7);
            record.captureTimestamp = 2040000; // Incoming PTS differs from the selected picture.
            record.selectedCaptureTimestamp = 2000000;
            record.swapEndQpc = 10000000;
            estimate.Submitted(record, 1000000, 59.94, 3, 1, 2);
            double lead = 0.0, total = 0.0;
            Assert::IsTrue(estimate.DelayAt(2080000, 1000000, 10010000, 10010000, lead, total));
            Assert::AreEqual(500.0 / 59.94, lead, 0.001);
            Assert::AreEqual(70.0 + lead, total, 0.001);

            // Repeat the exact same captured picture one refresh later on a 120 Hz output.
            record.cadenceRepeat = true;
            record.swapEndQpc += 16683;
            estimate.Submitted(record, 1000000, 120.0, 3, 2, 3);
            Assert::IsTrue(estimate.DelayAt(2096683, 1000000, 10026683, 10026683, lead, total));
            Assert::AreEqual(500.0 / 120.0, lead, 0.001);
            Assert::AreEqual(86.683 + lead, total, 0.001);
        }

        TEST_METHOD(DelayEstimateGrowsOnBurstsDrainsAndResetsOnOutputOrSourceChange)
        {
            AlphaOsdDelayEstimate estimate;
            auto record = Record(1);
            record.selectedCaptureTimestamp = 1;
            record.swapEndQpc = 1000000;
            auto submit = [&](int ticks, uint64_t revision, uintptr_t monitor, double hz = 50.0) {
                record.swapEndQpc += ticks;
                estimate.Submitted(record, 1000000, hz, 3, revision, monitor);
                return estimate.presentMs;
            };
            Assert::AreEqual(10.0, submit(0, 1, 2));
            Assert::AreEqual(29.0, submit(1000, 1, 2));
            Assert::AreEqual(48.0, submit(1000, 1, 2));
            Assert::AreEqual(60.0, submit(1000, 1, 2));
            Assert::AreEqual(60.0, submit(20000, 1, 2));
            Assert::AreEqual(10.0, submit(90000, 1, 2));
            Assert::AreEqual(29.0, submit(1000, 1, 2));
            ++record.generation;
            Assert::AreEqual(10.0, submit(1000, 1, 2));
            Assert::AreEqual(10.0, submit(1000, 1, 3));
            Assert::AreEqual(10.0, submit(1000, 2, 3));
            Assert::AreEqual(5.0, submit(1000, 2, 3, 100.0));
        }

        TEST_METHOD(WaitableDelayCountsOutstandingPresentsOnceAndKeepsSelectedCapture)
        {
            for (double rate : { 24000.0/1001, 50.0, 60000.0/1001, 120.0 }) {
                for (unsigned depth : { 1u, 2u, 3u, 5u }) {
                    AlphaOsdDelayEstimate estimate;
                    auto record=Record(90);
                    record.selectedSourceSequence=87;
                    record.selectedCaptureTimestamp=1000000;
                    record.captureTimestamp=1090000;
                    const double period=1000.0/rate;
                    const int64_t ticks=static_cast<int64_t>(period*1000.0+0.5);
                    const int64_t work=ticks/5;
                    for (int i=0;i<8;++i) {
                        const int64_t ready=2000000+i*ticks;
                        record.submitQpc=ready+work-200;
                        record.swapEndQpc=ready+work;
                        estimate.Submitted(record,1000000,rate,depth,3,7,ready,period*0.8,5);
                        Assert::IsTrue(estimate.slotEstimate==(i>0));
                        double lead=0,total=0;
                        Assert::IsTrue(estimate.DelayAt(1091000,1000000,record.swapEndQpc+1000,
                            record.swapEndQpc+1000,lead,total));
                        Assert::AreEqual(i==0 ? period/2 : depth*period-work*0.001,lead,0.001);
                        Assert::AreEqual(90.0+lead,total,0.001);
                        Assert::IsTrue(estimate.submission.selectedSource==87);
                    }
                }
            }
        }

        TEST_METHOD(OsdCountNeedsFreshConsistentPresentIdsAndNeverAddsAFrameUnconditionally)
        {
            AlphaOsdDelayEstimate e;
            auto r=Record(100);
            r.selectedCaptureTimestamp=1;
            r.swapEndQpc=1000000;
            const auto submit=[&](uint32_t count, double cost=0.002, uint64_t epoch=1) {
                ++r.presentId;
                r.swapEndQpc+=20000;
                r.submitQpc=r.swapEndQpc-100;
                e.Submitted(r,1000000,50.0,3,2,7,r.swapEndQpc-5000,15.0,epoch);
                if (e.NeedsCount()) e.ObserveCount(count ? r.presentId-count : 0,cost);
            };
            const auto run=[&](unsigned n, unsigned count) { while(n--) submit(count); };
            run(2,4);
            Assert::AreEqual(55.0,e.presentMs);
            Assert::AreEqual(0u,e.pending);
            run(13,4);
            Assert::AreEqual(75.0,e.presentMs);
            Assert::AreEqual(4u,e.pending);
            run(12,4);
            Assert::AreEqual(75.0,e.presentMs);
            submit(3);
            Assert::AreEqual(0u,e.pending);
            Assert::AreEqual(55.0,e.presentMs);
            run(13,3);
            Assert::AreEqual(3u,e.pending);
            Assert::AreEqual(55.0,e.presentMs);
            run(26,6);
            Assert::AreEqual(0u,e.pending);
            run(26,4);
            Assert::AreEqual(4u,e.pending);
            run(13,0);
            Assert::AreEqual(0u,e.pending);
            run(26,4);
            Assert::AreEqual(4u,e.pending);
            ++r.presentId;
            submit(4);
            Assert::AreEqual(0u,e.pending);
            run(26,4);
            Assert::AreEqual(4u,e.pending);
            submit(4,0.002,2);
            Assert::IsFalse(e.slotEstimate);
            Assert::AreEqual(0u,e.pending);
            submit(4,0.7,2);
            Assert::IsTrue(e.probeDisabled);
            for (unsigned i=0;i<80;++i) submit(4,0.002,2);
            Assert::AreEqual(0u,e.pending);
            Assert::AreEqual(55.0,e.presentMs);
            submit(4);
            Assert::IsFalse(e.probeDisabled);
            run(15,4);
            Assert::AreEqual(4u,e.pending);
            for (unsigned i=0;i<51;++i) {
                ++r.presentId;
                r.swapEndQpc+=20000;
                r.submitQpc=r.swapEndQpc-100;
                e.Submitted(r,1000000,50.0,3,2,7,r.swapEndQpc-5000,15.0,1);
            }
            Assert::AreEqual(0u,e.pending);
            Assert::AreEqual(55.0,e.presentMs);
        }

        TEST_METHOD(WaitableDelayNeedsRealPressureAndRejectsStaleOrReplacedSlots)
        {
            AlphaOsdDelayEstimate estimate;
            auto record=Record(1);
            record.selectedCaptureTimestamp=0;
            record.swapEndQpc=1000000;
            const auto submit=[&](double wait=15.0,int64_t work=5000,int64_t elapsed=20000,
                uint64_t epoch=1,unsigned depth=3,uintptr_t monitor=7,uint64_t revision=2,double rate=50.0) {
                record.swapEndQpc+=elapsed;
                record.submitQpc=record.swapEndQpc-400;
                estimate.Submitted(record,1000000,rate,depth,revision,monitor,
                    record.swapEndQpc-work,wait,epoch);
                return estimate.slotEstimate;
            };
            for (int i=0;i<8;++i) Assert::IsFalse(submit(0.01));
            Assert::AreEqual(10.0,estimate.presentMs);
            Assert::IsFalse(submit());
            Assert::IsTrue(submit());
            Assert::AreEqual(55.0,estimate.presentMs);
            Assert::IsFalse(submit(0.0,5000,100000)); // drained
            Assert::AreEqual(10.0,estimate.presentMs);
            Assert::IsFalse(submit());
            Assert::IsFalse(submit(15,100)); // slot timestamp after submit
            Assert::IsFalse(submit());
            Assert::IsFalse(submit(15,22000)); // work exceeded a period
            Assert::IsFalse(submit());
            Assert::IsFalse(submit(15,5000,34000)); // irregular vacancy
            Assert::IsFalse(submit(15,5000,20000,2));
            Assert::IsTrue(submit(15,5000,20000,2));
            Assert::IsFalse(submit(15,5000,20000,2,2));
            Assert::IsFalse(submit(15,5000,20000,2,2,8));
            Assert::IsFalse(submit(15,5000,20000,2,2,8,4));
            Assert::IsFalse(submit(15,5000,20000,2,2,8,4,60));
            ++record.generation;
            Assert::IsFalse(submit());
            Assert::IsTrue(submit());
            record.frameStatsDisjoint=true;
            Assert::IsFalse(submit());
            Assert::AreEqual(10.0,estimate.presentMs);
            record.frameStatsDisjoint=false;
            Assert::IsFalse(submit());
            Assert::IsFalse(submit(30.0));
            Assert::IsFalse(submit());
            Assert::IsFalse(submit(15,5000,20000,1,0));
            Assert::IsFalse(submit(15,5000,20000,1,0));
            Assert::IsFalse(submit());
            Assert::IsFalse(submit(15,5000,300000)); // stale estimate
        }

        TEST_METHOD(DelayEstimateRequiresFreshSubmissionSelectedCaptureAndTarget)
        {
            AlphaOsdDelayEstimate estimate;
            auto record = Record(1);
            record.selectedCaptureTimestamp = 5000;
            record.swapEndQpc = 1000000;
            double lead = 0, total = 0;
            estimate.Submitted(record, 1000000, 60, 3, 1, 2);
            Assert::IsFalse(estimate.DelayAt(6000, 1000000, 1250001, 1250001, lead, total));
            Assert::IsFalse(estimate.DelayAt(6000, 1000000, 1000000, 1002001, lead, total));
            Assert::IsFalse(estimate.DelayAt(4000, 1000000, 1000000, 1000000, lead, total));
            for (const double hz : {0.0, 501.0}) {
                estimate.Submitted(record, 1000000, hz, 3, 1, 2);
                Assert::IsFalse(estimate.DelayAt(6000, 1000000, 1000000, 1000000, lead, total));
            }
            estimate.Submitted(record, 1000000, 60, 3, 1, 0);
            Assert::IsFalse(estimate.DelayAt(6000, 1000000, 1000000, 1000000, lead, total));
            record.selectedCaptureTimestamp = -1;
            estimate.Submitted(record, 1000000, 60, 3, 1, 2);
            Assert::IsFalse(estimate.DelayAt(6000, 1000000, 1000000, 1000000, lead, total));
        }

        TEST_METHOD(WindowedStatisticsRequireOneIdentifiedActiveTarget)
        {
            using namespace SwapchainOutputProbe;
            Assert::IsTrue(HasTargetStatistics(StatisticsScope(true, 1, false, false)));
            Assert::IsFalse(HasTargetStatistics(StatisticsScope(true, 2, false, false)));
            Assert::IsTrue(HasTargetStatistics(StatisticsScope(true, 2, false, true)));
            Assert::IsFalse(HasTargetStatistics(StatisticsScope(true, 2, true, true)));
            Assert::IsFalse(HasTargetStatistics(StatisticsScope(false, 1, false, true)));
            Assert::IsFalse(HasTargetStatistics(StatisticsScope(true, 0, false, false)));
        }

        TEST_METHOD(FilteredClockExpiresDisplayedTimingAndKeepsNewSubmissions)
        {
            AlphaPresentationTelemetry telemetry;
            for (uint32_t i = 1; i <= 90; ++i) {
                auto record = Record(i);
                record.selectedCaptureTimestamp = i;
                record.submitQpc = record.swapEndQpc = i * 40 - 1;
                telemetry.RecordSubmission(record);
                telemetry.Observe(Sample(i, i * 40));
            }
            Assert::IsTrue(telemetry.DisplayedFrame().displayQpc > 0);
            AlphaDxgiPresentationSample filtered;
            filtered.generation = 1;
            filtered.qpcFrequency = 1000;
            filtered.expectedDisplayHz = 25;
            filtered.timingStatus = AlphaPresentationTimingStatus::UnverifiedOutput;
            telemetry.RecordSubmission(Record(91));
            telemetry.Observe(filtered);
            const auto snapshot = telemetry.Snapshot();
            Assert::IsTrue(snapshot.evidence == AlphaPresentationEvidence::Unavailable);
            Assert::IsTrue(snapshot.timingStatus == AlphaPresentationTimingStatus::UnverifiedOutput);
            Assert::AreEqual(0.0, snapshot.observedDisplayHz);
            Assert::IsTrue(snapshot.sourceToPresentDebt == -1);
            Assert::IsTrue(telemetry.DisplayedFrame().displayQpc == 0);
            Assert::IsTrue(snapshot.lastSubmittedSequence == 91);
            telemetry.RecordSubmission(Record(92));
            telemetry.Observe(Sample(92, 3680));
            Assert::IsTrue(telemetry.Snapshot().evidence == AlphaPresentationEvidence::Warming);
        }

		TEST_METHOD(OsdRateIsAvailableBeforeStableEvidenceAndResetsOnDisjoint)
		{
			AlphaPresentationTelemetry telemetry;
			telemetry.Observe(Sample(1, 1000));
			telemetry.Observe(Sample(2, 1040));
			Assert::AreEqual(25.0, telemetry.Snapshot().observedDisplayHz, 0.001);
			Assert::AreEqual(0.0, telemetry.Snapshot().measuredDisplayHz);
			Assert::IsTrue(telemetry.Snapshot().evidence == AlphaPresentationEvidence::Warming);
			auto disjoint = Sample(3, 1080);
			disjoint.disjoint = true;
			telemetry.Observe(disjoint);
			Assert::AreEqual(0.0, telemetry.Snapshot().observedDisplayHz);
		}
		static AlphaDxgiPresentationSample Flip(uint32_t id, uint32_t refresh, int64_t qpc)
		{
			auto sample = Sample(id, qpc);
			sample.qpcFrequency = 10000000;
			sample.syncRefreshCount = sample.presentRefreshCount = refresh;
			sample.expectedDisplayHz = 60.0;
			return sample;
		}

		static void Warm(AlphaPresentationTelemetry& telemetry, const AlphaDxgiPresentationSample& last)
		{
			for (uint32_t back = 19; back > 0; --back)
				telemetry.Observe(Flip(last.presentCount - back, last.syncRefreshCount - back,
					last.syncQpc - 166667LL * back));
			telemetry.Observe(last);
		}

		TEST_METHOD(OnlyAdjacentVerifiedPresentsGiveDisplayIntervals)
		{
			AlphaPresentationTelemetry telemetry;
			Warm(telemetry, Flip(40, 100, 10000000));
			auto present = [&](uint32_t id, uint32_t refresh, int64_t qpc) {
				auto record = Record(id);
				record.selectedSourceSequence = id + 100;
				record.selectedCaptureTimestamp = id;
				record.submitQpc = qpc - 20000;
				record.swapEndQpc = qpc - 10000;
				telemetry.RecordSubmission(record);
				telemetry.Observe(Flip(id, refresh, qpc));
				return telemetry.DisplayedFrame();
			};
			const auto first = present(41,101,10166667);
			const auto second = present(42,103,10500001);
			Assert::AreEqual<uint64_t>(141,first.selectedSource);
			Assert::AreEqual(2u,second.RefreshesSince(first,10500002));
			Assert::AreEqual(0u,second.RefreshesSince(first,10500000)); // future
			Assert::AreEqual(0u,second.RefreshesSince(first,14000000)); // stale
			telemetry.Observe(Flip(42,103,10500001));
			Assert::AreEqual(0u,telemetry.DisplayedFrame().RefreshesSince(second,10500002));
			const auto fourth = present(44,105,10833335);
			Assert::AreEqual(0u,fourth.RefreshesSince(second,10833336)); // polling hole
			const auto fifth = present(45,106,11000002);
			Assert::AreEqual(1u,fifth.RefreshesSince(fourth,11000003));
			AlphaDxgiPresentationSample filtered;
			filtered.generation=1;
			filtered.timingStatus=AlphaPresentationTimingStatus::UnverifiedOutput;
			telemetry.Observe(filtered);
			Assert::AreEqual(0u,telemetry.DisplayedFrame().RefreshesSince(fifth,11166669));
		}

		TEST_METHOD(ExactFootballFlipsIncludeAllQueuedRefreshes)
		{
			// Actual VP callback, Present return and DXGI samples from the 59.94 Hz game.
			struct Case { uint32_t id, refresh; int64_t sync, callback, end, displayed; double expected; };
			for (const auto& c : {
				Case{21912,10862358,2811644163952,2811643249420,2811644300868,2811644664006,141.459},
				Case{34835,10875281,2813800117637,2813799202212,2813800186666,2813800618337,141.613}})
			{
				AlphaPresentationTelemetry telemetry;
				Warm(telemetry, Flip(c.id-3, c.refresh, c.sync));
				auto frame = Record(c.id);
				frame.submitQpc = c.end - 1000;
				frame.swapEndQpc = c.end;
				// Independent synthetic hardware clock anchored at the recorded callback.
				frame.selectedCaptureTimestamp = 25000;
				telemetry.RecordSubmission(frame);
				Assert::AreEqual<int64_t>(0, telemetry.DisplayedFrame().displayQpc);
				telemetry.Observe(Flip(c.id, c.refresh+3, c.displayed));
				const auto matched = telemetry.DisplayedFrame();
				Assert::AreEqual(c.displayed, matched.displayQpc);
				double present = 0, total = 0;
				const int64_t now = c.displayed + 100000;
				Assert::IsTrue(matched.DelayAt(25000 + (now - c.callback)/10, 1000000,
					now-100, now+100, present, total));
				Assert::AreEqual(c.expected, total, 0.002);
				Assert::AreEqual((c.displayed-c.end)/10000.0, present, 0.001);
			}
		}

		TEST_METHOD(ExactFlipUsesSignedRefreshOffsetAndRejectsMissingOrStaleEvidence)
		{
			AlphaPresentationTelemetry telemetry;
			Warm(telemetry, Flip(40, 100, 10000000));
			auto first = Record(41);
			first.submitQpc = 10005000;
			first.swapEndQpc = 10010000;
			first.selectedCaptureTimestamp = 20000;
			telemetry.RecordSubmission(first);
			auto sample = Flip(41, 103, 10500000);
			sample.presentRefreshCount = 101;
			telemetry.Observe(sample);
			const auto shown = telemetry.DisplayedFrame();
			Assert::AreEqual(10166667.0, double(shown.displayQpc), 3.0);
			double lead = 0, total = 0;
			Assert::IsFalse(shown.DelayAt(15000, 1000000, 10600000, 10600000, lead, total));
			Assert::IsFalse(shown.DelayAt(80000, 1000000, 10600000, 10630000, lead, total));
			Assert::IsFalse(shown.DelayAt(800000, 1000000, 15000000, 15000000, lead, total));
			telemetry.Observe(Flip(43,104,10666667));
			Assert::AreEqual<int64_t>(0, telemetry.DisplayedFrame().displayQpc);
			auto second = Record(44);
			second.submitQpc = 10666667;
			second.swapEndQpc = 11050000;
			second.selectedCaptureTimestamp = 30000;
			telemetry.RecordSubmission(second);
			sample = Flip(44, 105, 10833334);
			sample.presentRefreshCount = 106;
			telemetry.Observe(sample);
			const auto duringPresent = telemetry.DisplayedFrame();
			Assert::AreEqual(11000000.0, double(duringPresent.displayQpc), 3.0);
			Assert::IsTrue(duringPresent.DelayAt(100000,1000000,11100000,11100000,lead,total));
			Assert::AreEqual(0.0,lead);
			sample.disjoint = true;
			telemetry.Observe(sample);
			Assert::AreEqual<int64_t>(0, telemetry.DisplayedFrame().displayQpc);
			telemetry.Reset(2);
			Assert::AreEqual<int64_t>(0, telemetry.DisplayedFrame().displayQpc);
		}

		TEST_METHOD(CachedRepeatUsesTheSelectedCaptureAndRejectsAmbiguousPresentIds)
		{
			AlphaPresentationTelemetry telemetry;
			Warm(telemetry, Flip(40, 100, 10000000));
			auto repeat = Record(91);
			repeat.presentId = 41;
			repeat.temporalActive = true;
			repeat.cadenceRepeat = true;
			repeat.selectedSourceSequence = 88;
			repeat.captureTimestamp = 98000;
			repeat.selectedCaptureTimestamp = 44000;
			repeat.submitQpc = 10001000;
			repeat.swapEndQpc = 10002000;
			telemetry.RecordSubmission(repeat);
			telemetry.Observe(Flip(41,101,10166667));
			Assert::AreEqual<int64_t>(44000,telemetry.DisplayedFrame().captureTimestamp);

			repeat.presentId = 42;
			telemetry.RecordSubmission(repeat);
			telemetry.RecordSubmission(repeat);
			telemetry.Observe(Flip(42,102,10333334));
			Assert::AreEqual<int64_t>(0,telemetry.DisplayedFrame().displayQpc);
			repeat.presentId = 43;
			repeat.selectedCaptureTimestamp = -1;
			telemetry.RecordSubmission(repeat);
			telemetry.Observe(Flip(43,103,10500001));
			Assert::AreEqual<int64_t>(0,telemetry.DisplayedFrame().displayQpc);
		}

		TEST_METHOD(DisjointIntervalCannotReviveAnOldQueuedPresentAfterRewarming)
		{
			AlphaPresentationTelemetry telemetry;
			Warm(telemetry, Flip(40, 100, 10000000));
			auto queued = Record(100);
			queued.selectedCaptureTimestamp = 11000;
			queued.submitQpc = 10100000;
			queued.swapEndQpc = 10101000;
			telemetry.RecordSubmission(queued);
			auto disjoint = Flip(41, 101, 10166667);
			disjoint.disjoint = true;
			telemetry.Observe(disjoint);
			Warm(telemetry, Flip(100, 121, 13500007));
			Assert::IsTrue(telemetry.Snapshot().evidence == AlphaPresentationEvidence::Stable);
			Assert::AreEqual<int64_t>(0,telemetry.DisplayedFrame().displayQpc);
		}

		TEST_METHOD(BoundsRetainedCorrelationRecords)
		{
			AlphaPresentationTelemetry telemetry(3);
			for (uint64_t sequence = 1; sequence <= 5; ++sequence)
				telemetry.RecordSubmission(Record(sequence));

			Assert::AreEqual<size_t>(3, telemetry.Snapshot().retainedRecords);
			Assert::AreEqual(
				static_cast<uint64_t>(3),
				telemetry.RecordsForTesting().front().sourceSequence);
		}

		TEST_METHOD(NewGenerationCannotCorrelateOldRecords)
		{
			AlphaPresentationTelemetry telemetry;
			telemetry.RecordSubmission(Record(1, 1));
			telemetry.RecordSubmission(Record(7, 2));

			const AlphaPresentationSnapshot snapshot = telemetry.Snapshot();
			Assert::AreEqual(static_cast<uint64_t>(2), snapshot.generation);
			Assert::AreEqual<size_t>(1, snapshot.retainedRecords);
			Assert::AreEqual(static_cast<uint64_t>(7),
				telemetry.RecordsForTesting().front().sourceSequence);
		}

		TEST_METHOD(CorrelatesPresentIdAndReportsSequenceDebt)
		{
			AlphaPresentationTelemetry telemetry;
			telemetry.RecordSubmission(Record(1));
			telemetry.RecordSubmission(Record(2));
			telemetry.RecordSubmission(Record(3));
			telemetry.Observe(Sample(2, 1000));

			const AlphaPresentationSnapshot snapshot = telemetry.Snapshot();
			Assert::AreEqual(static_cast<uint64_t>(2),
				snapshot.lastPresentedSequence);
			Assert::AreEqual(static_cast<int64_t>(1),
				snapshot.sourceToPresentDebt);
			Assert::IsTrue(telemetry.RecordsForTesting()[0].presented);
			Assert::IsTrue(telemetry.RecordsForTesting()[1].presented);
			Assert::IsFalse(telemetry.RecordsForTesting()[2].presented);
		}

		TEST_METHOD(DebtCountsOutstandingPresentsRatherThanSequenceGaps)
		{
			AlphaPresentationTelemetry telemetry;
			AlphaPresentationRecord first = Record(2);
			first.presentId = 1;
			AlphaPresentationRecord second = Record(9);
			second.presentId = 2;
			telemetry.RecordSubmission(first);
			telemetry.RecordSubmission(second);
			telemetry.Observe(Sample(2, 1000));

			Assert::AreEqual(static_cast<int64_t>(0),
				telemetry.Snapshot().sourceToPresentDebt);
		}

		TEST_METHOD(RequiresStabilizedMeasuredCadence)
		{
			AlphaPresentationTelemetry telemetry;
			for (uint32_t index = 1; index <= 20; ++index)
			{
				telemetry.RecordSubmission(Record(index));
				telemetry.Observe(Sample(index, index * 100));
			}

			const AlphaPresentationSnapshot snapshot = telemetry.Snapshot();
			Assert::AreEqual(static_cast<int>(AlphaPresentationEvidence::Stable),
				static_cast<int>(snapshot.evidence));
			Assert::AreEqual(10.0, snapshot.measuredDisplayHz, 0.001);
		}

		TEST_METHOD(RepeatedFrameStatisticsDoNotAdvanceWarming)
		{
			AlphaPresentationTelemetry telemetry;
			telemetry.Observe(Sample(1, 100));
			telemetry.Observe(Sample(2, 200));
			telemetry.Observe(Sample(2, 200));
			Assert::AreEqual(static_cast<uint32_t>(2),
				telemetry.Snapshot().cadenceSamples);
			Assert::IsTrue(telemetry.Snapshot().evidence ==
				AlphaPresentationEvidence::Warming);
			telemetry.Observe(Sample(3, 300));
			Assert::AreEqual(static_cast<uint32_t>(3),
				telemetry.Snapshot().cadenceSamples);
		}

		TEST_METHOD(RepeatedFrameStatisticsPreserveStableEvidence)
		{
			AlphaPresentationTelemetry telemetry;
			for (uint32_t index = 1; index <= 10; ++index)
				telemetry.Observe(Sample(index, index * 100));
			telemetry.Observe(Sample(10, 1000));
			Assert::IsTrue(telemetry.Snapshot().evidence ==
				AlphaPresentationEvidence::Stable);
			Assert::AreEqual(static_cast<uint32_t>(10),
				telemetry.Snapshot().cadenceSamples);
			telemetry.Observe(Sample(11, 1100));
			Assert::IsTrue(telemetry.Snapshot().evidence ==
				AlphaPresentationEvidence::Stable);
			Assert::AreEqual(static_cast<uint32_t>(11),
				telemetry.Snapshot().cadenceSamples);
		}

		TEST_METHOD(StaleFrameStatisticsEventuallyLoseStableEvidence)
		{
			AlphaPresentationTelemetry telemetry;
			for (uint32_t index = 1; index <= 10; ++index)
				telemetry.Observe(Sample(index, index * 100));
			for (uint32_t duplicate = 0; duplicate < 17; ++duplicate)
				telemetry.Observe(Sample(10, 1000));
			Assert::IsTrue(telemetry.Snapshot().evidence ==
				AlphaPresentationEvidence::Unavailable);
			Assert::AreEqual(static_cast<uint32_t>(0),
				telemetry.Snapshot().cadenceSamples);
			telemetry.Observe(Sample(11, 1100));
			Assert::IsTrue(telemetry.Snapshot().evidence ==
				AlphaPresentationEvidence::Warming);
			Assert::AreEqual(static_cast<uint32_t>(1),
				telemetry.Snapshot().cadenceSamples);
		}

		TEST_METHOD(InconsistentFrameStatisticsStillInvalidateCadence)
		{
			AlphaPresentationTelemetry telemetry;
			for (uint32_t index = 1; index <= 10; ++index)
				telemetry.Observe(Sample(index, index * 100));
			AlphaDxgiPresentationSample inconsistent = Sample(11, 1100);
			inconsistent.syncRefreshCount = 10;
			telemetry.Observe(inconsistent);
			Assert::IsTrue(telemetry.Snapshot().evidence ==
				AlphaPresentationEvidence::Disjoint);
			Assert::AreEqual(static_cast<uint32_t>(0),
				telemetry.Snapshot().cadenceSamples);
		}

		TEST_METHOD(AcceptsCadenceMatchingExpectedOutput)
		{
			AlphaPresentationTelemetry telemetry;
			for (uint32_t index = 1; index <= 10; ++index)
			{
				AlphaDxgiPresentationSample sample =
					Sample(index * 6, index * 100);
				sample.expectedDisplayHz = 60.0;
				telemetry.Observe(sample);
			}

			const AlphaPresentationSnapshot snapshot = telemetry.Snapshot();
			Assert::AreEqual(static_cast<int>(AlphaPresentationEvidence::Stable),
				static_cast<int>(snapshot.evidence));
			Assert::AreEqual(60.0, snapshot.measuredDisplayHz, 0.001);
		}

		TEST_METHOD(RejectsCadenceFromDifferentOutput)
		{
			AlphaPresentationTelemetry telemetry;
			for (uint32_t index = 1; index <= 10; ++index)
			{
				AlphaDxgiPresentationSample sample =
					Sample(index * 6, index * 100);
				sample.expectedDisplayHz = 60.0;
				telemetry.Observe(sample);
			}
			AlphaDxgiPresentationSample wrongOutput = Sample(75, 1200);
			wrongOutput.expectedDisplayHz = 60.0;
			telemetry.Observe(wrongOutput);

			const AlphaPresentationSnapshot snapshot = telemetry.Snapshot();
			Assert::AreEqual(static_cast<int>(AlphaPresentationEvidence::Disjoint),
				static_cast<int>(snapshot.evidence));
			Assert::AreEqual(0.0, snapshot.measuredDisplayHz);
			Assert::AreEqual(static_cast<uint32_t>(0), snapshot.cadenceSamples);
		}

		TEST_METHOD(DisjointEvidenceFailsClosedUntilRestabilized)
		{
			AlphaPresentationTelemetry telemetry;
			for (uint32_t index = 1; index <= 10; ++index)
				telemetry.Observe(Sample(index, index * 100));

			AlphaDxgiPresentationSample disjoint;
			disjoint.generation = 1;
			disjoint.disjoint = true;
			telemetry.Observe(disjoint);

			const AlphaPresentationSnapshot snapshot = telemetry.Snapshot();
			Assert::AreEqual(static_cast<int>(AlphaPresentationEvidence::Disjoint),
				static_cast<int>(snapshot.evidence));
			Assert::AreEqual(0.0, snapshot.measuredDisplayHz);
			Assert::AreEqual(static_cast<uint32_t>(0), snapshot.cadenceSamples);
		}

		TEST_METHOD(UnavailableEvidenceFailsClosed)
		{
			AlphaPresentationTelemetry telemetry;
			telemetry.RecordSubmission(Record(1));
			AlphaDxgiPresentationSample unavailable;
			unavailable.generation = 1;
			telemetry.Observe(unavailable);

			Assert::AreEqual(
				static_cast<int>(AlphaPresentationEvidence::Unavailable),
				static_cast<int>(telemetry.Snapshot().evidence));
		}

		TEST_METHOD(ReportsUnavailableTimingApiSeparatelyFromWarming)
		{
			AlphaPresentationTelemetry telemetry;
			telemetry.RecordSubmission(Record(1));
			AlphaDxgiPresentationSample unavailable;
			unavailable.generation = 1;
			unavailable.timingStatus =
				AlphaPresentationTimingStatus::FrameStatisticsUnavailable;
			unavailable.frameStatisticsResult = static_cast<int32_t>(0x887A0004L);
			telemetry.Observe(unavailable);

			const AlphaPresentationSnapshot snapshot = telemetry.Snapshot();
			Assert::AreEqual(static_cast<int>(AlphaPresentationEvidence::Unavailable),
				static_cast<int>(snapshot.evidence));
			Assert::AreEqual(
				static_cast<int>(AlphaPresentationTimingStatus::FrameStatisticsUnavailable),
				static_cast<int>(snapshot.timingStatus));
			Assert::AreEqual(static_cast<int32_t>(0x887A0004L),
				snapshot.frameStatisticsResult);
		}

		TEST_METHOD(ReportsTimingApiFailureSeparatelyFromUnsupportedMode)
		{
			AlphaPresentationTelemetry telemetry;
			AlphaDxgiPresentationSample failed;
			failed.generation = 1;
			failed.timingStatus = AlphaPresentationTimingStatus::FrameStatisticsFailed;
			failed.frameStatisticsResult = static_cast<int32_t>(0x80004005L);
			telemetry.Observe(failed);

			const AlphaPresentationSnapshot snapshot = telemetry.Snapshot();
			Assert::AreEqual(
				static_cast<int>(AlphaPresentationTimingStatus::FrameStatisticsFailed),
				static_cast<int>(snapshot.timingStatus));
			Assert::AreEqual(static_cast<int32_t>(0x80004005L),
				snapshot.frameStatisticsResult);
		}
	};
}
