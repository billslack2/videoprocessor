#include "pch.h"
#include "CppUnitTest.h"

#include <cmath>
#include <string>
#include <vprenderer/DisplayCadenceHealth.h>
#include <vprenderer/MotionPeakPreparation.h>
#include <vprenderer/DisplayCadenceRecovery.h>
#include <vprenderer/DisplayVsyncClock.h>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests
{
    TEST_CLASS(DisplayCadenceRecoveryTests)
    {
    public:
        static DisplayCadenceRecovery MakeRecovery()
        {
            DisplayCadenceRecovery recovery;
            recovery.SetTarget(1, 23.976);
            return recovery;
        }

        static int64_t PeriodNs(double hz = 23.976)
        {
            return static_cast<int64_t>(std::ceil(1'000'000'000.0 / hz));
        }

        // Explicitly inject three distinct, sufficiently long slot waits over
        // at least one target period. MakeRecovery intentionally has no proof.
        static int64_t AddWorkaheadProof(DisplayCadenceRecovery& recovery,
            int64_t firstNs, uint64_t firstSerial = 1, double hz = 23.976)
        {
            const int64_t periodNs = PeriodNs(hz);
            const int64_t waitNs = periodNs / 2;
            Assert::IsTrue(recovery.RecordWorkahead(
                firstNs, firstSerial, waitNs));
            Assert::IsTrue(recovery.RecordWorkahead(
                firstNs + periodNs / 2, firstSerial + 1, waitNs));
            Assert::IsTrue(recovery.RecordWorkahead(
                firstNs + periodNs, firstSerial + 2, waitNs));
            return firstNs + periodNs;
        }

        static AlphaDxgiPresentationSample MakeSample(double expectedHz,
            uint32_t syncRefreshCount, int64_t syncQpc)
        {
            AlphaDxgiPresentationSample sample;
            sample.generation = 7;
            sample.qpcFrequency = 1'000'000;
            sample.expectedDisplayHz = expectedHz;
            sample.available = true;
            sample.timingStatus = AlphaPresentationTimingStatus::Available;
            sample.syncRefreshCount = syncRefreshCount;
            sample.syncQpc = syncQpc;
            return sample;
        }

        static void FeedCadence(DisplayCadenceHealth& health,
            DisplayCadenceRecovery& recovery, double expectedHz,
            uint32_t firstSyncRefreshCount, int64_t firstSyncQpc,
            int64_t intervalQpc, uint32_t intervalCount, uint64_t outputEpoch,
            bool recordWorkahead = false, uint64_t firstSerial = 1)
        {
            for (uint32_t index = 0; index <= intervalCount; ++index)
            {
                const int64_t syncQpc = firstSyncQpc +
                    static_cast<int64_t>(index) * intervalQpc;
                const auto sample = MakeSample(expectedHz,
                    firstSyncRefreshCount + index, syncQpc);
                health.Observe(sample, syncQpc, outputEpoch);

                const int64_t nowNs = syncQpc * 1'000;
                // For the 60-vs-24 example, the shallow test queue starts
                // predicting a material slot wait after the initial burst.
                // Feed only those later required-wait signals during Warming.
                if (recordWorkahead && index >= 6 && index % 3 == 0)
                {
                    Assert::IsTrue(recovery.RecordWorkahead(nowNs,
                        firstSerial++, PeriodNs(expectedHz) / 2));
                }

                recovery.ObserveSubmission(index+1, nowNs, 2, true);
            }
        }

        static bool SimulateUntilMismatch(double acceptedHz, unsigned depth)
        {
            DisplayCadenceHealth health;
            auto recovery = MakeRecovery();
            DisplayVsyncClock clock;
            constexpr int64_t baseNs = 1'000'000'000LL;
            int64_t nowNs = baseNs;
            uint64_t submissionSerial = 0;
            clock.BeginSource(0.0, nowNs, 7, 23.976, false);
            for (unsigned index = 0; index < 100; ++index)
            {
                const int64_t waitNs = clock.SubmissionWaitNs(nowNs, depth);
                if (waitNs > 0)
                {
                    recovery.RecordWorkahead(nowNs, submissionSerial, waitNs);
                    nowNs += waitNs;
                }
                nowNs += static_cast<int64_t>(std::llround(1e9 / acceptedHz));
                clock.Submitted();
                ++submissionSerial;
                // Independently synthesize reported 60 Hz sync statistics.
                // They are fresh even when real submissions follow 23.976 Hz.
                const uint32_t refresh = static_cast<uint32_t>(
                    std::floor((nowNs - baseNs) * 60.0 / 1e9));
                auto sample = MakeSample(23.976, 100 + refresh,
                    baseNs + static_cast<int64_t>(std::floor(refresh * 1e9 / 60.0)));
                sample.qpcFrequency = 1'000'000'000LL;
                health.Observe(sample, nowNs, 1);
                recovery.ObserveSubmission(submissionSerial, nowNs, depth, true);
                if (recovery.Fallback()) return true;
            }
            Assert::IsTrue(health.Get().state == DisplayCadenceHealth::State::Mismatch);
            return recovery.Pending();
        }

        TEST_METHOD(FastPresentsBoundedByLocalClampNeedNoRebuild)
        {
            Assert::IsFalse(SimulateUntilMismatch(60.0, 2));
            Assert::IsFalse(SimulateUntilMismatch(60.0, 8));
        }

        TEST_METHOD(MisleadingStatsWithMatchedSubmissionsCannotRebuild)
        {
            Assert::IsFalse(SimulateUntilMismatch(23.976, 2));
        }

        TEST_METHOD(FreshProofCannotBypassRetryCooldown)
        {
            auto recovery = MakeRecovery();
            AddWorkaheadProof(recovery, 900'000'000LL);
            recovery.Observe(true, false, 1'000'000'000LL);
            Assert::IsTrue(recovery.TakeRequest(1'000'000'000LL));
            AddWorkaheadProof(recovery, 2'900'000'000LL, 10);
            recovery.Observe(true, false, 2'950'000'000LL);
            Assert::IsFalse(recovery.TakeRequest(2'999'999'999LL));
            Assert::IsTrue(recovery.Pending());
            Assert::IsTrue(recovery.TakeRequest(3'000'000'000LL));
            Assert::AreEqual(uint32_t(2), recovery.Attempts());
        }

        TEST_METHOD(FastSubmissionWithoutWorkaheadCannotSuppressRepeatsOrRebuild)
        {
            auto recovery = MakeRecovery();
            for (int i=0; i<=12; ++i)
                recovery.ObserveSubmission(1+i, 1000000000LL+i*16666667LL, 2, true);
            Assert::IsFalse(recovery.Fallback());
            Assert::IsFalse(recovery.Pending());
            Assert::IsFalse(recovery.TakeRequest(1200000000LL));
            Assert::AreEqual(uint32_t(0), recovery.Attempts());
        }

        TEST_METHOD(FreshClampProofAllowsOneRequestAndIsConsumed)
        {
            DisplayCadenceRecovery recovery = MakeRecovery();
            AddWorkaheadProof(recovery, 900'000'000LL);
            recovery.Observe(true, false, 1'000'000'000LL);

            Assert::IsTrue(recovery.Fallback());
            Assert::IsTrue(recovery.Pending());
            Assert::IsTrue(recovery.HasFreshWorkahead(1'000'000'000LL));
            Assert::IsTrue(recovery.TakeRequest(1'000'000'000LL));
            Assert::AreEqual(uint32_t(1), recovery.Attempts());
            Assert::IsFalse(recovery.Pending());
            Assert::IsFalse(recovery.HasFreshWorkahead(1'000'000'000LL));

            recovery.Observe(true, false, 1'050'000'000LL);
            Assert::IsFalse(recovery.Pending());
            Assert::IsFalse(recovery.TakeRequest(1'050'000'000LL));
        }

        TEST_METHOD(DuplicateWaitWakeupsDoNotCountAsDistinctSubmissions)
        {
            DisplayCadenceRecovery recovery = MakeRecovery();
            const int64_t firstNs = 1'000'000'000LL;
            const int64_t periodNs = PeriodNs();
            const int64_t waitNs = periodNs / 2;

            Assert::IsTrue(recovery.RecordWorkahead(firstNs, 10, waitNs));
            Assert::IsFalse(recovery.RecordWorkahead(
                firstNs + periodNs / 2, 10, waitNs));
            Assert::IsTrue(recovery.RecordWorkahead(
                firstNs + periodNs / 2, 11, waitNs));
            Assert::IsFalse(recovery.RecordWorkahead(
                firstNs + periodNs, 11, waitNs));
            Assert::IsFalse(recovery.HasFreshWorkahead(firstNs + periodNs));

            Assert::IsTrue(recovery.RecordWorkahead(
                firstNs + periodNs, 12, waitNs));
            Assert::IsTrue(recovery.HasFreshWorkahead(firstNs + periodNs));
            recovery.Observe(true, false, firstNs + periodNs);
            Assert::IsTrue(recovery.Pending());
        }

        TEST_METHOD(ShortWaitsAndUnqualifiedSerialsCannotProveWorkahead)
        {
            DisplayCadenceRecovery recovery = MakeRecovery();
            const int64_t firstNs = 1'000'000'000LL;
            const int64_t periodNs = PeriodNs();
            // Round the quarter period down directly. Ceil(period) / 4 can
            // round it above the strict threshold at fractional refresh rates.
            const int64_t shortWaitNs = static_cast<int64_t>(
                std::floor(1'000'000'000.0 / 23.976 / 4.0));
            const int64_t longWaitNs = periodNs / 2;

            Assert::IsFalse(recovery.RecordWorkahead(firstNs, 0, longWaitNs));
            Assert::IsFalse(recovery.RecordWorkahead(firstNs, 1, shortWaitNs));
            Assert::IsTrue(recovery.RecordWorkahead(firstNs, 2, longWaitNs));
            Assert::IsTrue(recovery.RecordWorkahead(
                firstNs + periodNs / 2, 3, longWaitNs));
            Assert::IsTrue(recovery.RecordWorkahead(
                firstNs + periodNs, 4, longWaitNs));
            Assert::IsTrue(recovery.HasFreshWorkahead(firstNs + periodNs));
            recovery.Observe(false, false, firstNs + periodNs);
            Assert::IsFalse(recovery.Pending());
            Assert::IsFalse(recovery.TakeRequest(firstNs + periodNs));
        }

        TEST_METHOD(QuarterPeriodWaitBoundaryIsStrictAtFractionalAndIntegerRates)
        {
            for (const double hz : { 23.976, 24.0, 59.94, 60.0, 120.0, 125.0 })
            {
                DisplayCadenceRecovery recovery;
                recovery.SetTarget(1, hz);
                const int64_t thresholdFloorNs = static_cast<int64_t>(
                    std::floor(1'000'000'000.0 / hz / 4.0));
                Assert::IsFalse(recovery.RecordWorkahead(
                    1'000'000'000LL, 1, thresholdFloorNs));
                Assert::IsTrue(recovery.RecordWorkahead(
                    1'000'000'000LL, 2, thresholdFloorNs + 1));
                Assert::IsFalse(recovery.HasFreshWorkahead(1'000'000'000LL));
            }
        }

        TEST_METHOD(ExpiredProofCancelsPendingWithoutChargingAttempt)
        {
            DisplayCadenceRecovery recovery = MakeRecovery();
            const int64_t latestProofNs = AddWorkaheadProof(
                recovery, 1'000'000'000LL);
            const int64_t mismatchNs = latestProofNs + 10'000'000LL;
            recovery.Observe(true, false, mismatchNs);
            Assert::IsTrue(recovery.Pending());

            Assert::IsFalse(recovery.TakeRequest(
                latestProofNs + 500'000'001LL));
            Assert::IsFalse(recovery.Pending());
            Assert::AreEqual(uint32_t(0), recovery.Attempts());
        }

        TEST_METHOD(OutputChangeClearsProofAndQueuedRequest)
        {
            DisplayCadenceRecovery recovery = MakeRecovery();
            const int64_t firstProofNs = 900'000'000LL;
            const int64_t latestProofNs = AddWorkaheadProof(recovery,
                firstProofNs);
            Assert::IsTrue(recovery.HasFreshWorkahead(latestProofNs));

            recovery.OutputChanged();
            Assert::IsFalse(recovery.HasFreshWorkahead(latestProofNs));
            const int64_t firstMismatchNs = latestProofNs + 1;
            recovery.Observe(true, false, firstMismatchNs);
            Assert::IsTrue(recovery.Fallback());
            Assert::IsFalse(recovery.Pending());

            const int64_t secondProofNs = 1'500'000'000LL;
            const int64_t secondLatestNs = AddWorkaheadProof(recovery,
                secondProofNs, 10);
            recovery.Observe(true, false, secondLatestNs + 1);
            Assert::IsTrue(recovery.Pending());
            recovery.OutputChanged();
            Assert::IsFalse(recovery.Pending());
            Assert::IsFalse(recovery.TakeRequest(secondLatestNs + 1));
            Assert::AreEqual(uint32_t(0), recovery.Attempts());

            const int64_t thirdProofNs = 2'000'000'000LL;
            const int64_t thirdLatestNs = AddWorkaheadProof(recovery,
                thirdProofNs, 20);
            recovery.Observe(true, false, thirdLatestNs + 1);
            Assert::IsTrue(recovery.TakeRequest(thirdLatestNs + 1));
            Assert::AreEqual(uint32_t(1), recovery.Attempts());
        }

        TEST_METHOD(RetryRequiresNewProofAndStillHonorsTwoSecondCooldown)
        {
            DisplayCadenceRecovery recovery = MakeRecovery();
            AddWorkaheadProof(recovery, 900'000'000LL);
            recovery.Observe(true, false, 1'000'000'000LL);
            Assert::IsTrue(recovery.TakeRequest(1'000'000'000LL));

            AddWorkaheadProof(recovery, 1'900'000'000LL, 10);
            recovery.Observe(true, false, 2'000'000'000LL);
            Assert::IsTrue(recovery.Pending());
            // This old proof has expired by the time the cooldown is nearly up.
            Assert::IsFalse(recovery.TakeRequest(2'999'999'999LL));
            Assert::IsFalse(recovery.Pending());
            Assert::AreEqual(uint32_t(1), recovery.Attempts());

            AddWorkaheadProof(recovery, 3'000'000'000LL, 20);
            const int64_t retryNs = 3'050'000'000LL;
            recovery.Observe(true, false, retryNs);
            Assert::IsTrue(recovery.Pending());
            Assert::IsTrue(recovery.TakeRequest(retryNs));
            Assert::AreEqual(uint32_t(2), recovery.Attempts());

            recovery.Observe(true, false, retryNs + 1);
            Assert::IsFalse(recovery.Pending());
            Assert::IsFalse(recovery.TakeRequest(retryNs + 1));
        }

        TEST_METHOD(HealthyAndUnavailableObservationsCancelPendingProof)
        {
            DisplayCadenceRecovery recovery = MakeRecovery();
            AddWorkaheadProof(recovery, 900'000'000LL);
            recovery.Observe(true, false, 1'000'000'000LL);
            Assert::IsTrue(recovery.TakeRequest(1'000'000'000LL));

            AddWorkaheadProof(recovery, 1'900'000'000LL, 10);
            recovery.Observe(true, false, 2'000'000'000LL);
            Assert::IsTrue(recovery.Pending());
            recovery.Observe(false, true, 2'100'000'000LL);
            Assert::IsFalse(recovery.Pending());
            Assert::IsFalse(recovery.HasFreshWorkahead(2'100'000'000LL));

            AddWorkaheadProof(recovery, 2'200'000'000LL, 20);
            recovery.Observe(true, false, 2'300'000'000LL);
            Assert::IsTrue(recovery.Pending());
            // Warming/unavailable feedback cancels queued work, but retains
            // independently scoped evidence while the health window is built.
            recovery.Observe(false, false, 2'310'000'000LL);
            Assert::IsFalse(recovery.Pending());
            Assert::IsTrue(recovery.HasFreshWorkahead(2'310'000'000LL));
            recovery.SetTarget(1, 0.0);
            Assert::IsFalse(recovery.HasFreshWorkahead(2'310'000'000LL));
        }

        TEST_METHOD(OutputAndTargetChangesKeepBudgetPolicyButDropOldProof)
        {
            DisplayCadenceRecovery recovery = MakeRecovery();
            AddWorkaheadProof(recovery, 900'000'000LL);
            recovery.Observe(true, false, 1'000'000'000LL);
            Assert::IsTrue(recovery.TakeRequest(1'000'000'000LL));

            // This small rate adjustment is inside the target-change tolerance.
            recovery.SetTarget(1, 24.02);
            Assert::AreEqual(uint32_t(1), recovery.Attempts());
            recovery.SetTarget(1, 24.04);
            Assert::AreEqual(uint32_t(0), recovery.Attempts());
            Assert::IsFalse(recovery.HasFreshWorkahead(1'000'000'000LL));

            const int64_t latestProofNs = AddWorkaheadProof(recovery,
                1'500'000'000LL, 10, 24.04);
            recovery.Observe(true, false, latestProofNs + 1);
            Assert::IsTrue(recovery.TakeRequest(latestProofNs + 1));
            recovery.SetTarget(2, 24.04);
            Assert::AreEqual(uint32_t(0), recovery.Attempts());
            Assert::IsFalse(recovery.HasFreshWorkahead(latestProofNs + 1));
        }

        TEST_METHOD(HealthyValidationRestoresRepeatsAndRefillsBudgetAfterFiveSeconds)
        {
            DisplayCadenceRecovery recovery = MakeRecovery();
            AddWorkaheadProof(recovery, 900'000'000LL);
            recovery.Observe(true, false, 1'000'000'000LL);
            Assert::IsTrue(recovery.TakeRequest(1'000'000'000LL));

            recovery.Observe(false, true, 1'100'000'000LL);
            Assert::IsTrue(recovery.Fallback());
            Assert::AreEqual(uint32_t(1), recovery.Attempts());
            recovery.Observe(false, true, 1'599'999'999LL);
            Assert::IsTrue(recovery.Fallback());
            recovery.Observe(false, true, 1'600'000'000LL);
            Assert::IsFalse(recovery.Fallback());
            Assert::AreEqual(uint32_t(1), recovery.Attempts());

            recovery.Observe(false, true, 6'099'999'999LL);
            Assert::AreEqual(uint32_t(1), recovery.Attempts());
            recovery.Observe(false, true, 6'100'000'000LL);
            Assert::AreEqual(uint32_t(0), recovery.Attempts());
        }

        TEST_METHOD(InvalidAndBackwardTimesCannotProveOrRequestRecovery)
        {
            DisplayCadenceRecovery recovery = MakeRecovery();
            Assert::IsFalse(recovery.RecordWorkahead(-1, 1, 30'000'000));

            AddWorkaheadProof(recovery, 900'000'000LL);
            recovery.Observe(true, false, 1'000'000'000LL);
            Assert::IsTrue(recovery.Pending());
            Assert::IsFalse(recovery.RecordWorkahead(
                999'999'999LL, 10, 30'000'000));
            Assert::IsFalse(recovery.Pending());
            Assert::IsFalse(recovery.HasFreshWorkahead(1'000'000'000LL));

            AddWorkaheadProof(recovery, 1'100'000'000LL, 20);
            recovery.Observe(true, false, 1'200'000'000LL);
            Assert::IsTrue(recovery.Pending());
            recovery.Observe(true, false, 1'199'999'999LL);
            Assert::IsFalse(recovery.Pending());
            Assert::IsFalse(recovery.HasFreshWorkahead(1'200'000'000LL));

            AddWorkaheadProof(recovery, 1'300'000'000LL, 30);
            recovery.Observe(true, false, 1'400'000'000LL);
            Assert::IsTrue(recovery.Pending());
            Assert::IsFalse(recovery.TakeRequest(1'399'999'999LL));
            Assert::IsFalse(recovery.Pending());
            Assert::AreEqual(uint32_t(0), recovery.Attempts());

            AddWorkaheadProof(recovery, 3'000'000'000LL, 40);
            const int64_t retryNs = 3'050'000'000LL;
            recovery.Observe(true, false, retryNs);
            Assert::IsTrue(recovery.TakeRequest(retryNs));
            Assert::AreEqual(uint32_t(1), recovery.Attempts());
            recovery.Observe(false, true, retryNs - 1);
            Assert::IsTrue(recovery.Fallback());
            recovery.Observe(false, true, retryNs);
            Assert::IsTrue(recovery.Fallback());
            recovery.Observe(false, true, retryNs + 500'000'000LL);
            Assert::IsFalse(recovery.Fallback());
        }

        TEST_METHOD(LocalRunawayNeedsClampProofAndBoundedSubmissionsRestoreRepeats)
        {
            DisplayCadenceHealth health;
            DisplayCadenceRecovery recovery = MakeRecovery();
            const int64_t wrongStartQpc = 1'000'000;
            FeedCadence(health, recovery, 23.976, 100, wrongStartQpc,
                16'667, 12, 1, true, 1000);

            Assert::IsTrue(health.Get().state == DisplayCadenceHealth::State::Mismatch);
            Assert::IsTrue(health.Get().windowMs >= 200.0);
            const int64_t mismatchNowNs =
                (wrongStartQpc + 12 * 16'667) * 1'000;
            Assert::IsTrue(recovery.Pending());
            Assert::IsTrue(recovery.TakeRequest(mismatchNowNs));
            Assert::AreEqual(uint32_t(1), recovery.Attempts());

            // Rebuild starts a fresh health epoch while policy budget survives.
            health.Reset();
            recovery.OutputChanged();
            const int64_t healthyStartQpc = wrongStartQpc + 12 * 16'667 + 1;
            for (uint32_t index = 0; index <= 25; ++index)
            {
                const int64_t syncQpc = healthyStartQpc +
                    static_cast<int64_t>(index) * 41'708;
                const auto sample = MakeSample(23.976, 200 + index, syncQpc);
                health.Observe(sample, syncQpc, 2);
                recovery.ObserveSubmission(100+index, syncQpc*1000, 2, false);
                if (index == 23)
                    Assert::IsTrue(recovery.Fallback());
            }

            Assert::IsTrue(health.Get().state == DisplayCadenceHealth::State::Healthy);
            Assert::IsFalse(recovery.Fallback());
            Assert::IsFalse(recovery.Pending());
            Assert::AreEqual(uint32_t(1), recovery.Attempts());
        }

        TEST_METHOD(ContinuousLocalProgressRefillsBudgetButCannotBridgeAStall)
        {
            for (int fault=0;fault<5;++fault) {
                auto recovery=MakeRecovery();
                constexpr int64_t base=1000000000;
                for (int i=0;i<=12;++i) {
                    const auto now=base+i*16666667LL;
                    if (i==6 || i==9 || i==12)
                        recovery.RecordWorkahead(now,i,PeriodNs()/2);
                    recovery.ObserveSubmission(i+1,now,2,true);
                }
                Assert::IsTrue(recovery.TakeRequest(base+12*16666667LL));
                recovery.OutputChanged();
                uint64_t serial=14;
                int64_t now=base+250000000;
                for (int i=0;i<=144;++i) {
                    if (i==72) {
                        if (fault==1) ++serial;
                        if (fault==2) now+=2000000000;
                        if (fault==3) recovery.OutputChanged();
                    }
                    recovery.ObserveSubmission(serial++,now,fault==4 && i>=72 ? 3 : 2,
                        !recovery.Fallback());
                    now+=PeriodNs();
                }
                Assert::IsFalse(recovery.Fallback());
                Assert::AreEqual<uint32_t>(fault ? 1u : 0u,recovery.Attempts());
            }
        }

        TEST_METHOD(PersistentWrongCadenceCapsAtTwoProofBackedAttempts)
        {
            DisplayCadenceHealth health;
            DisplayCadenceRecovery recovery = MakeRecovery();
            int64_t startQpc = 1'000'000;
            for (uint64_t epoch = 1; epoch <= 3; ++epoch)
            {
                health.Reset();
                FeedCadence(health, recovery, 23.976,
                    static_cast<uint32_t>(epoch * 100), startQpc,
                    16'667, 12, epoch, true, epoch * 1000);
                Assert::IsTrue(health.Get().state == DisplayCadenceHealth::State::Mismatch);

                const int64_t mismatchNowNs =
                    (startQpc + 12 * 16'667) * 1'000;
                if (epoch <= 2)
                {
                    Assert::IsTrue(recovery.Pending());
                    Assert::IsTrue(recovery.TakeRequest(mismatchNowNs));
                    Assert::AreEqual(static_cast<uint32_t>(epoch), recovery.Attempts());
                }
                else
                {
                    Assert::IsFalse(recovery.Pending());
                    Assert::IsFalse(recovery.TakeRequest(mismatchNowNs));
                    Assert::AreEqual(uint32_t(2), recovery.Attempts());
                }

                // Each rebuilt output is a new evidence scope; attempts and
                // cooldown remain bounded across the transition.
                recovery.OutputChanged();
                startQpc += 2'300'000;
            }
        }

        TEST_METHOD(FilmOn60HzScanoutIsHealthyAndDoesNotRequestRecovery)
        {
            DisplayCadenceHealth health;
            DisplayCadenceRecovery recovery;
            recovery.SetTarget(5, 60.0);

            // This classifier consumes scanout feedback only; source cadence
            // does not make a healthy 60 Hz sync sequence a mismatch.
            FeedCadence(health, recovery, 60.0, 500, 2'000'000,
                16'667, 12, 1);

            Assert::IsTrue(health.Get().state == DisplayCadenceHealth::State::Healthy);
            Assert::IsFalse(recovery.Pending());
            Assert::IsFalse(recovery.Fallback());
            Assert::AreEqual(uint32_t(0), recovery.Attempts());
        }
    };
}

#include <SettledVideoDelay.h>
#include <vprenderer/StartupFlipRecovery.h>
#include <VideoFrame.h>

namespace Tests
{
    TEST_CLASS(StartupFlipRecoveryTests)
    {
        using Policy = StartupFlipRecovery;
        using Result = Policy::Result;
        struct Feed {
            Policy policy;
            Policy::Submission i{{7,2,11,4,123,321,4},600,1000000,1000000,59.941018,59.941,4,3,true};
            Policy::Delay f{};
            DisplayCountersV1 counts{};
            Feed() {
                counts.cutoff = i.now;
                counts.fresh = true;
                counts.displayed = 300;
                counts.intervals = 299;
                f.mode = 3;
            }
            Result Step(double lead=63, double total=139.5, unsigned step=100000) {
                i.now += step;
                ++i.source;
                ++counts.displayed;
                ++counts.intervals;
                f.generation=i.output.generation; f.viewport=i.output.viewport;
                f.epoch=i.output.epoch; f.revision=i.output.revision; f.chain=i.output.chain;
                f.source=i.source-6; f.screen=i.now-80000; f.swapEnd=f.screen-int64_t(lead*1000);
                f.leadMs=lead; f.totalMs=total;
                return policy.Observe(counts.cutoff,i,f,counts);
            }
            Result Run(unsigned n=46, double lead=63, double total=139.5) {
                Result result=Result::Waiting;
                for (unsigned k=0; k<n && result==Result::Waiting; ++k) result=Step(lead,total);
                return result;
            }
            void Request() {
                Assert::IsTrue(Run()==Result::CheckSpare && policy.Pending());
            }
            bool Take(bool eligible=true) {
                return policy.Take(counts.cutoff,i.now+1000,f,counts,eligible);
            }
            void CheckSpare(bool success=true) {
                Request();
                Assert::IsTrue(Take());
                policy.CheckedSpare(success,i.output,i.now+12000);
            }
        };
    public:
        struct TransitionFeed : Feed {
            FlipTransitionRecovery transition;
            TransitionFeed() { i.now+=32000000; } // already past live startup
            const char* Observe(unsigned mode, size_t depth, double callback, double lead, double total,
                                bool marked=false, bool enabled=true, bool startup=false) {
                i.now+=int64_t(1000000.0/i.displayHz);
                ++i.source; ++counts.displayed; ++counts.intervals;
                f.generation=i.output.generation; f.viewport=i.output.viewport;
                f.epoch=i.output.epoch; f.revision=i.output.revision; f.chain=i.output.chain;
                f.source=i.source-6; f.screen=i.now-80000; f.swapEnd=f.screen-int64_t(lead*1000);
                f.leadMs=lead; f.totalMs=total; f.mode=mode;
                if (marked) f.flipChange=f.screen;
                i.depth=depth; i.callbackAgeMs=callback;
                return transition.Observe(i,f,counts,enabled,startup);
            }
            void Switch(bool marked=false) {
                Observe(4,4,67.995,80.783,152.757);
                Assert::IsTrue(Observe(3,5,99.968,80.260,152.768,marked)!=nullptr);
                Assert::IsTrue(transition.Active());
            }
            bool CanTrim(size_t queued=5, double oldest=67.45, bool reliable=true) {
                return transition.CanRetire(i.output,i.source,i.depth,queued,oldest,i.displayHz,reliable);
            }
            bool High(size_t depth=5, double callback=99.38, double total=152.78, int frames=60) {
                for (int n=0; n<frames; ++n) {
                    Observe(3,depth,callback,47.87,total);
                    if (CanTrim()) return true;
                }
                return false;
            }
            void Trim() {
                transition.Repaired(i.source,i.now);
                ++i.source;
            }
        };

        TEST_METHOD(LateEpsonFlipRestoresReserveThenVerifiesTheRemainingSourceDelay) {
            // Dec 17, 21:14:38: Composed -> Independent, five left, 152.78 ms.
            // Model each retirement as one 59.94 Hz source period. Vary the
            // post-trim phase around five periods of callback age.
            for (bool marked : {false,true}) {
                TransitionFeed a;
                a.Switch(marked);
                Assert::IsFalse(a.High(5,99.38,152.78,25));
                Assert::IsTrue(a.High());
                Assert::IsFalse(a.CanTrim(4) || a.CanTrim(5,62) || a.CanTrim(5,82,false));
                a.Trim();
                Assert::IsFalse(a.CanTrim());
                Assert::IsFalse(a.High(4,82.704,136.10,25));
                Assert::IsTrue(a.High(4,84.169,136.10));
                Assert::IsFalse(a.CanTrim(4));
                a.Trim();
                Assert::IsFalse(a.High(4,69.91,121.736));
                Assert::IsFalse(a.transition.Active());
                Assert::IsTrue(a.transition.Retired()==2);
            }
        }

        TEST_METHOD(LateFlipVerifiesEachRecoveryAndCannotLoop) {
            for (size_t depth : {size_t(4),size_t(5)}) {
                TransitionFeed a;
                a.Switch(true);
                Assert::IsTrue(a.High());
                a.Trim();
                Assert::IsTrue(a.High(depth,82.70,136.1));
                a.Trim();
                Assert::IsFalse(a.High(5,100,153.25));
                Assert::IsFalse(a.transition.Active());
            }
            TransitionFeed healthy;
            healthy.Switch();
            Assert::IsTrue(healthy.High());
            healthy.Trim();
            Assert::IsFalse(healthy.High(4,69.91,121.736));
            Assert::IsFalse(healthy.transition.Active());
            TransitionFeed unchanged;
            unchanged.Switch();
            Assert::IsTrue(unchanged.High());
            unchanged.Trim();
            Assert::IsFalse(unchanged.High());
            Assert::IsFalse(unchanged.transition.Active());
            TransitionFeed mixed;
            mixed.Switch();
            // A single high vote cannot borrow a normal window.
            for (int n=0;n<37;++n) mixed.Observe(3,4,69.91,47.87,132.0);
            Assert::IsFalse(mixed.High(4,84.17,135.0,1));
        }

        TEST_METHOD(ShortPresentationLeadNeedsProvenQueuedExcessBeforeRetirement) {
            for (double rate : {23.976,24.0,25.0,30.0,50.0,59.94,60.0}) {
                const double p=1000.0/rate;
                for (int backlog : {0,1,2}) {
                    TransitionFeed a;
                    a.i.captureHz=a.i.displayHz=rate;
                    a.Switch();
                    int spent=0;
                    for (int n=0;n<int(6*rate);++n) {
                        const int extra=backlog-spent;
                        a.Observe(3,4+extra,(4.18+extra)*p,2.32*p,(6.66+extra)*p);
                        if (a.CanTrim(4+extra,(3.18+extra)*p)) {
                            a.Trim();
                            ++spent;
                        }
                    }
                    Assert::AreEqual(backlog,spent);
                }
                for (bool queued : {true,false}) {
                    TransitionFeed a;
                    a.i.captureHz=a.i.displayHz=rate;
                    a.Switch();
                    for (int n=0;n<int(6*rate);++n) {
                        a.Observe(3,queued?5:4,(queued?4.95:5.18)*p,2.32*p,7.66*p);
                        Assert::IsFalse(a.CanTrim(5,4.18*p));
                    }
                }
            }
        }

        TEST_METHOD(LateFlipOnlyRetiresTheQueuedPartOfASplitDelay) {
            // Dec 17 at 23:30:35. A period in the FIFO and another after
            // Present. Retire one source and preserve all four successors.
            for (int kind=0;kind<5;++kind) {
                TransitionFeed a;
                a.Observe(4,4,77.0,81.071,162.993);
                a.f.independentReturn=a.i.now+16683-80000;
                a.f.priorIndependentMs=129.576;
                a.Observe(3,5,95.0,78.284,163.024);
                bool verified=false;
                int spent=0;
                for (int n=0;n<360;++n) {
                    const bool queued=kind!=1 && !spent;
                    const double callback=queued && kind!=2 ? 95.0 : 79.0;
                    const double lead=kind==3 ? 72.0 : 63.6;
                    const double total=kind==4 ? 147.0 : (spent ? 146.32 : 163.0);
                    auto result=a.Observe(3,queued?5:4,callback,lead,total);
                    if (result && std::string(result)=="reserve_restored_extra_delay") verified=true;
                    if (a.CanTrim(5,75.91)) {
                        Assert::IsTrue(kind==0 && !spent);
                        Assert::IsFalse(a.CanTrim(4,75.91) || a.CanTrim(5,59.09));
                        a.Trim();
                        ++spent;
                    }
                }
                Assert::AreEqual(kind==0?1:0,spent);
                Assert::IsTrue(verified==(kind==0));
                Assert::IsFalse(a.transition.Active());
            }
        }

        TEST_METHOD(LateFlipRequiresDistinctVotesButCanUseTheNextReadyHead) {
            TransitionFeed a;
            a.Switch();
            Assert::IsFalse(a.High(5,99.38,152.78,12));
            auto next=[&] {
                ++a.i.source;
                a.i.now+=16683;
                a.transition.Observe(a.i,a.f,a.counts,true,false);
            };
            for (int n=0;n<31;++n) {
                next();
                Assert::IsFalse(a.CanTrim());
            }
            Assert::IsTrue(a.High());
            Assert::IsFalse(a.CanTrim(4));
            next();
            Assert::IsTrue(a.CanTrim());
            ++a.counts.gaps;
            next();
            Assert::IsFalse(a.CanTrim());
        }

        TEST_METHOD(FilmReturnUsesDisplayWaitAndPreCompositionTimingAtFourQueued) {
            // 23:18:03 to 23:18:09. Two stall recoveries left the FIFO on
            // target, but an extra refresh was spent inside the draw.
            for (int kind=0;kind<5;++kind) {
                TransitionFeed a;
                a.i.captureHz=a.i.displayHz=24;
                PassiveDisplayStatistics::FlipHistory history;
                for (int n=0;n<16;++n) {
                    a.Observe(3,4,174,117.326,296.409);
                    history.Record(a.f,24,1000000,4);
                }
                a.Observe(4,4,207.9,206.353,421.390);
                history.Record(a.f,24,1000000,0);
                a.i.now+=730000;
                a.i.source+=17;
                a.Observe(3,4,208.7,124.346,338.075);
                if (kind==2) ++a.f.revision;
                history.Record(a.f,24,1000000,4);
                if (kind==2) {
                    Assert::IsTrue(!a.f.independentReturn && !a.f.priorIndependentMs);
                    continue;
                }
                Assert::AreEqual(296.409,a.f.priorIndependentMs,0.001);
                Assert::IsFalse(a.transition.Active()); // sparse mode pair missed
                a.f.displayWaitMs=kind==1 ? 0 : 33;
                if (kind==3) a.f.priorIndependentMs=338.0;
                if (kind==4) a.f.priorIndependentMs=0;
                bool ready=false;
                for (int k=0;k<65;++k) {
                    a.f.callbackToDequeueMs=k%2 ? 170.141 : 167.046;
                    a.f.callbackToScreenMs=332.414;
                    a.Observe(3,4,k%2 ? 211.142 : 208.007,k%2 ? 124.346 : 121.254,338.075);
                    if (a.CanTrim(5,169.10,a.transition.ConfirmedDrawWait(a.i.source))) {
                        ready=true;
                        break;
                    }
                }
                Assert::IsTrue(ready==(kind==0));
                if (ready) {
                    a.Trim();
                    for (int k=0;k<45;++k) {
                        a.Observe(3,4,174,117.326,296.409);
                        Assert::IsFalse(a.CanTrim(5,170.0));
                    }
                    Assert::IsTrue(a.transition.Retired()==1 && !a.transition.Active());
                }
            }
        }

        TEST_METHOD(FilmReturnDoesNotSpendAnotherSourceOnResidualDrawTime) {
            TransitionFeed a;
            a.i.captureHz=a.i.displayHz=24;
            a.Observe(4,4,208,206.395,417.703);
            a.f.independentReturn=a.i.now+41666-80000;
            a.f.priorIndependentMs=292.629;
            a.Observe(3,4,249,120.875,376.039);
            a.f.displayWaitMs=32.8;
            bool verified=false;
            for (int n=0;n<144;++n) {
                const bool repaired=a.transition.Retired()!=0;
                a.f.callbackToDequeueMs=repaired?167.1:208.8;
                auto result=a.Observe(3,4,repaired?207.0:248.7,120.9,repaired?334.4:376.04);
                if (result && std::string(result)=="reserve_restored_extra_delay") verified=true;
                if (a.CanTrim(5,167.9,a.transition.ConfirmedDrawWait(a.i.source))) {
                    Assert::IsFalse(repaired);
                    a.Trim();
                }
            }
            Assert::IsTrue(verified && !a.transition.Active() && a.transition.Retired()==1);
        }

        TEST_METHOD(FilmReturnRetainsShortLeadWithoutStartupCallbackFields) {
            // 23:26:04, 23:26:05 and 23:26:08, VP_24. Both direct
            // measurements were outside the absolute startup band.
            for (int kind=0;kind<4;++kind) {
                TransitionFeed a;
                a.i.captureHz=a.i.displayHz=24;
                PassiveDisplayStatistics::FlipHistory history;
                for (int n=0;n<16;++n) {
                    a.Observe(3,4,180,90.499,269.968);
                    history.Record(a.f,24,1000000,kind==1 ? 0 : 4);
                }
                a.Observe(4,4,181.7,207.561,394.972);
                history.Record(a.f,24,1000000,0);
                a.i.now+=730000;
                a.i.source+=17;
                a.Observe(3,4,226.47,124.235,353.355);
                history.Record(a.f,24,1000000,4);
                Assert::AreEqual(kind==1 ? 0.0 : 269.968,a.f.priorIndependentMs,0.001);
                bool ready=false;
                for (int n=0;n<60;++n) {
                    a.f.displayWaitMs=kind==2 ? 0.0 : 34.833;
                    a.Observe(3,4,kind==3 ? 173.0 : 226.47,121.144,353.368);
                    if (a.CanTrim(5,184.5,a.transition.ConfirmedDrawWait(a.i.source))) {
                        ready=true;
                        break;
                    }
                }
                Assert::IsTrue(ready==(kind==0));
            }
        }

        TEST_METHOD(LateFlipNeedsActualChangeFreshDisplayAndIndependentCallbackEvidence) {
            TransitionFeed steady;
            Assert::IsFalse(steady.High());
            TransitionFeed reset;
            reset.Observe(4,4,68,80,153);
            ++reset.counts.cutoff;
            Assert::IsFalse(reset.High());
            TransitionFeed disabled;
            disabled.Observe(4,4,68,80,153);
            disabled.Observe(3,5,100,47,153,false,false);
            Assert::IsFalse(disabled.High());
            TransitionFeed startup;
            startup.Observe(3,5,100,47,153,true,true,true);
            Assert::IsFalse(startup.High());
            for (int k=0;k<9;++k) {
                TransitionFeed a;
                a.Switch();
                if (k==0) ++a.i.output.epoch;
                if (k==1) ++a.counts.gaps;
                if (k==2) ++a.i.source;
                if (k==3) a.counts.fresh=false;
                if (k==4) a.i.captureHz=a.i.displayHz=60;
                if (k==5) a.i.now+=6000000;
                if (k==6) ++a.counts.held;
                if (k==7) ++a.i.output.monitor;
                if (k==8) ++a.counts.cutoff;
                Assert::IsFalse(a.High());
            }
            TransitionFeed low;
            low.Switch();
            Assert::IsFalse(low.High(5,69,153));
            Assert::IsFalse(low.High(4,85,121.736));
            TransitionFeed composed;
            composed.Switch();
            for (int n=0;n<60;++n) {
                composed.Observe(4,5,100,80,153);
                Assert::IsFalse(composed.CanTrim());
            }
        }

        TEST_METHOD(ExtraRefreshAndVerificationScaleWithTheMatchedPeriod) {
            for (double hz : {10.0, 23.976, 24.0, 25.0, 29.97, 30.0, 47.952, 48.0, 50.0,
                              59.94, 60.0, 72.0, 100.0, 119.88, 120.0, 144.0, 240.0}) {
                Feed a;
                a.i.captureHz=hz;
                a.i.displayHz=hz*1.00005;
                a.i.depth=a.i.output.reserve=hz==50.0 ? 9 : 4;
                const double p=1000.0/a.i.displayHz;
                const double total=(a.i.depth+4.35)*p;
                Assert::IsTrue(a.Run(50,3.78*p,total)==Result::CheckSpare);
                Assert::IsTrue(a.policy.SameRate(hz,a.i.displayHz) && a.Take());
                a.policy.CheckedSpare(true,a.i.output,a.i.now+12000);
                Assert::IsTrue(a.Run(50,2.78*p,total-p)==Result::Verified);
                Assert::IsFalse(a.policy.Active(a.counts.cutoff));
            }
        }
        TEST_METHOD(EpsonFilmPhaseVariationIsNormalAtFourFrames) {
            const double samples[][2]={{125.16,298.616},{106.62,279.810},{101.58,274.088},{112.08,284.734}};
            for (const auto& row : samples) {
                Feed a;
                a.i.captureHz=a.i.displayHz=24000.0/1001;
                Assert::IsTrue(a.Run(50,row[0],row[1])==Result::Normal);
                Assert::IsFalse(a.Take());
            }
        }
        TEST_METHOD(MatchedClocksMustAlsoMatchTheRecordedDelayRate) {
            using PresentationConfig::SameCaptureMode;
            for (double hz : {24000.0/1001,24.0,25.0,30000.0/1001,30.0,48.0,50.0,
                    60000.0/1001,60.0,100.0,120.0,144.0,240.0}) {
                Assert::IsTrue(SameCaptureMode(hz,hz*1.00019,hz));
                Assert::IsFalse(SameCaptureMode(hz,hz*1.00021,hz));
                Assert::IsFalse(SameCaptureMode(hz,hz,hz*1.001));
                Assert::IsFalse(SameCaptureMode(hz,hz,0));
            }
            Assert::IsFalse(SameCaptureMode(60,60,60000.0/1001));
            Assert::IsFalse(SameCaptureMode(24,24,24000.0/1001));
            Assert::IsFalse(SameCaptureMode(9,9,9));
            Assert::IsFalse(SameCaptureMode(241,241,241));
        }
        TEST_METHOD(StartupFlipRateSwitchInvalidatesPendingAndVerification) {
            Feed a;
            a.Request();
            Assert::IsFalse(a.policy.SameRate(60.0,60.0));
            Assert::IsFalse(a.policy.SameRate(59.94,60.0));
            Assert::IsFalse(a.Take(a.policy.SameRate(24.0,24.0)));
            Feed b;
            b.CheckSpare();
            b.i.captureHz=b.i.displayHz=50;
            Assert::IsTrue(b.Step()==Result::Inconclusive);
            Feed c;
            c.Run(20);
            c.i.captureHz=c.i.displayHz=24;
            Assert::IsTrue(c.Step()==Result::Inconclusive);
        }
        TEST_METHOD(DelayActionsRequireFreshStableDistinctObservationsOnOneOutput) {
            for (int change=0; change<14; ++change) {
                SettledVideoDelay window;
                ObservedVideoDelayV1 s{};
                s.counts.cutoff=1000; s.counts.fresh=true; s.counts.intervals=32;
                s.generation=1; s.epoch=1; s.chain=2; s.monitor=3; s.mode=3;
                s.source=21; s.frequency=1000; s.screen=1300; s.hz=23.976; s.totalMs=275;
                Assert::AreEqual(0,window.Observe(s));
                window.Arm(1000);
                auto next=[&]() { ++s.source; s.screen+=1000; return window.Observe(s); };
                Assert::AreEqual(0,next());
                Assert::AreEqual(0,window.Observe(s));
                Assert::AreEqual(0,next());
                switch (change) {
                case 0: ++s.epoch; break;
                case 1: ++s.monitor; break;
                case 2: ++s.generation; break;
                case 3: ++s.viewport; break;
                case 4: ++s.chain; break;
                case 5: ++s.mode; break;
                case 6: ++s.counts.gaps; break;
                case 7: s.totalMs+=41; break;
                case 8: ++s.revision; break;
                case 9: s.hz=24; break;
                case 10: s.screen+=3000; break;
                case 11: ++s.counts.held; break;
                case 12: ++s.counts.repeated; break;
                case 13: ++s.counts.discarded; break;
                }
                Assert::AreEqual(0,next());
                const int expected=int(s.totalMs);
                s.totalMs+=1.5;
                Assert::AreEqual(0,next());
                s.totalMs-=2;
                Assert::AreEqual(expected,next());
                Assert::IsFalse(window.Pending());
                Assert::AreEqual(0,next());
                window.Arm(3000);
                for (int i=0;i<4;++i) Assert::AreEqual(0,next());
                s.counts.cutoff=3000; s.counts.fresh=false;
                for (int i=0;i<4;++i) Assert::AreEqual(0,next());
                s.counts.fresh=true; s.totalMs=120;
                Assert::AreEqual(0,next());
                Assert::AreEqual(0,next());
                Assert::AreEqual(120,next());
            }
        }
        TEST_METHOD(InputSignalIdentitySurvivesFrameQueueCopies)
        {
            int pixels=0;
            VideoFrame a(&pixels,1,123,nullptr);
            a.SetInputSignalGeneration(51);
            VideoFrame b(a),c;
            c=b;
            Assert::IsTrue(b.InputSignalGeneration()==51 && c.InputSignalGeneration()==51);
        }
        TEST_METHOD(SettledQueueRechecksAfterWarmupWithoutReplayingHistoricHolds)
        {
            using Check=Policy::SettledQueue;
            using R=Check::Result;
            for (int test=0;test<12;++test) {
                Check v;
                Policy::Submission i{{1,3,7,0,44,33,3},310,5000000,1000000,23.976,23.976,3,3,true};
                Policy::Delay f{};
                f.generation=1; f.epoch=3; f.revision=7; f.chain=44; f.source=300;
                f.screen=4800000; f.phaseSince=f.stableSince=f.offTargetSince=3200000;
                f.mode=3; f.reserve=3; f.leadMs=128;
                f.totalMs=test==0?272.392:271.068;
                f.callbackToScreenMs=f.totalMs-5.7; f.callbackToDequeueMs=125.45;
                DisplayCountersV1 c{}; c.fresh=true; c.cutoff=2800000; c.held=test?1:0;
                if(test==2) f.mode=4;
                if(test==3) ++f.chain;
                if(test==4) f.phaseSince=4200000;
                if(test==5) --i.depth;
                if(test==6) c.error=1;
                if(test==7) f.offTargetSince=0;
                if(test==8) {f.totalMs-=41.708; f.callbackToScreenMs-=41.708;}
                if(test>=10) {
                    i.displayHz=i.captureHz=59.941;
                    i.depth=i.output.reserve=f.reserve=4;
                    f.totalMs=132.835; f.callbackToScreenMs=128.553;
                    f.callbackToDequeueMs=test==10?78.681:83.5;
                    f.leadMs=48.486;
                }
                const auto d=v.Observe(c.cutoff,i,f,c,0);
                if((test>=2 && test<=8) || test==11) {
                    Assert::IsTrue(d==(test==8?R::Keep:R::Waiting) && !v.Ready(i.source));
                    continue;
                }
                Assert::IsTrue(d==R::Advance && v.Ready(i.source));
                v.Advanced(i.now);
                Assert::IsFalse(v.Ready(i.source));
                f.source+=48; i.source+=48; i.now+=2000000; f.screen+=2000000;
                f.stableSince=5200000;
                if(test!=9){f.totalMs-=1000/i.displayHz; f.callbackToScreenMs-=1000/i.displayHz;}
                Assert::IsTrue(v.Observe(c.cutoff,i,f,c,0)==(test==9?R::Unverified:R::Verified));
                Assert::IsTrue(v.Watching(c.cutoff,i.now));
                Assert::IsTrue(v.Attempts()==1);
                if (test==9) {
                    for(unsigned n=2;n<=4;++n) {
                        i.now+=2000000; f.screen+=2000000; i.source+=48; f.source+=48;
                        f.offTargetSince=f.stableSince=f.screen-1500000;
                        const auto next=v.Observe(c.cutoff,i,f,c,0);
                        if(n==4) { Assert::IsTrue(next==R::Limit); break; }
                        Assert::IsTrue(next==R::Advance);
                        v.Advanced(i.now);
                        ++i.source; ++f.source;
                        Assert::IsTrue(v.Observe(c.cutoff,i,f,c,0)==R::Waiting);
                        i.now+=2000000; f.screen+=2000000; i.source+=48; f.source+=48;
                        f.stableSince=f.screen-1500000;
                        Assert::IsTrue(v.Observe(c.cutoff,i,f,c,0)==R::Unverified);
                    }
                    Assert::IsTrue(v.Attempts()==3);
                } else {
                    i.now+=10000000; f.screen+=10000000; i.source+=240; f.source+=240;
                    Assert::IsTrue(v.Observe(c.cutoff,i,f,c,0)==R::Stable);
                }
                Assert::IsFalse(v.Watching(c.cutoff,i.now));
                Assert::IsTrue(v.Watching(i.now,i.now));
            }
        }
        TEST_METHOD(EarlySignalReserveHandlesStartAndSameFormatReacquireWithoutScene)
        {
            for (double hz : {23.976,24.0,25.0,29.97,30.0,48.0,50.0,59.94,60.0,120.0}) {
                Feed a;
                Policy::EarlyReserve s;
                for (uint64_t signal : {1,2}) {
                    const int64_t now = signal * 10000000;
                    Assert::IsTrue(s.Active(signal,now,1000000,true));
                    for (int n=0;n<10;++n)
                        Assert::IsFalse(s.Observe(a.i.output,100+n,hz,5,4.03*1000/hz,true));
                    s.Recovered(now+200000); // early prime completed before reveal
                    Assert::IsTrue(s.Active(signal,now+3300000,1000000,true));
                    // Replayed oldest-at-dequeue from the Epson, sources 5293..5296.
                    uint64_t source=5293;
                    for (double ms : {82.065,83.044,81.378,83.467}) {
                        Assert::IsTrue(s.Observe(a.i.output,source,hz,5,ms*59.94/hz,true)==(source==5296));
                        ++source;
                    }
                    s.Complete(now+3500000);
                    ++a.i.output.generation;
                    Assert::IsFalse(s.Active(signal,now+3600000,1000000,true));
                    Assert::IsFalse(s.Active(signal-1,now+3700000,1000000,true));
                }
            }
        }
        TEST_METHOD(QueueDelayChecksAreIndependentAcrossSignalsAndPresentationChanges)
        {
            for (bool startup : {false,true}) for (bool presentation : {false,true}) {
                Feed a;
                Policy::EarlyReserve s;
                const auto o = a.i.output;
                s.Surface(o,2560,1440,1000,1000,presentation);
                Assert::IsTrue(s.Active(1,1000,1000,startup) == startup);
                Assert::IsFalse(s.Active(1,6200,1000,startup));
                s.Surface(o,3840,2160,7000,1000,presentation);
                Assert::IsTrue(s.Active(1,7100,1000,startup) == presentation);
                Assert::IsFalse(s.Active(1,8100,1000,startup));
                s.Flip(9000,1000,presentation);
                Assert::IsTrue(s.Active(1,9100,1000,startup) == presentation);
                Assert::IsTrue(s.Active(2,9200,1000,startup) == startup);
                Assert::IsTrue(s.Active(2,9300,1000,startup) == startup);
            }
        }
        TEST_METHOD(SurfaceAndFlipTransitionsOpenOneShortCheckWithoutSceneOrQueueReset)
        {
            Feed a;
            Policy::EarlyReserve s;
            auto& o=a.i.output;
            s.Surface(o,2560,1440,1000,1000);
            Assert::IsTrue(s.Active(1,1000,1000,true));
            Assert::IsFalse(s.Active(1,6000,1000,true));
            ++o.epoch;
            ++o.revision;
            s.Surface(o,2560,1440,7000,1000);
            Assert::IsFalse(s.Active(1,7000,1000,true));
            for (int n=0;n<5;++n) {
                const int now=8000+2000*n;
                if(n==2) ++o.monitor;
                if(n==3) ++o.chain;
                if(n==4) s.Flip(now,1000);
                else s.Surface(o,n==0?640:2560,n==0?360:1440,now,1000);
                Assert::IsTrue(s.Active(1,now,1000,true));
                for (int k=0;k<4;++k)
                    Assert::IsTrue(s.Observe(o,80+k,59.94,5,82,true)==(k==3));
                s.Complete(now+100);
                s.Flip(now+10,1000); // late notification of the same incident
                Assert::IsFalse(s.Active(1,now+130,1000,true));
            }
            s.Flip(20000,1000);
            Assert::IsFalse(s.Active(1,21000,1000,true));
        }
        TEST_METHOD(SuccessiveHeldRefreshesRequireFreshEvidenceWithinOriginalSignalWindow)
        {
            for (double hz : {23.976,24.0,25.0,29.97,30.0,50.0,59.94,60.0}) {
                Feed a;
                Policy::EarlyReserve s;
                const auto o=a.i.output;
                Assert::IsTrue(s.Active(1,1000,1000,true));
                for (int step=0; step<3; ++step) {
                    const int64_t now=3500+step*700;
                    Assert::IsTrue(s.Active(1,now,1000,true));
                    // Two separate holds 0.68 seconds apart on the Epson.
                    for (int n=0; n<4; ++n)
                        Assert::IsTrue(s.Observe(o,140+step*16+n,hz,5,4900/hz,true)==(n==3));
                    s.Repaired(now);
                    Assert::IsTrue(s.Active(1,now+1,1000,true)==(step<2));
                }
                Assert::IsFalse(s.Active(1,5999,1000,true));
                Assert::IsTrue(s.Active(2,7000,1000,true));
                s.Repaired(11900);
                Assert::IsTrue(s.Active(2,11999,1000,true));
                Assert::IsFalse(s.Active(2,12000,1000,true));
                s.Flip(14000,1000);
                Assert::IsTrue(s.Active(2,14100,1000,true));
                s.Repaired(14200);
                Assert::IsFalse(s.Active(2,14300,1000,true));
            }
        }
        TEST_METHOD(EpsonPhaseOffsetStillRecoversBeforeWarmupEnds)
        {
            Feed a;
            Policy::EarlyReserve s;
            const auto o=a.i.output;
            Assert::IsTrue(s.Active(1,1000,1000,true));
            for(int i=338;i<=340;++i) s.AtTarget(o,i,59.94,57.6);
            for (int i=0;i<16;++i)
                Assert::IsFalse(s.Observe(o,341+i,59.94,5,66.937,true));
            uint64_t source=357;
            for(double ms : {74.235,74.423,74.306,74.137}) {
                Assert::IsTrue(s.Observe(o,source,59.94,5,ms,true)==(source==360));
                ++source;
            }
            s.Complete(3000);
            for(int i=399;i<=401;++i) s.AtTarget(o,i,59.94,65.8);
            s.Flip(3500,1000);
            for (int i=0;i<16;++i)
                Assert::IsFalse(s.Observe(o,402+i,59.94,5,74.1,true));
            Assert::IsTrue(s.Active(2,6000,1000,true));
            // No at-target history on this signal. Require longer persistence.
            for(int i=0;i<8;++i)
                Assert::IsTrue(s.Observe(o,419+i,59.94,5,74.1,true)==(i==7));
        }
        TEST_METHOD(EpsonLastLateCreditBeforeFlipDoesNotHideTheQueueStep)
        {
            Feed a;
            Policy::EarlyReserve s;
            const auto o=a.i.output;
            Assert::IsTrue(s.Active(1,1000,1000,true));
            Assert::IsFalse(s.Active(1,6200,1000,true));
            uint64_t source=986;
            for (double ms : {50.870,51.471,51.004,50.349,51.127,58.475})
                s.AtTarget(o,source++,59.94,ms);
            s.Flip(7000,1000);
            Assert::IsTrue(s.Active(1,7200,1000,true));
            Assert::IsFalse(s.Observe(o,source++,59.94,5,70.409,false));
            for(double ms : {70.174,70.573,70.624,70.457}) {
                Assert::IsTrue(s.Observe(o,source,59.94,5,ms,true)==(source==996));
                ++source;
            }
            s.Complete(7300);
            s.Flip(7250,1000);
            Assert::IsFalse(s.Active(1,7400,1000,true));
        }
        TEST_METHOD(EarlyReserveRejectsWobbleInterruptedEvidenceAndLateSurplus)
        {
            for (int kind=0;kind<10;++kind) {
                Policy::EarlyReserve s;
                Feed a;
                Assert::IsFalse(s.Active(0,1000,1000,true));
                Assert::IsTrue(s.Active(7,1000,1000,true));
                for(int i=0;i<6;++i) {
                    if(i==3) {
                        if(kind==0) ++a.i.output.revision;
                        if(kind==1) ++a.i.output.generation;
                        if(kind==2) ++a.i.output.epoch;
                        if(kind==3) ++a.i.output.chain;
                        if(kind==4) ++a.i.source;
                        if(kind==5) a.i.captureHz=60;
                        if(kind==6) Assert::IsTrue(s.Active(8,2000,1000,true));
                    }
                    Assert::IsFalse(s.Observe(a.i.output,++a.i.source,a.i.captureHz,
                        kind==7 && i==3 ? 4 : 5,kind==8 && i==3 ? 67 : 81,kind!=9 || i!=3));
                }
                const uint64_t input=kind==6 ? 8 : 7;
                Assert::IsFalse(s.Active(input,7000,1000,true));
                Assert::IsFalse(s.Active(input,7001,1000,true));
                Assert::IsFalse(s.Active(9,7002,1000,false));
                Assert::IsFalse(s.Active(9,7003,1000,true));
            }
        }
        TEST_METHOD(OnlyLiveBoundarySurplusCanReopenReserveChecks)
        {
            for (double hz : {23.976,24.0,25.0,29.97,30.0,48.0,50.0,59.94,60.0,120.0}) {
                Feed a;
                a.i.captureHz=a.i.displayHz=hz;
                a.i.depth=5;
                a.counts.fresh=false; // the observer has just reset
                Assert::IsTrue(a.Step()==Result::CheckReserve);
                Assert::IsFalse(a.policy.Pending());
                Assert::IsTrue(a.Step()==Result::Waiting);
                a.i.depth=4; a.counts.fresh=true;
                const auto p=1000.0/hz;
                Assert::IsTrue(a.Run(50,2.8*p,7.5*p)==Result::Normal);
                a.i.depth=5;
                Assert::IsTrue(a.Step()==Result::Waiting);
                a.counts.cutoff=a.i.now;
                Assert::IsTrue(a.Step()==Result::CheckReserve);
            }
        }
        TEST_METHOD(NoReserveCheckOnLateSurplusOrIneligibleWarmup)
        {
            for (int kind=0;kind<9;++kind) {
                Feed a;
                a.i.depth=5;
                if (kind==0) a.i.depth=4;
                if (kind==1) a.i.depth=3;
                if (kind==2) a.i.eligible=false;
                if (kind==3) a.i.slots=2;
                if (kind==4) a.i.captureHz=60;
                if (kind==5) a.i.output.chain=0;
                if (kind==6) a.i.output.monitor=0;
                if (kind==7) a.i.now+=151000;
                if (kind==8) a.i.displayHz=0;
                Assert::IsTrue(a.Step()==Result::Waiting);
                a.i.depth=5;
                Assert::IsTrue(a.Step()==Result::Waiting);
            }
        }
        TEST_METHOD(MatchedFilmShortPresentLeadCanLearnOnlyTheProvenFullReserve) {
            for (double hz : {24000.0/1001, 23.97649, 24.0}) {
                Feed a;
                a.i.captureHz=a.i.displayHz=hz;
                a.f.reserve=4;
                a.f.stableSince=a.f.phaseSince=a.counts.cutoff;
                a.f.stableTotalMs=263.525;
                a.f.callbackToDequeueMs=167.319;
                a.f.callbackToScreenMs=259.597;
                Assert::IsTrue(a.Run(24,90.209,263.525)==Result::Waiting);
                Assert::IsFalse(a.policy.AllowsLearning(a.counts.cutoff,a.f,hz,4));
                Assert::IsTrue(a.Run(25,90.209,263.525)==Result::Normal);
                Assert::IsTrue(a.policy.AllowsLearning(a.counts.cutoff,a.f,hz,4));
                Assert::IsFalse(a.policy.Pending() || a.policy.SourcePending());
                // The same direct path can then jump two display refreshes.
                a.f.leadMs=174.324;
                a.f.stableTotalMs=a.f.totalMs=347.691;
                a.f.callbackToDequeueMs=167.366;
                a.f.callbackToScreenMs=343.737;
                Assert::IsFalse(a.policy.AllowsLearning(a.counts.cutoff,a.f,hz,4));
            }
        }
        TEST_METHOD(LateFullFilmProofCanRecoverAnInconclusiveStartWithoutOpeningASecondTicket) {
            Feed a;
            a.i.captureHz=a.i.displayHz=23.97649;
            a.f.reserve=4;
            a.f.stableSince=a.f.phaseSince=a.counts.cutoff;
            a.f.stableTotalMs=263.525;
            a.f.callbackToDequeueMs=167.319;
            a.f.callbackToScreenMs=259.597;
            a.f.mode=8; // composed presentation cannot establish the independent-flip phase
            Assert::IsTrue(a.Run(180,90.209,263.525)==Result::Inconclusive);
            Assert::IsTrue(Policy::DelayBand(a.f,a.i.displayHz,4)==0);
            a.f.mode=3;
            a.f.phaseSince=a.f.stableSince=a.f.screen;
            Assert::IsFalse(a.policy.AllowsLearning(a.counts.cutoff,a.f,a.i.displayHz,4));
            a.Step(90.209,263.525);
            Assert::IsTrue(a.policy.AllowsLearning(a.counts.cutoff,a.f,a.i.displayHz,4));
            Assert::IsFalse(a.policy.Active(a.counts.cutoff));
            // Similar phase at a non-film rate still uses the prior policy.
            for (double hz : {25.0, 29.97, 50.0, 59.94, 60.0}) {
                auto f=a.f;
                const double scale=a.i.displayHz/hz;
                f.leadMs*=scale; f.totalMs*=scale; f.stableTotalMs*=scale;
                f.callbackToDequeueMs*=scale; f.callbackToScreenMs*=scale;
                Assert::IsFalse(a.policy.AllowsLearning(a.counts.cutoff,f,hz,4));
            }
        }
        TEST_METHOD(ShortFilmLeadRejectsMissingNoisyAndUnpairedEvidence) {
            for (int kind=0;kind<15;++kind) {
                Feed a;
                a.i.captureHz=a.i.displayHz=24000.0/1001;
                a.f.reserve=4;
                a.f.stableSince=a.f.phaseSince=a.counts.cutoff;
                double lead=90.209,total=263.525;
                a.f.callbackToDequeueMs=167.319;
                a.f.callbackToScreenMs=259.597;
                switch (kind) {
                case 0: a.f.reserve=5; break;
                case 1: a.f.stableSince=0; break;
                case 2: a.f.phaseSince=0; break;
                case 3: a.f.needsReprime=true; break;
                case 4: a.f.uncertainPhase=true; break;
                case 5: a.f.heldAt=1; break;
                case 6: a.f.offTargetSince=1; break;
                case 7: a.f.callbackToDequeueMs=160; break;
                case 8: a.f.callbackToScreenMs=0; break;
                case 9: a.f.callbackToScreenMs=266; break;
                case 10: a.f.callbackToDequeueMs=170; break; // Present before dequeue
                case 11: break; // unstable age below
                case 12: total+=1001.0/24; a.f.callbackToScreenMs+=1001.0/24; break;
                case 13: lead=82.0; break;
                case 14: lead=86.0; total=258.0; a.f.callbackToScreenMs=254.0; break;
                }
                a.f.stableTotalMs=total+(kind==11 ? 4.0 : 0.0);
                Assert::IsTrue(a.Run(180,lead,total)==Result::Inconclusive);
                Assert::IsFalse(a.policy.SourcePending() || a.policy.Pending() ||
                    a.policy.AllowsLearning(a.counts.cutoff,a.f,a.i.displayHz,4));
            }
        }
        TEST_METHOD(EpsonLateCapturePhaseDoesNotBecomeAQueueCorrection) {
            for (double hz : {24000.0/1001, 24.0, 25.0, 29.97, 30.0, 50.0, 59.94, 60.0}) {
                Feed a;
                a.i.captureHz=a.i.displayHz=hz;
                const auto scale=(24000.0/1001)/hz;
                const double p=1000.0/hz;
                const size_t reserve=hz==50.0 ? 9 : 4;
                const double shift=(reserve-4)*p;
                a.i.depth=a.i.output.reserve=a.f.reserve=reserve;
                a.f.stableSince=a.counts.cutoff;
                a.f.callbackToDequeueMs=168.5*scale+shift;
                a.f.callbackToScreenMs=329.8*scale+shift;
                a.i.callbackAgeMs=209.5*scale+shift;
                Assert::IsTrue(a.Run(55,120.289*scale,335.278*scale+shift)==Result::Normal);
                Assert::IsFalse(a.policy.SourcePending() || a.policy.Pending());
                Assert::IsTrue(a.policy.AllowsLearning(a.counts.cutoff,a.f,hz,reserve));
                // A later extra frame must not inherit the original decision.
                a.f.totalMs+=p;
                a.f.callbackToScreenMs+=p;
                Assert::IsFalse(a.policy.AllowsLearning(a.counts.cutoff,a.f,hz,reserve));
            }
        }
        TEST_METHOD(LatePhaseRequiresAlignedDirectCallbackAndDequeueEvidence) {
            for (int kind=0;kind<10;++kind) {
                Feed a;
                a.i.captureHz=a.i.displayHz=24000.0/1001;
                a.f.reserve=4; a.f.stableSince=a.counts.cutoff;
                a.f.callbackToDequeueMs=168.5;
                a.f.callbackToScreenMs=329.8;
                a.i.callbackAgeMs=209.5;
                switch (kind) {
                case 0: a.f.callbackToScreenMs=0; break;
                case 1: a.f.callbackToScreenMs=334.0; break; // callback itself over budget
                case 2: a.f.callbackToDequeueMs=179.0; break; // late before draw
                case 3: a.f.callbackToScreenMs=310; break; // implausible delivery gap
                case 4: a.f.callbackToScreenMs=336; break;
                case 5: a.f.reserve=5; break;
                case 6: a.f.needsReprime=true; break;
                case 7: a.f.stableSince=0; break;
                case 8: a.f.callbackToDequeueMs=165.0; break; // draw longer than one period
                case 9: a.f.callbackToDequeueMs=NAN; break;
                }
                Assert::IsTrue(a.Run(180,120.289,335.278)==Result::Inconclusive);
                Assert::IsFalse(a.policy.Pending() || a.policy.SourcePending() ||
                    a.policy.AllowsLearning(a.counts.cutoff,a.f,a.i.displayHz,4));
            }
        }
        TEST_METHOD(RealSurplusCannotUseTheLatePhaseException) {
            for (bool windows : {true,false}) {
                Feed a;
                a.i.captureHz=a.i.displayHz=24000.0/1001;
                a.f.reserve=4; a.f.stableSince=a.counts.cutoff;
                a.f.callbackToDequeueMs=windows ? 167.0 : 179.0;
                a.f.callbackToScreenMs=340.9;
                a.i.callbackAgeMs=windows ? 178.5 : 220.1;
                auto result=a.Run(55,windows ? 162.5 : 121.0,346.43);
                Assert::IsTrue(result==(windows ? Result::CheckSpare : Result::CheckSource));
                Assert::IsFalse(a.policy.AllowsLearning(a.counts.cutoff,a.f,a.i.displayHz,4));
            }
        }

        TEST_METHOD(StartupExtraSourceWithNormalFlipLeadNeedsTwoClocksAndVerification) {
            for (double hz : {24000.0/1001, 24.0, 30.0, 50.0, 59.94}) {
                Feed a;
                a.i.captureHz=a.i.displayHz=hz;
                const double p=1000.0/hz;
                a.i.callbackAgeMs=5.25*p;
                Assert::IsTrue(a.Run(55,2.90*p,8.31*p)==Result::CheckSource);
                Assert::IsTrue(a.policy.SourcePending() && !a.policy.Pending());
                const auto ticket=a.counts.cutoff;
                Assert::IsFalse(a.policy.AllowsLearning(ticket,a.f,hz,4));
                auto ready=[&](size_t depth,double age) {
                    return a.policy.CanAdvanceSource(ticket,a.i.output,a.i.source,depth,age*p,hz);
                };
                Assert::IsTrue(ready(5,4.25));
                Assert::IsFalse(ready(4,4.25) || ready(6,4.25) || ready(5,3.9) || ready(5,5.1));
                Assert::IsFalse(a.policy.CanAdvanceSource(ticket+1,a.i.output,a.i.source,5,4.25*p,hz));
                Assert::IsFalse(a.policy.CanAdvanceSource(ticket,a.i.output,a.i.source+1,5,4.25*p,hz));
                Assert::IsFalse(a.policy.CanAdvanceSource(ticket,a.i.output,a.i.source,5,4.25*p,hz*2));
                a.policy.CheckedSource(true,a.i.now+1000);
                Assert::IsFalse(ready(5,4.25));
                ++a.i.source;
                a.i.callbackAgeMs=4.25*p;
                Assert::IsTrue(a.Run(55,2.90*p,7.31*p)==Result::Verified);
                Assert::IsTrue(a.policy.AllowsLearning(ticket,a.f,hz,4));
            }
        }
        TEST_METHOD(StartupAmbiguousAgeCannotRetireOrBecomeSceneTarget) {
            Feed a;
            a.i.captureHz=a.i.displayHz=23.976;
            a.i.callbackAgeMs=177;
            Assert::IsTrue(a.Run(180,121,347)==Result::Inconclusive);
            Assert::IsFalse(a.policy.SourcePending());
            Assert::IsFalse(a.policy.AllowsLearning(a.counts.cutoff,a.f,23.976,4));
            for (bool advanced : {true,false}) {
                Feed b;
                b.i.captureHz=b.i.displayHz=23.976;
                b.i.callbackAgeMs=219;
                Assert::IsTrue(b.Run(55,121,347)==Result::CheckSource);
                b.policy.CheckedSource(advanced,b.i.now+1000);
                if (advanced) Assert::IsTrue(b.Run(55,121,347)==Result::StillHigh);
                Assert::IsFalse(b.policy.SourcePending() || b.policy.Active(b.counts.cutoff));
                Assert::IsFalse(b.policy.AllowsLearning(b.counts.cutoff,b.f,23.976,4));
            }
        }

        TEST_METHOD(EpsonSourceSurplusMustClearBeforeOnePresentationAttempt) {
            Feed a;
            a.i.depth=5;
            Assert::IsTrue(a.Step(63,156.1)==Result::CheckReserve);
            Assert::IsTrue(a.Run(83,63,156.1)==Result::Waiting);
            a.i.depth=4;
            a.i.source++;
            a.Request();
            Assert::IsTrue(a.Take());
            a.policy.CheckedSpare(true,a.i.output,a.i.now+13000);
            Assert::IsTrue(a.policy.Verifying());
            Assert::IsTrue(a.Run(45,46.8,124.7)==Result::Verified);
            Assert::IsFalse(a.policy.Active(a.counts.cutoff));
            Assert::IsTrue(a.Run(50)==Result::Waiting && !a.policy.Pending());
        }
        TEST_METHOD(StartupCannotVerifyAcrossReplacedChainOrEpoch) {
            for (int kind=0;kind<2;++kind) {
                Feed a;
                a.Request();
                Assert::IsTrue(a.Take());
                if (kind) ++a.i.output.epoch;
                else ++a.i.output.chain;
                a.policy.CheckedSpare(true,a.i.output,a.i.now+1000);
                Assert::IsFalse(a.policy.Verifying());
            }
        }
        TEST_METHOD(HealthyStartupClosesWindowAndIgnoresLaterDrift) {
            Feed a;
            Assert::IsTrue(a.Run(50,46.8,124.7)==Result::Normal);
            ++a.i.output.revision; ++a.i.output.epoch; ++a.i.output.generation;
            Assert::IsTrue(a.Run(100)==Result::Waiting && !a.policy.Pending());
            Assert::IsFalse(a.policy.Active(0));
            a.counts.cutoff=a.i.now;
            a.Request();
        }
        TEST_METHOD(SpareCreditCheckCannotLoopOrClaimUnverifiedSuccess) {
            for (int kind=0;kind<5;++kind) {
                Feed a;
                a.CheckSpare(kind!=0);
                if (kind==1) Assert::IsTrue(a.Run()==Result::StillHigh);
                if (kind==2) Assert::IsTrue(a.Run(44,47.4,130.75)==Result::Inconclusive);
                if (kind==3) {
                    a.counts.fresh=false;
                    Assert::IsTrue(a.Run(115)==Result::Inconclusive);
                }
                if (kind==4) {
                    ++a.i.output.revision;
                    Assert::IsTrue(a.Step()==Result::Inconclusive);
                }
                Assert::IsFalse(a.policy.Active(a.counts.cutoff));
                Assert::IsTrue(a.Run(70)==Result::Waiting && !a.policy.Pending());
            }
        }
        TEST_METHOD(NoStartupAdjustmentOnWrongPathOrUncorroboratedAge) {
            for (int kind=0;kind<13;++kind) {
                Feed a;
                if (kind==0) a.f.mode=4;
                if (kind==1) a.i.slots=2;
                if (kind==2) a.i.captureHz=60;
                if (kind==3) { a.i.captureHz=23.976; a.i.displayHz=24.0; }
                if (kind==4) a.i.eligible=false;
                if (kind==5) a.i.depth=3;
                if (kind==6) a.counts.error=4;
                if (kind==7) a.counts.fresh=false;
                if (kind==8) a.i.output.monitor=0;
                if (kind==9) a.i.output.chain=0;
                if (kind==10) a.i.displayHz=NAN;
                const auto result=a.Run(170,kind==11?47:63,kind==12?124.7:139.5);
                Assert::IsTrue(result==Result::Inconclusive && !a.policy.Pending());
            }
        }
        TEST_METHOD(InterruptedEvidenceNeedsNewStableWindowAndDuplicateReportsCannotVote) {
            for (int kind=0;kind<9;++kind) {
                Feed a;
                Assert::IsTrue(a.Run(26)==Result::Waiting);
                if (kind==0) ++a.counts.gaps;
                if (kind==1) ++a.counts.discarded;
                if (kind==2) ++a.counts.held;
                if (kind==3) ++a.counts.repeated;
                if (kind==4) ++a.i.source;
                if (kind==5) a.i.depth=5;
                if (kind==6) a.f.mode=4;
                if (kind==7) a.i.now+=2000000;
                if (kind==8) {
                    for (int k=0;k<50;++k) {
                        a.i.now+=20000; ++a.i.source;
                        Assert::IsTrue(a.policy.Observe(a.counts.cutoff,a.i,a.f,a.counts)==Result::Waiting);
                    }
                }
                Assert::IsTrue(a.Step()==Result::Waiting);
                a.f.mode=3; a.i.depth=4;
                Assert::IsTrue(a.Run(12)==Result::Waiting);
                a.Request();
            }
        }
        TEST_METHOD(StartupRecheckCancelsStaleReplacedOrAlreadyCorrectedEvidence) {
            for (int kind=0;kind<14;++kind) {
                Feed a;
                a.Request();
                if (kind==0) ++a.f.chain;
                if (kind==1) ++a.f.epoch;
                if (kind==2) ++a.f.generation;
                if (kind==3) ++a.f.viewport;
                if (kind==4) ++a.f.revision;
                if (kind==5) ++a.counts.gaps;
                if (kind==6) ++a.counts.held;
                if (kind==7) ++a.counts.discarded;
                if (kind==8) a.f.mode=4;
                if (kind==9) a.i.now+=120000;
                if (kind==10) a.counts.fresh=false;
                if (kind==11) a.f.leadMs=47;
                if (kind==12) a.counts.cutoff++;
                Assert::IsFalse(a.Take(kind!=13));
                Assert::IsFalse(a.policy.Pending());
            }
        }
    };
}

#include <vprenderer/SmoothMotionStartup.h>

namespace Tests
{
    TEST_CLASS(SmoothMotionStartupTests) {
        using Policy=SmoothMotionStartup;
        using Result=Policy::Result;
        struct Feed {
            Policy policy;
            int64_t ticket=1000000;
            Policy::Submission s{{7,2,11,4,123,321,4},600,1000000,1000000,24,59.951,4,3,true};
            Policy::Receipt receipt{};
            Policy::Delay f{};
            DisplayCountersV1 counts{};
            unsigned verified=0;
            bool ongoing=true;
            Feed() {
                counts.cutoff=ticket;
                counts.fresh=true;
                counts.intervals=counts.displayed=200;
            }
            Result Step(double excess=41.667,double lead=35,int fault=0) {
                const double p=1000./s.captureHz;
                const auto prior=receipt;
                const double backlog=3*p+excess;
                s.now+=std::llround(1000*p);
                ++s.source;
                s.depth=excess>p*.85 ? 4:3;
                receipt={s.source-2,s.now,s.now-10000-std::llround(1000*backlog),
                    s.now-10000,2*p,s.depth};
                if(fault==1) receipt.historyMs=0;
                if(fault==2) ++receipt.selected;
                if(fault==3) receipt.depth=s.depth=3;
                f.generation=s.output.generation;
                f.epoch=s.output.epoch;
                f.viewport=s.output.viewport;
                f.revision=s.output.revision;
                f.chain=s.output.chain;
                f.source=prior.selected;
                f.swapEnd=prior.swapEnd;
                f.screen=prior.swapEnd+std::llround(lead*1000);
                f.mode=3;
                f.leadMs=lead;
                f.totalMs=prior.historyMs+6+(f.screen-prior.callback)/1000.;
                ++counts.displayed;
                ++counts.intervals;
                if(fault==4) ++f.swapEnd; // same picture, another draw
                if(fault==5) f.mode=4;
                if(fault==6) f.totalMs+=30;
                if(fault==7) ++counts.gaps;
                if(fault==8) ++counts.held;
                if(fault==9) ++counts.discarded;
                if(fault==10) ++f.viewport;
                if(fault==11) counts.fresh=false;
                if(fault==12) f.uncertainPhase=true;
                if(fault==13) ++counts.cutoff;
                if(fault==14) ++f.epoch;
                if(fault==15) s.eligible=false;
                if(fault==16) ++f.generation;
                if(fault==17) ++counts.repeated;
                if(fault==18) f.screen=s.now-400000;
                const auto r=policy.Observe(ticket,s,receipt,f,counts,counts.cutoff,ongoing);
                if(r==Result::Verified) ++verified;
                return r;
            }
            bool Trim(size_t draws=3,size_t submitted=2,bool same=true,bool ready=true) {
                return policy.Advance(ticket,s.output,s.source,s.now+12000,draws,submitted,same,ready,counts.cutoff);
            }
            bool Late(int n=90) {
                for(int j=0;j<n;++j) if(Step()==Result::Candidate) return true;
                return false;
            }
        };
    public:
        TEST_METHOD(EarlyHistogramNeedsPacedLinearSlackAndAdmissibleNextPicture) {
            Assert::IsTrue(MotionPeakPreparation::Window(true,true,2000000));
            Assert::IsFalse(MotionPeakPreparation::Window(false,true,20000000));
            Assert::IsFalse(MotionPeakPreparation::Window(true,false,20000000));
            Assert::IsFalse(MotionPeakPreparation::Window(true,true,1999999));
            Assert::IsFalse(MotionPeakPreparation::Window(true,true,-10000));
            Assert::IsTrue(MotionPeakPreparation::NewNeighbor(0.6,true,true));
            Assert::IsFalse(MotionPeakPreparation::NewNeighbor(0.6,false,true));
            Assert::IsFalse(MotionPeakPreparation::NewNeighbor(0.6,true,false));
            Assert::IsFalse(MotionPeakPreparation::NewNeighbor(1.,true,true));
            Assert::IsFalse(MotionPeakPreparation::NewNeighbor(0.,true,true));
        }
        TEST_METHOD(EarlyHistogramIsUnavailableOnStandardLibraryAndInvalidatedPerContext) {
            MotionPeakPreparation stage;
            Assert::IsFalse(stage.Enabled());
            MotionPeakPreparation::Context c{1,2,3,4,5};
            pl_tex_t tex{};pl_frame frame{};
            frame.num_planes=1;frame.planes[0].texture=&tex;
            stage.Observe(c,frame,frame,true);
            Assert::IsTrue(stage.Ready(c));
            Assert::IsFalse(stage.Ready({2,2,3,4,5}));
            Assert::IsFalse(stage.Ready({1,3,3,4,5}));
            Assert::IsFalse(stage.Ready({1,2,4,4,5}));
            Assert::IsFalse(stage.Ready({1,2,3,5,5}));
            Assert::IsFalse(stage.Ready({1,2,3,4,6}));
            stage.Reset(nullptr);
            Assert::IsFalse(stage.Ready(c));
            stage.Observe(c,frame,frame,false);
            Assert::IsFalse(stage.Ready(c));
        }
        TEST_METHOD(MixedDrawClockUsesOnlySuccessfulSubmissionsAndBoundsCatchup) {
            Policy::DrawClock clock;
            const int64_t t=1000000000, d=16666667;
            clock.Begin(true,7,3,60.);
            Assert::IsTrue(clock.Due()==0);
            clock.Submitted(t);
            Assert::IsTrue(clock.Due()==t+d);
            clock.Submitted(t+d+500000);
            Assert::IsTrue(clock.Due()==t+2*d);
            // No third tick for an intentionally retired insert.
            clock.Begin(true,7,3,60.);
            Assert::IsTrue(clock.Due()==t+2*d);
            clock.Submitted(t+6*d);
            Assert::IsTrue(clock.Due()==t+7*d-d/3);
            // One slow draw cannot permanently push the cadence later.
            for(int i=0;i<16;++i)clock.Submitted(clock.Due());
            Assert::IsTrue(clock.Due()==t+19*d);
            Assert::IsTrue(clock.Due(true)==t+19*d-d/3);
            clock.Begin(false,7,3,60.);
            clock.Submitted(t+9*d);
            Assert::IsTrue(clock.Due()==0);
            clock.Begin(true,7,3,59.94);
            clock.Submitted(t);
            clock.Begin(true,7,4,59.94);
            Assert::IsTrue(clock.Due()==0);
            clock.Submitted(t);
            clock.Begin(true,8,4,59.94);
            Assert::IsTrue(clock.Due()==0);
            clock.Submitted(t);
            clock.Begin(true,8,4,24.);
            Assert::IsTrue(clock.Due()==0);
        }
        TEST_METHOD(OnlyProgressiveFilmConversionRatesCanQualify) {
            for(double i:{23.976,24.,25.,29.97,50.,59.94,60.})
                for(double o:{23.976,24.,48.,50.,59.94,59.951,60.,72.,120.}) {
                    Feed a;
                    a.s.captureHz=i; a.s.displayHz=o;
                    bool expected=i<=24 && o>=59.94 && o<=60;
                    Assert::IsTrue(Policy::Rates(i,o)==expected);
                    Assert::IsTrue(a.Late()==expected);
                }
            Assert::IsTrue(std::abs(Policy::History(208333,125000,1000000)-83.333)<.001);
            Assert::IsTrue(Policy::History(0,-1,1000000)==0);
        }
        TEST_METHOD(AdvanceKeepsEverySourceAndChecksMeasuredGainBeforeAnotherStep) {
            for(double hz:{23.976,24.}) {
                Feed a;
                a.s.captureHz=hz;
                unsigned draws=0, trims=0;
                for(int n=0;n<420;++n) {
                    double excess=1000./hz-trims*1000./a.s.displayHz;
                    auto state=a.Step(excess);
                    const size_t planned=(n%2)?3:2;
                    if(state==Result::Candidate && planned==3) {
                        Assert::IsTrue(a.policy.Steps()==a.verified);
                        Assert::IsTrue(a.Trim());
                        Assert::IsFalse(a.Trim());
                        ++trims;
                        draws+=2;
                    } else draws+=unsigned(planned);
                }
                Assert::IsTrue(a.verified==2 && draws==1048);
                Assert::IsTrue(a.policy.TotalMs()<a.policy.TargetMs()+1000/a.s.displayHz);
                Assert::IsTrue(a.s.source==1020);
            }
        }
        TEST_METHOD(HealthyFilmAndSlowDesktopPresentationNeverSpendARefresh) {
            for(double lead:{18.36,27.36,34.92,80.55,98.06}) {
                Feed a;
                for(int j=0;j<220;++j) Assert::IsFalse(a.Step(0,lead)==Result::Candidate);
            }
            for(int k=1;k<=18;++k) {
                Feed a;
                for(int j=0;j<160;++j) Assert::IsFalse(a.Step(41.667,35,k)==Result::Candidate);
            }
            Feed noisy;
            for(int j=0;j<220;++j)
                Assert::IsFalse(noisy.Step((j%20)?41.667:0)==Result::Candidate);
        }
        TEST_METHOD(OnlyThirdDrawOfSamePictureWithReadySuccessorMayAdvance) {
            Feed a;
            Assert::IsTrue(a.Late());
            Assert::IsFalse(a.Trim(2));
            Assert::IsFalse(a.Trim(3,1));
            Assert::IsFalse(a.Trim(3,2,false));
            Assert::IsFalse(a.Trim(3,2,true,false));
            ++a.s.output.epoch;
            Assert::IsFalse(a.Trim());
            Assert::IsTrue(a.Step()==Result::Expired);
            Assert::IsFalse(a.Late(20));
            Assert::IsTrue(a.Late());
        }
        TEST_METHOD(ObserverRetainsOnlyTheFirstDisplayOfTheSamePicture) {
            Feed a;
            a.Step(); a.Step();
            Policy::FirstDisplay first;
            first.Record(a.f,false,1);
            auto later=a.f;
            later.screen+=16680;
            later.swapEnd+=12000;
            first.Record(later,true,1);
            Assert::IsTrue(first.Matches(later) && first.Get().swapEnd==a.f.swapEnd);
            ++later.source;
            first.Record(later,true,1);
            Assert::IsFalse(first.Matches(later));
            first.Record(later,false,1);
            ++later.viewport;
            Assert::IsFalse(first.Matches(later));
            first.Record(later,false,2);
            Assert::IsFalse(first.Matches(later));
            first.Record(later,false,1);
            later.mode=4;
            first.Record(later,true,1);
            Assert::IsFalse(first.Matches(later));
        }
        TEST_METHOD(ViewportChangeReacquiresWithoutNewBudgetOrEvidenceCarry) {
            Feed a;
            Assert::IsTrue(a.Late());
            ++a.s.output.viewport;
            Assert::IsFalse(a.Trim());
            Assert::IsFalse(a.Late(20));
            Assert::IsTrue(a.Late() && a.Trim());
            ++a.s.output.revision;
            Assert::IsTrue(a.Step()==Result::Unverified);
            Assert::IsFalse(a.Late());
        }
        TEST_METHOD(DepthJitterRequiresSustainedAgeAndFrequentExtraStock) {
            for(int every:{2,4}) {
                Feed a;
                bool requested=false;
                for(int k=0;k<100;++k) {
                    const bool extra=(k%every)==0;
                    auto result=a.Step(extra?43.:39.,35,extra?0:3);
                    requested|=result==Result::Candidate;
                }
                Assert::IsTrue(requested==(every==2));
            }
        }
        TEST_METHOD(LateActivationOffAndReactivationRequireFreshEvidence) {
            Feed a;
            for(int n=0;n<760;++n) Assert::IsFalse(a.Step(0)==Result::Candidate);
            Assert::IsTrue(a.Late() && a.policy.Selected(a.s.source-2));
            Assert::IsTrue(a.policy.Stop());
            Assert::IsFalse(a.Trim());
            Assert::IsFalse(a.policy.Stop());
            a.s.now+=90000000;
            Assert::IsFalse(a.Late(20));
            Assert::IsTrue(a.Late() && a.Trim());
            Assert::IsTrue(a.policy.Stop());
            Assert::IsFalse(a.Late(20));
            Assert::IsTrue(a.Late() && a.Trim());
        }
        TEST_METHOD(StatisticsResetInvalidatesPendingWithoutGivingAnotherAttempt) {
            Feed a;
            Assert::IsTrue(a.Late());
            a.counts.cutoff=a.s.now;
            Assert::IsFalse(a.Trim());
            Assert::IsFalse(a.Late(20));
            Assert::IsTrue(a.Late() && a.Trim());
            a.counts.cutoff=a.s.now;
            Assert::IsFalse(a.Late(600));
            Assert::IsTrue(a.policy.Steps()==1);
        }
        TEST_METHOD(NewIncidentRequiresSustainedNormalPlayback) {
            Feed a;
            Assert::IsTrue(a.Late() && a.Trim());
            Assert::IsFalse(a.Late(320));
            for(int j=0;j<48;++j) a.Step(0);
            Assert::IsFalse(a.Late(320));
            for(int j=0;j<110;++j) a.Step(0);
            Assert::IsTrue(a.policy.Steps()==0);
            Assert::IsFalse(a.Late(20));
            Assert::IsTrue(a.Late() && a.Trim());
        }
        TEST_METHOD(FullCadencePhaseAfterTwoStepsPermitsASeparateLaterIncident) {
            Feed a;
            for(int j=0;j<2;++j) {
                bool advanced=false;
                for(int k=0;k<150;++k) {
                    if(a.Step(j?25.:41.667,35.)==Result::Candidate) {
                        Assert::IsTrue(a.Trim());
                        advanced=true;
                        break;
                    }
                }
                Assert::IsTrue(advanced);
            }
            for(int k=0;k<200;++k)
                Assert::IsFalse(a.Step(k%2?19.:10.,35.)==Result::Candidate);
            Assert::IsTrue(a.verified==2 && a.policy.Steps()==0);
            Assert::IsTrue(a.Late() && a.Trim());
        }
        TEST_METHOD(StartupOnlyPreferenceUsesTimeSinceMixingStarted) {
            Feed a;
            a.ongoing=false;
            a.s.now+=90000000;
            Assert::IsTrue(a.Late());
            a.s.now+=21000000;
            Assert::IsFalse(a.Late());
        }
        TEST_METHOD(IneffectiveStepOrMissingFeedbackNeverRetries) {
            for(bool missing:{false,true}) {
                Feed a;
                Assert::IsTrue(a.Late() && a.Trim());
                bool rejected=false;
                for(int n=0;n<500;++n) {
                    auto r=a.Step(41.667,35,missing?11:0);
                    rejected|=r==Result::Unverified;
                    Assert::IsFalse(r==Result::Candidate);
                }
                Assert::IsTrue(rejected && a.policy.Steps()==1);
                // A new HDMI warm-up is independent of the old ticket.
                a.ticket=a.s.now;
                a.counts.cutoff=a.ticket;
                a.counts.fresh=true;
                Assert::IsTrue(a.Late() && a.Trim());
            }
        }
    };
}

#include <vprenderer/SmoothMotionCutRecovery.h>
#include <vprenderer/TemporalRenderer.h>

namespace Tests
{
    TEST_CLASS(SmoothMotionCutRecoveryTests) {
        using Policy=SmoothMotionCutRecovery;
        using Result=Policy::Result;

        // LG 2026-12-23, 14:14:09. Replay the recorded swap/screen pair and
        // timeout. Model surrounding draws at the measured rates, with a
        // display sample every six draws and a three-to-four pending step.
        struct Feed {
            Policy policy;
            Policy::Context c{{2,3,11,0,123,321,4},3,1,1529366389092,10000000,23.976475,59.950713};
            DisplayCountersV1 counts{};
            uint32_t next=31690;
            bool trimmed=false, failed=false;
            unsigned arms=0, verified=0, rejected=0;

            Feed() {
                counts.fresh=true;
                counts.cutoff=c.cutoff;
            }
            static int64_t Tick(int id) {
                return 1534721107025 + std::llround((id-31790)*10000000./59.950713);
            }
            Policy::Draw Draw(uint32_t id) const {
                const bool after=trimmed && id>=32644;
                const double pts=153485.974774+(int(id)-32637+int(after))/59.950713;
                const auto source=uint64_t(std::floor(13440+(pts-153486.050790)*23.976475));
                const bool extra=id>=31795 && (!after || failed);
                auto swap=Tick(int(id)-3+int(after))+4000;
                if(id==31790) swap=1534720610259;
                if(id==31791) swap=1534720778671;
                if(id==31794) swap=1534721547472; // uncredited Present after 27.028 ms
                if(id==31795) swap=1534721551751;
                return {source+2,source,id,id-(extra?4u:3u),swap,pts,id==31794};
            }
            Policy::Delay Sample(uint32_t id) const {
                const auto d=Draw(id);
                Policy::Delay f{};
                f.generation=c.output.generation; f.epoch=c.output.epoch;
                f.revision=c.output.revision; f.viewport=c.output.viewport;
                f.chain=c.output.chain; f.mode=3; f.source=d.selected; f.swapEnd=d.swapEnd;
                f.screen=Tick(int(id)+int(id>=31791)+int(failed && id>=32644));
                if(id==31791) f.screen=1534721440765;
                return f;
            }
            static SceneDetectorResult Cut() {
                SceneDetectorResult s{};
                s.eventId=38; s.generation=3; s.sourceSequence=13441; s.eventFramesBack=1;
                s.safeBoundary=s.hardCutCandidate=s.hardCutConfirmed=true;
                return s;
            }
            void Through(uint32_t end,SceneDetectorResult cut=Cut()) {
                for(;next<=end;++next) {
                    const auto d=Draw(next);
                    policy.Submitted(c,d,next==32640 ? cut : SceneDetectorResult{});
                    if(next%6 && next!=31798 && next!=31799) continue;
                    const uint32_t id=next-8;
                    counts.intervals=counts.displayed=id;
                    counts.held=10+(id>=31791);
                    counts.dxgiHeld=16+(id>=31791);
                    const auto r=policy.Observe(d.swapEnd,Sample(id),counts);
                    arms+=r==Result::Armed;
                    verified+=r==Result::Verified;
                    rejected+=r==Result::Unverified;
                }
            }
            bool Ready(bool successor=true,size_t queued=3,double following=153486.092498) const {
                return policy.CanRetire(c,Tick(32641),13442,153486.091537,following,queued,successor);
            }
            void Retire() {
                Assert::IsTrue(Ready());
                policy.Retired(Tick(32641));
                trimmed=true;
            }
        };
    public:
        TEST_METHOD(NoisyLimitedBarsRecoverMeasuredHoldOnlyOnSettledPicture) {
            for (const bool enabled : {false,true}) {
                for (const bool settled : {false,true}) {
                    Feed f;
                    f.Through(32639);
                    Assert::IsTrue(f.arms==1);
                    SceneDetector detector;
                    uint16_t pixels[32*27]{};
                    AnalysisLumaSource src{};
                    src.data=reinterpret_cast<const uint8_t*>(pixels);
                    src.dataBytes=sizeof(pixels);
                    src.width=32; src.height=18;
                    src.rowBytes=src.chromaRowBytes=64;
                    src.format=AnalysisLumaFormat::P010;
                    src.encoding=VideoFrameEncoding::V210;
                    src.colorspace=ColorSpace::REC_709;
                    src.generation=3;
                    src.range=AnalysisLumaRange::Limited;
                    auto frame=[&](uint64_t seq,int center,int bars) {
                        for (int i=0;i<32*18;++i)
                            pixels[i]=uint16_t((i<64 || i>=512 ? bars : center)<<6);
                        return detector.Analyze({pixels,32,18,64,seq,int64_t(seq*417083),3,
                            417083,true,&src,enabled && f.policy.Armed()});
                    };
                    frame(13439,512,60);
                    Assert::IsTrue(frame(13440,200,60).hardCutCandidate);
                    const auto boundary=frame(13441,settled ? 200 : 219,64);
                    f.Through(32641,boundary);
                    Assert::IsFalse(f.Ready());
                    f.Through(32643);
                    Assert::AreEqual(enabled && settled,f.Ready());
                    if (f.Ready()) {
                        Assert::IsTrue(f.Draw(32642).selected==13440 && f.Draw(32643).selected==13440);
                        f.Retire();
                        Assert::IsTrue(f.Draw(32644).selected==13441);
                        f.Through(32780);
                        Assert::IsTrue(f.verified==1 && !f.rejected && f.arms==1 && !f.policy.Armed());
                    }
                }
            }
        }
        TEST_METHOD(MeasuredHoldRetiresOnlyThirdBlendOnFirstConfirmedCut) {
            Feed f;
            f.Through(32639);
            Assert::IsTrue(f.arms==1 && !f.policy.AtCut(13440) && !f.policy.KeepCredit());
            Assert::IsTrue(std::abs(f.policy.PhaseMs()-16.680)<.01);
            f.Through(32641); // confirmation input selects the last pre-cut picture
            Assert::IsTrue(f.policy.Cut()==13440 && !f.Ready());
            f.Through(32643); // incoming 13442 has submitted two draws of 13440
            Assert::IsTrue(f.Draw(32642).selected==13440 && f.Draw(32643).selected==13440);
            Assert::IsFalse(f.Ready(false) || f.Ready(true,2) || f.Ready(true,3,153486.091537));
            f.Retire();
            Assert::IsTrue(f.policy.Verifying() && !f.Ready() && f.Draw(32644).selected==13441);
            f.Through(32780);
            Assert::IsTrue(f.verified==1 && !f.rejected && f.arms==1 && !f.policy.Verifying());
        }
        TEST_METHOD(RealFilmSchedulePreservesSourcePtsAndNormal24HzBypass) {
            MotionConfig::Settings motion;
            motion.smoothMotion="auto";
            motion.mixer="linear";
            TemporalRenderer schedule;
            Feed f;
            const double film=f.c.inputHz, hz=f.c.displayHz;
            // Seed the real scheduler at the logged 13440 output, then use
            // the source timestamps derived from the 23.976475 Hz input.
            const double base=153486.050790;
            schedule.Begin(motion,film,hz,false,0,2,13440,153485.974774+2/film,false);
            schedule.Begin(motion,film,hz,false,0,2,13441,base+1/film,false);
            Assert::IsTrue(schedule.ProgressiveMix() && schedule.outputs.size()==2);
            schedule.Begin(motion,film,hz,false,0,2,13442,base+2/film,false);
            Assert::IsTrue(schedule.outputs.size()==3);
            f.Through(32643);
            Assert::IsTrue(f.policy.CanRetire(f.c,f.Tick(32641),13442,
                schedule.outputs.back(),base+1/film,3,true));
            const double retained=schedule.outputs[1];
            const double next=schedule.NextScheduledPts();
            f.Retire();
            schedule.Begin(motion,film,hz,false,0,2,13443,base+3/film,false);
            Assert::IsTrue(schedule.outputs.size()==2 && schedule.outputs.front()==next &&
                next>base+1/film && std::abs((next-retained)*hz-2)<.00001);
            for (const auto input : {24.,24000./1001.}) {
                for (int i=0;i<240;++i) {
                    const double pts=base+i/input;
                    schedule.Begin(motion,input,input,false,0,3,13444+i,pts,false);
                    Assert::IsTrue(!schedule.Active() && schedule.outputs.size()==1 &&
                        schedule.outputs[0]==pts && schedule.DelayMs()==0);
                }
            }
        }
        TEST_METHOD(NextSlotRequiresHeadReadinessAndRefillMargin) {
            Feed f;
            // Modeled 3rd credit just before input 13446, with the ready
            // successor already in the queue. An extra capture is never awaited.
            const int64_t now=1534863056370;
            Assert::IsTrue(f.policy.RefillInTime(f.c,3,now,now-405000,false,0.));
            Assert::IsTrue(f.policy.RefillInTime(f.c,4,now,0,true,0.));
            Assert::IsFalse(f.policy.RefillInTime(f.c,4,now,0,false,0.));
            for (int64_t age : {0,250000,520000})
                Assert::IsFalse(f.policy.RefillInTime(f.c,3,now,now-age,false,0.));
            Assert::IsFalse(f.policy.RefillInTime(f.c,2,now,now-405000,false,0.));
        }
        TEST_METHOD(MissingFeedbackCannotSpendTheSameStepAgain) {
            Feed f;
            f.Through(32643);
            f.Retire();
            const auto late=f.Tick(32641)+31000000;
            Assert::IsTrue(f.policy.VerificationExpired(late));
            Assert::IsTrue(f.policy.Observe(late,f.Sample(32632),f.counts)==Result::Unverified);
            Assert::IsFalse(f.policy.Verifying() || f.Ready() || f.policy.Tracking());
        }
        TEST_METHOD(AnotherRefreshOfDelayFailsVerificationWithoutASecondRemoval) {
            Feed f;
            f.Through(32643);
            f.Retire();
            f.failed=true;
            f.Through(32780);
            Assert::IsTrue(f.rejected==1 && !f.verified && f.arms==1 && !f.Ready());
        }
        TEST_METHOD(MatchedPlaybackAndUnconfirmedOrStaleCutsAreIneligible) {
            Feed direct;
            direct.c.inputHz=direct.c.displayHz=24.;
            direct.Through(32643);
            Assert::IsFalse(direct.policy.Tracking() || direct.arms || direct.Ready());
            for(int n=0;n<4;++n) {
                Feed f;
                auto cut=Feed::Cut();
                if(n==0) cut.hardCutConfirmed=false;
                if(n==1) cut.eventFramesBack=2;
                if(n==2) ++cut.generation;
                if(n==3) --cut.sourceSequence;
                f.Through(32643,cut);
                Assert::IsTrue(f.arms==1 && !f.Ready());
            }
        }
        // LG 19:18:03 and 19:13:13: another distinct DXGI step one or two
        // submissions after verification. Model delayed ETW publications and
        // the actual 2/3 source schedule, not a second vote for the same hold.
        enum class Follow { Clean, None, MissingEtw, MissingDxgi, NoPhase, Gap, Reset,
                            Composed, NoCut, NotReady, DoubleJump, Discard, NoFreshVote, Burst };
        static void FollowVerifiedStep(int lag,int delay,Follow fault) {
            Policy p;
            auto c=Feed{}.c;
            const auto hz=c.displayHz;
            const auto tick=[&](double n){return c.cutoff+std::llround(n*c.frequency/hz);};
            const auto picture=[&](int n){return uint64_t(100+std::floor((n+.1)*c.inputHz/hz));};
            DisplayCountersV1 counts{};
            counts.cutoff=c.cutoff; counts.fresh=true;
            int omitted=0,verified=0,arms=0,again=10000,third=10000,firstVerified=0;
            uint64_t selected[550]{};
            int64_t ends[550]{};
            for (int i=10;i<540;++i) {
                const int n=i+omitted;
                selected[i]=picture(n);
                ends[i]=tick(i-3.25);
                const bool first=selected[i]!=selected[i-1];
                const bool second=i>=again;
                if(i==again && fault==Follow::Reset) ++c.output.revision;
                const auto id=uint32_t(i);
                const unsigned secondTicks=second && fault!=Follow::MissingDxgi ?
                    (fault==Follow::DoubleJump ? 2u : 1u) : 0u;
                const unsigned refresh=10000+id-3+(i>=123)+secondTicks+(i>=third);
                SceneDetectorResult cut{};
                if (first && picture(n+2)==selected[i] &&
                    ((i>=200 && i<204) || (i>=399 && i<404 && fault!=Follow::NoCut) ||
                     (i>=500 && i<505 && fault==Follow::Burst))) {
                    cut=Feed::Cut();
                    cut.eventId=id;
                    cut.sourceSequence=selected[i]+2;
                }
                p.Submitted(c,{selected[i]+2,selected[i],id,id-3,ends[i],(n+.1)/hz,false,refresh,7.},cut);
                if (first && i>=lag+12) {
                    const int j=(i-lag)/6*6;
                    const bool extra=j>=again-3, burst=j>=third-3;
                    Policy::Delay f{};
                    f.generation=c.output.generation; f.epoch=c.output.epoch;
                    f.revision=c.output.revision; f.viewport=c.output.viewport; f.chain=c.output.chain;
                    f.mode=second && fault==Follow::Composed ? 4 : 3;
                    f.source=selected[j]; f.swapEnd=ends[j];
                    f.screen=tick(j+int(j>=120)+int(extra && fault!=Follow::NoPhase)+int(burst));
                    counts.intervals=counts.displayed=j;
                    counts.held=int(j>=120)+int(extra && fault!=Follow::MissingEtw)+int(burst);
                    counts.gaps=second && fault==Follow::Gap;
                    counts.discarded=second && fault==Follow::Discard;
                    counts.fresh=!(second && fault==Follow::NoFreshVote);
                    const auto result=p.Observe(ends[i],f,counts);
                    arms+=result==Result::Armed;
                    if (result==Result::Verified) {
                        ++verified;
                        if (verified==1) {
                            firstVerified=i;
                            if(fault!=Follow::None) again=i+delay;
                        } else if (fault==Follow::Burst) third=i+delay;
                        Assert::IsFalse(p.Armed() || p.PendingHold() || p.AtCut(selected[i]+2));
                    }
                }
                if(first || picture(n+1)!=selected[i] || !p.AtCut(selected[i]+2)) continue;
                const double next=(selected[i]+1-100)/c.inputHz;
                const bool ready=!omitted || fault!=Follow::NotReady;
                if(!p.CanRetire(c,ends[i],selected[i]+2,(n+1.1)/hz,next,4,ready)) continue;
                Assert::IsTrue(p.KeepCredit() && picture(n+2)==selected[i]+1);
                Assert::IsTrue(!omitted || (i>firstVerified && i>=399));
                p.Retired(ends[i]);
                ++omitted;
            }
            Assert::IsTrue(firstVerified>200 && firstVerified<320);
            const bool recoverBoth=fault==Follow::Clean || fault==Follow::Burst;
            Assert::IsTrue(omitted==(recoverBoth ? 2 : 1) && verified==omitted);
            Assert::IsTrue(arms==(recoverBoth || fault==Follow::NoCut || fault==Follow::NotReady ? 2 : 1));
        }
        // LG 59.9507 Hz. Admission was at 333.658 ms with three flips
        // pending, 49.990 ms lead and only one confirmed queued hold.
        TEST_METHOD(TwentiethSlotRequiresExactReceiptAndCurrentScanout) {
            for (const double hz : {59.94,59.950727,60.}) {
              for(int previous : {0,1,2,3,4}) {
                Policy p;
                auto c=Feed{}.c;
                c.displayHz=hz;
                const auto tick=[&](double x){return c.cutoff+std::llround(x*c.frequency/hz);};
                const auto pic=[&](int i){return uint64_t(100+std::floor((i+.3)*c.inputHz/hz));};
                const auto end=[&](int i){return tick(i-2.9+int(i>=120));};
                DisplayCountersV1 counts{};
                counts.fresh=true; counts.cutoff=c.cutoff;
                Policy::Delay f{};
                f.generation=c.output.generation; f.epoch=c.output.epoch; f.mode=3;
                f.revision=c.output.revision; f.viewport=c.output.viewport; f.chain=c.output.chain;
                // Publish before the slot so even a three-draw-old receipt
                // was fresh when accepted. Poll the same sample at draw 200.
                for(int i=10;i<=200;++i) {
                    const uint32_t id=i;
                    auto cut=i==200 ? Feed::Cut() : SceneDetectorResult{};
                    cut.sourceSequence=pic(i)+2;
                    p.Submitted(c,{pic(i)+2,pic(i),id,id-3,end(i),(i+.3)/hz,false,
                        id+9997+unsigned(i>=123),7.,tick(i-3+int(i>=123))},cut);
                    if(i>=40 && (i%5==0 || i==196)) {
                        const int j=i>=196 ? 179-previous : i-21;
                        f.source=pic(j); f.swapEnd=end(j); f.screen=tick(j+int(j>=120));
                        counts.intervals=counts.displayed=j;
                        counts.held=int(j>=120);
                        p.Observe(end(i),f,counts);
                    }
                }
                Assert::IsTrue(p.Armed() && p.AtCut(pic(201)+2));
                f.source=pic(179); f.swapEnd=end(179); f.screen=tick(180);
                counts.displayed=counts.intervals=179;
                const auto trial=[&](int fault,int jitter) {
                    Policy q=p;
                    auto sample=f;
                    auto counters=counts;
                    const auto now=tick(200)+jitter;
                    const auto sync=tick(199);
                    const auto src=pic(201)+2;
                    q.Submitted(c,{src,pic(201),201,fault==1 ? 199u : 198u,end(201),201.3/hz,false,
                        fault==2 ? 10200u : 10199u,7.,fault==3 ? 0 : fault==4 ? sync-3000 : sync},{});
                    if(fault==5) ++sample.swapEnd;
                    if(fault==6) ++sample.source;
                    if(fault==7) ++counters.held;
                    if(fault==8) ++counters.gaps;
                    if(fault==9) ++counters.discarded;
                    if(fault==10) ++counters.repeated;
                    if(fault==11) sample.mode=4;
                    if(fault==12) counters.fresh=false;
                    if(fault==13) ++sample.revision;
                    if(fault==14) sample.uncertainPhase=true;
                    if(fault==15) sample.screen-=previous ? 3500 : 1;
                    if(fault!=16) q.Observe(now,sample,counters);
                    const auto at=fault==17 ? now+3000 : now;
                    return q.RefillInTime(c,4,at,0,true,202.3/hz) &&
                        q.CanRetire(c,at,src,202.3/hz,202.55/hz,4,fault!=18);
                };
                for(int jitter : {500,1000,2000}) {
                    Assert::IsTrue(trial(0,jitter)==(previous<=3));
                    for(int fault=1;fault<=18;++fault) Assert::IsFalse(trial(fault,jitter));
                }
                Assert::IsFalse(trial(0,3000));
                Assert::IsFalse(trial(0,167000));
              }
            }
        }
        TEST_METHOD(DistinctHoldImmediatelyFollowingVerifiedCutNeedsFreshEvidence) {
            for(int lag : {12,15,17}) for(int delay : {1,2,3,5,9,14,23,36,48}) {
                for (auto fault : {Follow::None, Follow::MissingEtw, Follow::MissingDxgi,
                    Follow::NoPhase, Follow::Gap, Follow::Reset, Follow::Composed, Follow::DoubleJump,
                    Follow::Discard, Follow::NoFreshVote, Follow::Clean, Follow::NoCut, Follow::NotReady})
                    FollowVerifiedStep(lag,delay,fault);
                // A rapid third step cannot chain a series of corrections.
                if (delay<=2) FollowVerifiedStep(lag,delay,Follow::Burst);
            }
        }
        // Eternals, LG Independent Flip, 2026-12-24. Actual ETW swap/screen
        // pairs, DXGI hold IDs, trace PTS anchors and first confirmed cuts.
        // Model intervening draws, observation delivery, FIFO and post-trim
        // scanout. No timeout occurred in either live interval.
        enum class Fault { None, MissingDxgi, MissingEtw, NoStep, Late, Reset, Gap,
            SecondHold, Composed, Matched, NotReady, NoCut, ShortQueue, TightDeadline, NewOutput, StillLate };
        static void ReplayQueuedHold(bool second,int lag,Fault fault=Fault::None,int offset=0,int early=6,
            const SceneDetectorResult* entry=nullptr,bool valid=true,int batch=0) {
            const int held=second ? 17102 : 6374;
            const int slot=second ? 17138 : 7749;
            const uint64_t confirm=second ? 6932 : 3178;
            const int64_t before=second ? 2285166944471 : 2283377313425;
            const int64_t after=second ? 2285167278183 : 2283377641700;
            const double film=23.97654, hz=59.95084;
            const auto pts=[&](int n) {
                return second ? 228518.079338+(n-17199)/hz : 228360.550157+(n-7755)/hz;
            };
            const auto picture=[&](int n) {
                return uint64_t(std::floor((pts(n)-(second ? 228516.983310 : 228360.330070))*film)
                    + (second ? 6930 : 3174));
            };
            Policy p;
            auto c=Feed{}.c;
            c.inputHz=film; c.displayHz=fault==Fault::Matched ? film : hz;
            const auto tick=[&](double n) { return std::llround(n*c.frequency/hz); };
            const bool pair=batch==9 || batch==10;
            int nextSlot=slot+150;
            while (picture(nextSlot)!=picture(nextSlot-2) || picture(nextSlot+1)==picture(nextSlot)) ++nextSlot;
            const auto extra=[&](int n) { return int(pair && n>=held+34)+int(batch==10 && n>=held+68); };
            const auto screen=[&](int n) {
                return n<held || fault==Fault::NoStep ? before+tick(n-held+1) : after+tick(n-held+extra(n));
            };
            const auto swap=[&](int n) -> int64_t {
                if (n==held-1) return second ? 2285166590259LL : 2283377000308LL;
                if (fault==Fault::Late && n>=held && n<=held+3) return before+tick(.95+.4*(n-held));
                if ((batch==5 || batch==6) && n==held+1) return before+tick(1.25);
                if ((batch==5 || batch==6) && n==held)
                    return before+tick(batch==5 ? .797 : .95);
                if (n==held) return second ? 2285166657031LL : 2283377121361LL;
                return before+tick(n-held+1-(second ? 2.4 : 1.4));
            };
            int omitted=0,arms=0,verified=0,failed=0;
            int published=held-120;
            DisplayCountersV1 counts{};
            counts.fresh=true; counts.cutoff=c.cutoff;
            for (int i=held-120;i<=(pair ? nextSlot : slot)+112;++i) {
                const auto id=uint32_t(i);
                const int n=i+omitted;
                const auto selected=picture(n);
                const bool first=selected!=picture(n-1);
                if ((i==held+3 && fault==Fault::Reset) || (i==held-30 && fault==Fault::NewOutput))
                    ++c.output.revision;
                const unsigned pending=(second ? 2u : 1u)+(id%2)+(i>=held)+(!second && i>=held && id%5==0);
                SceneDetectorResult cut{};
                if (selected+2==(pair && omitted ? picture(nextSlot) : confirm-(entry ? 1 : 0)) && first && fault!=Fault::NoCut) {
                    cut=entry ? *entry : Feed::Cut();
                    if (!entry || !cut.sourceSequence) cut.sourceSequence=selected+2;
                }
                // Across the hold, DXGI repeats the old sample, then reports
                // two presents over three refreshes. A per-ID counter misses it.
                const uint32_t observed=batch>=11 ? id-3 :
                    batch ? (id-2==uint32_t(held) ? id-3 : id-2) : id-pending;
                uint32_t refresh=batch ? observed+10000u : 0u;
                if (batch && observed>=uint32_t(held)) {
                    if (batch==1 || batch==5 || batch==6 || batch==7 || batch==8 || batch>=11) ++refresh;
                    if (pair) refresh+=1+extra(observed);
                    if (batch==3) refresh+=2;
                    if (batch==4) refresh-=100;
                }
                p.Submitted(c,{selected+2,selected,id,observed,swap(i),pts(n),false,refresh,
                    batch>=11 ? (i==slot-20 ? (batch==11 ? 19.015 : batch==12 ? 22. : 0.) : 9.) : 0.},cut);
                if (batch==1 && i==held+3 && fault==Fault::None)
                    Assert::IsTrue(p.NewStep() && p.StepSpan()==2 && p.CumulativeHolds()==1);
                // Poll after first submission and at third-slot admission.
                // Model the recorded third-draw lead and ~100 ms publications.
                const bool third=!first && picture(n+1)==selected && p.AtCut(selected+2);
                const int observedAt=i+int(third);
                const auto now=third ? screen(i+1)-tick(second ? 4.04 : 3.12) : swap(i);
                if ((first || third) && i>=held-120+lag) {
                    published=(std::max)(held-120,held+offset+int(std::floor((observedAt-lag-held-offset)/6.))*6);
                    // Hold back publications, then deliver a distinct stale
                    // sample before catching up. Keep both clocks monotonic.
                    int j=published;
                    if (batch==7 && i<held+10)
                        j=(std::min)(published,held-(i<held+6 ? 18 : 17));
                    if (batch==8 && i<held+18) j=(std::min)(j,held-15);
                    Policy::Delay f{};
                    f.generation=c.output.generation; f.epoch=c.output.epoch;
                    f.revision=c.output.revision; f.viewport=c.output.viewport;
                    f.chain=c.output.chain; f.mode=fault==Fault::Composed ? 4 : 3;
                    f.source=picture(j+(omitted && j>=slot)+(omitted==2 && j>=nextSlot-1)); f.swapEnd=swap(j);
                    f.screen=screen(j)+(fault==Fault::StillLate && omitted && j>=slot ? tick(1) : 0);
                    counts.intervals=counts.displayed=j;
                    counts.held=extra(j)+(j>=held && fault!=Fault::MissingEtw)+(fault==Fault::SecondHold && j>=held+12);
                    counts.dxgiHeld=(!batch && j>=held-early && fault!=Fault::MissingDxgi);
                    counts.gaps=(fault==Fault::Gap && j>=held);
                    const auto r=p.Observe(now,f,counts);
                    arms+=r==Result::Armed;
                    verified+=r==Result::Verified;
                    failed+=r==Result::Unverified;
                }
                if (!p.AtCut(selected+2) || first || selected!=picture(n+1)) continue;
                const double following=(second ? 228516.983310 : 228360.330070)+
                    (double(selected+1)-(second ? 6930 : 3174))/film;
                // Source 3181 callback from the trace. Interpolate 6936 from
                // 6958 at the measured film rate. Keep three captures queued.
                const int64_t tail=second ? 2285181550308LL-std::llround(22*c.frequency/film) : 2283606259258LL;
                const auto queued=omitted ? 4u : fault==Fault::ShortQueue ? 2u : fault==Fault::TightDeadline ? 4u : 3u;
                const auto admission=fault==Fault::TightDeadline ? now+tick(2.75) : now;
                if (batch>=11) {
                    // LG 17:19:38: 41.723 ms lead, 17.245 ms until refill.
                    // Recreate that margin with fresh feedback, then check
                    // missing history, a slower recent draw and stale feedback.
                    Policy::Admission sample{};
                    const auto when=screen(i+1)-417230;
                    const auto callback=when-std::llround(c.frequency*(1./film-.017245));
                    const auto reason=p.RefillBlock(c,3,when,callback,false,pts(n+1),sample);
                    Assert::IsTrue((reason==nullptr)==(batch==11));
                    Assert::IsTrue(sample.requiredMs>20.8 && sample.requiredMs<25.1);
                    Assert::IsFalse(p.CanRetire(c,when+c.frequency/3,selected+2,pts(n+1),following,3,true));
                    Assert::IsTrue(p.RefillBlock(c,3,when,callback+50000,false,pts(n+1),sample)!=nullptr);
                }
                if (!p.RefillInTime(c,queued,admission,tail,queued==4,pts(n+1)) ||
                    !p.CanRetire(c,admission,selected+2,pts(n+1),following,queued,fault!=Fault::NotReady)) continue;
                Assert::IsTrue(n+1==(omitted ? nextSlot : slot) && p.KeepCredit() && picture(n+2)==selected+1);
                Assert::IsTrue(std::abs(p.PhaseMs()-1000./hz)<1.);
                p.Retired(now);
                ++omitted;
            }
            const bool eligible=valid && (fault==Fault::None || fault==Fault::StillLate);
            Assert::IsTrue(omitted==int(eligible)*(pair && fault!=Fault::StillLate ? 2 : 1) && arms<=(pair ? 3 : 1));
            Assert::IsTrue(verified==int(valid && fault==Fault::None)*(pair ? 2 : 1) && failed==int(fault==Fault::StillLate));
        }
        TEST_METHOD(CumulativeFilmRecoveryBridgesBatchedDxgiWithoutInventingDisplayEvidence) {
            auto entry=Feed::Cut();
            entry.sourceSequence=0;
            entry.hardCutCandidate=entry.hardCutConfirmed=false;
            entry.nearBlackEntry=entry.differenceEvaluated=true;
            entry.eventFramesBack=0;
            entry.sampleCount=576;
            entry.changedSampleCount=60;
            entry.averageLuma=96;
            for (int lag : {12,15,17}) for (int offset=0;offset<6;++offset) {
                ReplayQueuedHold(false,lag,Fault::None,offset,0,&entry,true,1);
                ReplayQueuedHold(false,lag,Fault::None,offset,0,nullptr,true,1);
            }
            for (auto fault : {Fault::Matched,Fault::Composed,Fault::Gap,Fault::NoStep,Fault::Late,
                Fault::Reset,Fault::SecondHold,Fault::MissingEtw,Fault::NotReady,Fault::ShortQueue,
                Fault::TightDeadline,Fault::NoCut,Fault::StillLate})
                ReplayQueuedHold(false,15,fault,0,0,&entry,true,1);
            ReplayQueuedHold(false,15,Fault::None,0,0,&entry,true,5);
            ReplayQueuedHold(false,15,Fault::None,0,0,&entry,true,7);
            // A batched observer can report 15 draws of progress when
            // already 18 submissions behind. All receipts are mandatory.
            ReplayQueuedHold(false,15,Fault::None,0,0,&entry,true,8);
            ReplayQueuedHold(false,15,Fault::Late,0,0,&entry,true,8);
            for (int history : {11,12,13})
                ReplayQueuedHold(false,15,Fault::None,0,0,&entry,true,history);
            // Two distinct holds 34 presents apart, as observed on LG.
            for (int offset=0;offset<6;++offset)
                ReplayQueuedHold(false,15,Fault::None,offset,0,&entry,true,9);
            ReplayQueuedHold(false,15,Fault::None,0,0,&entry,false,10);
            ReplayQueuedHold(false,15,Fault::StillLate,0,0,&entry,true,9);
            for (int bad : {2,3,4,6})
                ReplayQueuedHold(false,15,Fault::None,0,0,&entry,false,bad);
        }
        TEST_METHOD(QueuedFilmHoldCanRecoverAtSparseBlackEntryOnlyWithCurrentEvidence) {
            auto entry=Feed::Cut();
            entry.sourceSequence=0;
            entry.hardCutCandidate=entry.hardCutConfirmed=false;
            entry.nearBlackEntry=entry.differenceEvaluated=true;
            entry.eventFramesBack=0;
            entry.sampleCount=576;
            // Black Widow credits, events 26, 28 and 37 on the LG.
            for (int changed : {75,60,80}) {
                entry.changedSampleCount=changed;
                entry.averageLuma=changed==80 ? 95 : 96;
                for (bool second : {false,true})
                    ReplayQueuedHold(second,15,Fault::None,0,6,&entry);
            }
            for (auto fault : {Fault::Matched,Fault::Composed,Fault::MissingEtw,Fault::MissingDxgi,
                Fault::NotReady,Fault::TightDeadline,Fault::ShortQueue,Fault::Reset,Fault::SecondHold})
                ReplayQueuedHold(false,15,fault,0,6,&entry);
            for (int i=0;i<10;++i) {
                auto stale=entry;
                switch(i) {
                    case 0: stale.averageLuma=97; break;
                    case 1: stale.changedSampleCount=116; break;
                    case 2: stale.safeBoundary=false; break;
                    case 3: stale.hardCutCandidate=true; break;
                    case 4: stale.sourceSequence=20; break;
                    case 5: ++stale.generation; break;
                    case 6: stale.differenceEvaluated=false; break;
                    case 7: stale.sampleCount=0; break;
                    case 8: stale.eventFramesBack=1; break;
                    case 9: stale.nearBlackEntry=false; break;
                }
                ReplayQueuedHold(false,15,Fault::None,0,6,&stale,false);
            }
        }
        TEST_METHOD(BothQueuedHoldsRecoverAtFirstEligibleCutWithoutConsumingCredit) {
            for (bool second : {false,true})
                for (int lag : {12,15,17})
                    for (int early : {0,3,6})
                        for (int offset=0;offset<6;++offset)
                            ReplayQueuedHold(second,lag,Fault::None,offset,early);
            ReplayQueuedHold(false,17,Fault::None,3,12);
            ReplayQueuedHold(true,18,Fault::None,5,12); // final vote at the third slot
        }
        TEST_METHOD(QueuedHoldRejectsAmbiguousFeedbackUnsafeCutsAndFailedRecovery) {
            for (const auto fault : {Fault::MissingDxgi,Fault::MissingEtw,Fault::NoStep,Fault::Late,
                Fault::Reset,Fault::Gap,Fault::SecondHold,Fault::Composed,Fault::Matched,Fault::NotReady,
                Fault::NoCut,Fault::ShortQueue,Fault::TightDeadline,Fault::NewOutput,Fault::StillLate}) ReplayQueuedHold(true,15,fault);
        }
        TEST_METHOD(RequireCorroborationAndSustainedExtraDisplayStockAfterTimeout) {
            for (int n=0;n<7;++n) {
                Feed f;
                for (uint32_t i=f.next;i<=32643;++i) {
                    auto d=f.Draw(i);
                    if (n==0) d.timeout=false; // queues alone do not prove a hold
                    if (n==1 && i>=31795) d.displayed=i-3;
                    if (n==2 && i>=31794) f.c.inputHz=f.c.displayHz;
                    f.policy.Submitted(f.c,d,i==32640 ? f.Cut() : SceneDetectorResult{});
                    if (i%6) continue;
                    auto sample=f.Sample(i-8);
                    if (n==3) sample.mode=4;
                    if ((n==0 || n==4) && i-8>=31791) sample.screen=f.Tick(i-8);
                    f.counts.intervals=f.counts.displayed=i-8;
                    f.counts.held=10+(i-8>=31791 && n!=5);
                    f.counts.dxgiHeld=16+(i-8>=31791 && n!=6);
                    Assert::IsFalse(f.policy.Observe(d.swapEnd,sample,f.counts)==Result::Armed);
                }
                Assert::IsFalse(f.Ready());
            }
        }
        TEST_METHOD(ObservationAndSourceContinuityRequiredUntilRetirement) {
            Feed baseline;
            baseline.Through(32643);
            Assert::IsTrue(baseline.Ready());
            for(int n=0;n<6;++n) {
                auto f=baseline;
                auto sample=f.Sample(32636);
                if(n==0) sample.mode=4;
                if(n==1) f.counts.fresh=false;
                if(n==2) ++f.counts.gaps;
                if(n==3) ++f.counts.held;
                if(n==4) ++f.counts.dxgiHeld;
                if(n==5) ++sample.swapEnd;
                f.policy.Observe(f.Tick(32641),sample,f.counts);
                Assert::IsFalse(f.Ready());
            }
            for(int n=0;n<4;++n) {
                auto f=baseline;
                auto d=f.Draw(32644);
                if(n==0) ++f.c.format;
                if(n==1) { d.incoming+=2; d.selected+=2; }
                if(n==2) d.pts+=1./f.c.displayHz;
                if(n==3) d.timeout=true;
                f.policy.Submitted(f.c,d,{});
                Assert::IsFalse(f.policy.AtCut(d.incoming));
            }
        }
    };
}
