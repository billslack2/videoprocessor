#include "pch.h"
#include "CppUnitTest.h"
#include <vprenderer/AlphaQueuePolicy.h>
#include <vprenderer/DisplayVsyncClock.h>
#include <vprenderer/DisplayCadenceHealth.h>
#include <vprenderer/DisplayCadenceRecovery.h>
#include <vprenderer/AlphaCadenceCorrectionPolicy.h>
#include <vprenderer/PresentationAnalysisBudget.h>
#include <deque>
#include <limits>
#include <utility>
using namespace Microsoft::VisualStudio::CppUnitTestFramework;
namespace Tests
{
    TEST_CLASS(DisplayVsyncClockTests)
    {
    public:
        TEST_METHOD(RenderAheadRequiresAnEligibleMatchedSlotWithinOneRefresh)
        {
            DisplayVsyncClock clock;
            Assert::IsFalse(clock.CanRenderAhead(1000000, 0, 1));
            clock.BeginSource(0, 0, 1, 60, false, 1e-6, 1, 60);
            const double pts = 1.0/60;
            Assert::IsFalse(clock.CanRenderAhead(1000000, pts, 2));
            clock.Submitted();
            Assert::IsTrue(clock.CanRenderAhead(15000000, pts, 2));
            Assert::IsFalse(clock.CanRenderAhead(0, pts, 2));
            Assert::IsFalse(clock.CanRenderAhead(17000000, pts, 2));
            Assert::IsFalse(clock.CanRenderAhead(1000000, 1.0, 61));
            clock.BeginSource(0, 0, 2, 60, true, 1e-6, 1, 24);
            Assert::IsFalse(clock.CanRenderAhead(1000000, 0, 1));
        }
        TEST_METHOD(HealthyMatchedRatesUseOneSlotDespiteCaptureJitter)
        {
            for (double hz : { 24000.0/1001, 24.0, 25.0, 30.0, 50.0, 60000.0/1001, 60.0, 120.0, 144.0, 240.0 }) {
                DisplayVsyncClock clock;
                clock.BeginSource(100,0,1,hz,false,1e-6,1,hz);
                Assert::IsTrue(clock.Cadence().Kind()==ProgressiveCadence::Mode::Matched);
                clock.Submitted();
                for (uint64_t n=1; n<1000; ++n) {
                    const double jitter = n%11 == 1 ? (std::min)(0.003312645,0.8/hz) :
                                          n%11 == 5 ? 0.51/hz : 0;
                    const double pts=100+n/hz+jitter;
                    Assert::IsTrue(clock.SourceDue(pts,n+1));
                    Assert::IsFalse(ShouldPresentDisplayRepeat(clock,true,false,pts,n+1));
                    Assert::IsFalse(clock.CanRetireBefore(100+(n+1)/hz,n+2));
                    clock.BeginSource(pts,clock.DeadlineNs(),1,hz,false,1e-6,n+1,hz);
                    Assert::IsTrue(clock.SourceDue(pts,n+1));
                    clock.Submitted();
                }
            }
        }

        TEST_METHOD(ProgressiveSlotsDistributeFractionalCadenceAndReuseIntegerOutputs)
        {
            for (const auto rates : {std::make_pair(24000./1001,120000./1001),
                     std::make_pair(25.,50.),std::make_pair(30.,120.),
                     std::make_pair(24000./1001,60000./1001),std::make_pair(24.,60.),
                     std::make_pair(25.,60.),std::make_pair(24000./1001,60.)}) {
                const double input=rates.first, output=rates.second;
                DisplayVsyncClock clock;
                clock.BeginSource(0,0,3,output,false,0,1,input);
                Assert::IsTrue(clock.Cadence().Kind()==(std::abs(output/input-std::round(output/input))<1e-6 ?
                    ProgressiveCadence::Mode::Integer : ProgressiveCadence::Mode::Fractional));
                uint64_t slot=0;
                for (uint64_t n=1;n<=2400;++n) {
                    clock.Submitted(); ++slot;
                    const double pts=n/input+(n%2 ? 0.0002 : -0.0002);
                    const uint64_t wanted=static_cast<uint64_t>(std::floor(n*output/input+0.5000001));
                    while (slot<wanted) {
                        Assert::IsFalse(clock.SourceDue(pts,n+1));
                        Assert::IsTrue(ShouldPresentDisplayRepeat(clock,true,false,pts,n+1));
                        Assert::AreEqual<int64_t>(0,clock.CaptureWaitNs(900,100,true,pts,n+1));
                        clock.Submitted(); ++slot;
                    }
                    Assert::IsTrue(clock.SourceDue(pts,n+1));
                    clock.BeginSource(pts,clock.DeadlineNs(),3,output,false,0,n+1,input);
                    Assert::IsTrue(clock.SourceDue(pts,n+1));
                }
            }
        }

        TEST_METHOD(FasterSourceOnlyRetiresWhenSuccessorOwnsTheSlot)
        {
            for (const double display : {24., 50.}) {
                DisplayVsyncClock clock;
                clock.BeginSource(0,0,7,display,false,0,1,60.);
                clock.Submitted();
                uint64_t n=1;
                for (uint64_t slot=1;slot<=600;++slot) {
                    while (clock.CanRetireBefore((n+1)/60.,n+2)) ++n;
                    Assert::IsTrue(clock.SourceDue(n/60.,n+1));
                    Assert::AreEqual<uint64_t>(slot,static_cast<uint64_t>(std::floor(n*display/60.+0.5000001)));
                    clock.BeginSource(n/60.,clock.DeadlineNs(),7,display,false,0,n+1,60.);
                    clock.Submitted(); ++n;
                }
                Assert::IsTrue(n>600);
            }
        }

        TEST_METHOD(SustainedDriftCorrectsBothWaysWithoutReplayingTimingQueries)
        {
            for (double input : {59.94,60.06}) {
                DisplayVsyncClock clock;
                clock.BeginSource(0,0,1,60.,false,0,1,60.);
                clock.Submitted();
                uint64_t n=1;
                int repeats=0, drops=0;
                for (int slot=1;slot<=60000;++slot) {
                    if (clock.CanRetireBefore((n+1)/input,n+2)) { ++drops; ++n; }
                    const bool due=clock.SourceDue(n/input,n+1);
                    if (due) {
                        clock.BeginSource(n/input,clock.DeadlineNs(),1,60.,false,0,n+1,60.);
                        if (!clock.SourceDue(n/input,n+1)) Assert::Fail(L"Admission changed on dequeue");
                        ++n;
                    } else ++repeats;
                    clock.Submitted();
                }
                Assert::AreEqual(input<60 ? 60 : 0,repeats);
                Assert::AreEqual(input>60 ? 60 : 0,drops);
            }
        }

        TEST_METHOD(FourHoursUseQualifiedMonitorRateWithoutAccumulatingStartupError)
        {
            constexpr double nominal = 60000.0/1001, display = 59.941000;
            for (const double input : { display, 59.941221, 59.940779 }) {
                DisplayVsyncClock clock;
                clock.BeginSource(0,0,1,nominal,false,0,1,nominal);
                const auto serial = clock.ScheduleSerial();
                clock.Submitted();
                uint64_t n = 1;
                int repeats = 0, drops = 0;
                const auto pts = [input](uint64_t i) {
                    return i/input + (i%101 == 4 ? 0.003312645 : i%101 == 37 ? 0.008287 : 0.0);
                };
                for (int slot=1;slot<=int(4*3600*display);++slot) {
                    if (clock.CanRetireBefore(pts(n+1),n+2)) { ++drops; ++n; }
                    if (clock.SourceDue(pts(n),n+1)) {
                        const double hz = slot < 1800 ? nominal : display;
                        const auto deadline = clock.DeadlineNs();
                        clock.BeginSource(pts(n),deadline,1,hz,false,0,n+1,nominal);
                        if (clock.DeadlineNs()!=deadline || !clock.SourceDue(pts(n),n+1))
                            Assert::Fail(L"Rate refinement changed the current slot");
                        ++n;
                    } else ++repeats;
                    clock.Submitted();
                }
                Assert::AreEqual(serial,clock.ScheduleSerial());
                Assert::AreEqual(input<display ? 3 : 0,repeats);
                Assert::AreEqual(input>display ? 3 : 0,drops);
            }
        }

        TEST_METHOD(MatchedQueueTrimCannotForceAnImmediateCompensatingRepeat)
        {
            DisplayVsyncClock clock;
            clock.BeginSource(0,0,1,60,false,0,1,60);
            clock.Submitted();
            const auto serial = clock.ScheduleSerial();
            Assert::IsFalse(ShouldPresentDisplayRepeat(clock,true,false,2./60,3));
            clock.BeginSource(2./60,clock.DeadlineNs(),1,60,false,0,3,60);
            Assert::IsTrue(clock.ScheduleSerial()>serial);
            clock.Submitted();
            Assert::IsTrue(clock.SourceDue(3./60,4));
        }

        TEST_METHOD(ProgressiveCadenceResetsAndDoesNotReplaceTemporalTiming)
        {
            DisplayVsyncClock c;
            c.BeginSource(0,0,1,120.,false,0,1,24.);
            c.Submitted();
            Assert::IsFalse(c.SourceDue(1./24,2));
            Assert::IsTrue(ShouldPresentDisplayRepeat(c,false,false,NAN));
            Assert::IsFalse(c.SourceDue(NAN,2));
            c.BeginSource(2,10000,2,50.,true,0,100,50.);
            Assert::IsTrue(c.SourceDue(2.,100));
            Assert::IsTrue(c.Cadence().Kind()==ProgressiveCadence::Mode::Matched);
            c.Submitted();
            c.SkipMissed(210000000);
            Assert::IsFalse(c.CanRetireBefore(2.04,102));
            c.BeginSource(2.02,210000000,2,50.,false);
            Assert::IsFalse(c.Cadence().Active());
            Assert::IsFalse(c.SourceDue(2.04));
            c.Reset();
            Assert::IsFalse(c.Active());
            Assert::IsFalse(c.Cadence().Active());
        }

        TEST_METHOD(ScheduleIdentityChangesOnlyWhenTimingIsReanchored)
        {
            DisplayVsyncClock clock;
            const auto empty = clock.ScheduleSerial();
            clock.BeginSource(1.0, 1000000000, 1, 24.0, false);
            const auto first = clock.ScheduleSerial();
            Assert::IsTrue(first > empty);
            clock.Submitted();
            clock.BeginSource(1.0 + 1.0 / 24.0, 1041666667, 1, 24.0, false);
            clock.SkipMissed(1200000000);
            Assert::AreEqual(first, clock.ScheduleSerial());
            clock.Reset();
            const auto reset = clock.ScheduleSerial();
            Assert::IsTrue(reset > first);
            clock.BeginSource(2.0, 2000000000, 1, 24.0, false);
            const auto restarted = clock.ScheduleSerial();
            Assert::IsTrue(restarted > reset);
            clock.BeginSource(2.1, 2100000000, 2, 24.0, false);
            const auto newGeneration = clock.ScheduleSerial();
            Assert::IsTrue(newGeneration > restarted);
            clock.BeginSource(2.2, 2200000000, 2, 60.0, false);
            const auto newRate = clock.ScheduleSerial();
            Assert::IsTrue(newRate > newGeneration);
            clock.BeginSource(2.3, 2300000000, 2, 60.0, true);
            Assert::IsTrue(clock.ScheduleSerial() > newRate);
        }

        TEST_METHOD(CaptureGateKeepsRepeatSlotsAndAllowsLateSourceRetirement)
        {
            DisplayVsyncClock clock;
            clock.BeginSource(0,0,1,60,true);
            clock.Submitted();
            Assert::AreEqual<int64_t>(0,clock.CaptureWaitNs(500,100,true,1.0/24));
            Assert::AreEqual<int64_t>(400,clock.CaptureWaitNs(500,100,false,1.0/24));
            clock.Submitted();
            clock.Submitted();
            Assert::AreEqual<int64_t>(400,clock.CaptureWaitNs(500,100,true,1.0/24));
            clock.BeginSource(0,0,2,50,true);
            for (int i=0;i<6;++i) clock.Submitted();
            Assert::AreEqual<int64_t>(0,clock.CaptureWaitNs(100,500,true,5.0/60));
            Assert::IsTrue(clock.CanRetireBefore(6.0/60));
        }

        TEST_METHOD(FilmOn120HzRepeatsFourTimesBetweenSources)
        {
            DisplayVsyncClock clock;
            clock.BeginSource(10.0, 1000000000, 1, 120.0, false);
            clock.Submitted();
            for (int repeat = 0; repeat < 4; ++repeat) {
                Assert::IsFalse(clock.SourceDue(10.0 + 1.0 / 24.0));
                clock.Submitted();
            }
            Assert::IsTrue(clock.SourceDue(10.0 + 1.0 / 24.0));
        }
        TEST_METHOD(FilmOn60HzUsesThreeTwoCadenceWithoutBlending)
        {
            DisplayVsyncClock clock;
            clock.BeginSource(0.0, 1000000000, 1, 60.0, false);
            int counts[4]{};
            for (int frame = 0; frame < 4; ++frame)
                while (!clock.SourceDue((frame + 1) / 24.0)) {
                    ++counts[frame]; clock.Submitted();
                }
            Assert::AreEqual(3, counts[0]); Assert::AreEqual(2, counts[1]);
            Assert::AreEqual(3, counts[2]); Assert::AreEqual(2, counts[3]);
        }
        TEST_METHOD(SubmissionWaitPreservesFilmCadenceAt60Hz)
        {
            DisplayVsyncClock clock;
            const int64_t baseNs = 1000000000;
            clock.BeginSource(0.0, baseNs, 1, 60.0, false);
            int64_t nowNs = baseNs;
            int counts[4]{};
            for (int frame = 0; frame < 4; ++frame)
                while (!clock.SourceDue((frame + 1) / 24.0)) {
                    Assert::AreEqual(int64_t(0), clock.SubmissionWaitNs(nowNs, 2));
                    ++counts[frame];
                    clock.Submitted();
                    nowNs = clock.DeadlineNs();
                }
            Assert::AreEqual(3, counts[0]);
            Assert::AreEqual(2, counts[1]);
            Assert::AreEqual(3, counts[2]);
            Assert::AreEqual(2, counts[3]);
        }
        TEST_METHOD(MatchedQuantizedCaptureDoesNotAlternateRepeatsAndRetirement)
        {
            for (const double hz : {50.0,59.94097,60.0}) for (const double quantum : {1e-6,1e-5}) {
                DisplayVsyncClock clock;
                const double origin=1366400.12345;
                const int64_t started=1000000000;
                clock.BeginSource(origin,started,1,hz,false,quantum);
                clock.Submitted();
                uint64_t next=1;
                unsigned repeats=0,drops=0;
                auto pts=[&](uint64_t n) {
                    // Capture PTS has 1us or 10us precision; rounding must
                    // not become a repeat/drop pair.
                    return origin+std::round((n/hz)/quantum)*quantum;
                };
                for (uint64_t slot=1;slot<=2400;++slot) {
                    // Available queue lead absorbs variable, sub-refresh work
                    // such as enabling NLS. There is no actual missed slot.
                    const int64_t now=started+static_cast<int64_t>(slot*1e9/hz)-10000000+
                        static_cast<int64_t>((slot%8)*1000000);
                    clock.SkipMissed(now);
                    while (clock.SourceDue(pts(next+1))) { ++next; ++drops; }
                    if (clock.SourceDue(pts(next))) {
                        clock.BeginSource(pts(next),now,1,hz,false,quantum);
                        Assert::AreEqual(slot,next);
                        ++next;
                    } else ++repeats;
                    clock.Submitted();
                }
                Assert::AreEqual(0u,repeats);Assert::AreEqual(0u,drops);
            }
        }
        TEST_METHOD(TimestampToleranceDoesNotConsumeAFutureOrHideRealCadenceDrift)
        {
            DisplayVsyncClock clock;
            clock.BeginSource(0,1000000000,1,60,false);
            Assert::IsTrue(clock.SourceDue(0.000009));
            Assert::IsFalse(clock.SourceDue(0.004));
            unsigned repeats=0,drops=0;uint64_t next=1;
            clock.Submitted();
            for (uint64_t slot=1;slot<=60000;++slot) {
                while (clock.SourceDue((next+1)/59.94)) { ++next; ++drops; }
                if (clock.SourceDue(next/59.94)) ++next;
                else ++repeats;
                clock.Submitted();
            }
            // The source is 60 frames slower over 1000 seconds. The window
            // removes jitter only; it neither speeds up nor locks the source.
            Assert::AreEqual(60u,repeats);Assert::AreEqual(0u,drops);
        }
        TEST_METHOD(TimestampQuantumIsBoundedAndReplacedAcrossGenerationChanges)
        {
            DisplayVsyncClock clock;
            for (double quantum : {0.0,-1.0,static_cast<double>(NAN)}) {
                clock.BeginSource(0,1000000000,1,60,true,quantum);
                Assert::AreEqual(1e-5,clock.SourceToleranceSeconds(),1e-12);
            }
            clock.BeginSource(0,1000000000,1,60,true,1.0);
            Assert::AreEqual(1e-4,clock.SourceToleranceSeconds(),1e-12);
            Assert::IsFalse(clock.SourceDue(0.004));
            clock.BeginSource(2,2000000000,2,60,false,1e-6);
            Assert::AreEqual(1e-5,clock.SourceToleranceSeconds(),1e-12);
            Assert::IsFalse(clock.SourceDue(2.004));
        }
        TEST_METHOD(PhaseJitterCannotCauseMatchedRateRepeatRetirePairs)
        {
            for (const double hz : {24.0,59.94097,60.0}) {
                DisplayVsyncClock clock;
                auto pts=[&](uint64_t n) { return 100.0+n/hz+(n%2?-.00114:.00114); };
                clock.BeginSource(pts(0),1000000000,1,hz,false);
                clock.Submitted();
                uint64_t next=1;unsigned repeats=0,drops=0;
                for (uint64_t slot=1;slot<=10000;++slot) {
                    while (clock.CanRetireBefore(pts(next+1))) { ++next; ++drops; }
                    if (clock.SourceDue(pts(next))) ++next; else ++repeats;
                    clock.Submitted();
                }
                Assert::AreEqual(0u,repeats);Assert::AreEqual(0u,drops);
            }
        }
        TEST_METHOD(EligibilityDoesNotMeanThePredecessorCanBeRetired)
        {
            DisplayVsyncClock clock;clock.BeginSource(0,1000000000,1,24,false);
            Assert::IsTrue(clock.SourceDue(.00114));
            Assert::IsFalse(clock.CanRetireBefore(.00114));
            Assert::IsFalse(clock.CanRetireBefore(-.00114));
            Assert::IsTrue(clock.CanRetireBefore(-.004));
            Assert::IsFalse(clock.SourceDue(.004));
            clock.BeginSource(0,1000000000,2,360,false);
            Assert::IsTrue(clock.DecisionBandSeconds()<=.25/360);
        }
        TEST_METHOD(JitteredFilmCadenceKeepsThreeTwoPhaseAndRealDrift)
        {
            DisplayVsyncClock clock;clock.BeginSource(0,1000000000,1,60,false);
            int holds[4]{};
            for (int frame=0;frame<4;++frame)
                while (!clock.SourceDue((frame+1)/24.0+(frame%2?.00114:-.00114))) {
                    ++holds[frame];clock.Submitted();
                }
            Assert::AreEqual(3,holds[0]);Assert::AreEqual(2,holds[1]);
            Assert::AreEqual(3,holds[2]);Assert::AreEqual(2,holds[3]);
            // A genuinely faster independent input must still retire sources.
            clock.Reset();clock.BeginSource(0,1000000000,1,60,false);clock.Submitted();
            uint64_t next=1;unsigned drops=0;
            for (unsigned slot=1;slot<=60000;++slot) {
                while (clock.CanRetireBefore((next+1)/60.06)) { ++next; ++drops; }
                if (clock.SourceDue(next/60.06)) ++next;
                clock.Submitted();
            }
            Assert::IsTrue(drops>=59&&drops<=60);
        }
        TEST_METHOD(OutputChangeRecoveryWaitsForOneSuccessfulPresentAndCoalesces)
        {
            DisplayCadenceTransition transition;
            Assert::IsFalse(transition.Presented(true,true));
            transition.OutputChanged();transition.OutputChanged();
            Assert::IsFalse(transition.Presented(false,true));
            Assert::IsTrue(transition.Presented(true,true));
            Assert::IsFalse(transition.Presented(true,true));
            transition.OutputChanged();
            Assert::IsFalse(transition.Presented(true,false));
            Assert::IsFalse(transition.Presented(true,true));
        }
        TEST_METHOD(DiscontinuityGenerationAndRateChangesReanchor)
        {
            DisplayVsyncClock clock;
            clock.BeginSource(10.0, 1000000000, 1, 120.0, false);
            clock.Submitted();
            clock.BeginSource(2.0, 2000000000, 1, 120.0, true);
            Assert::AreEqual(2.0, clock.SourcePts(), 1e-9);
            clock.BeginSource(3.0, 3000000000, 2, 60.0, false);
            Assert::IsFalse(clock.Matches(1, 60.0)); Assert::IsTrue(clock.Matches(2, 60.0));
            clock.BeginSource(3.01, 3010000000, 2, 120.0, false);
            Assert::IsTrue(clock.Matches(2, 120.0));
            Assert::AreEqual(3.01, clock.SourcePts(), 1e-9);
        }
        TEST_METHOD(StallRetiresMissedRefreshesWithoutCatchupBurst)
        {
            DisplayVsyncClock clock;
            clock.BeginSource(0.0, 1000000000, 1, 60.0, false);
            clock.Submitted(); clock.SkipMissed(1500000000);
            Assert::AreEqual(0.5, clock.SourcePts(), 1e-9);
            clock.Submitted(); Assert::IsTrue(clock.DeadlineNs() > 1500000000);
        }
        TEST_METHOD(SubmissionWaitBoundsFastPresentsWithoutFeedback)
        {
            const double targetHz = 24000.0 / 1001.0;
            const unsigned depth = 2;
            const int64_t baseNs = 1000000000;
            const int64_t fastPresentIntervalNs = 16666667;
            const double periodSeconds = 1.0 / targetHz;
            DisplayVsyncClock clock;
            clock.BeginSource(0.0, baseNs, 1, targetHz, false);
            int64_t nowNs = baseNs;
            bool waited = false;
            for (unsigned attempt = 0; attempt < 600; ++attempt) {
                nowNs += fastPresentIntervalNs;
                const int64_t waitNs = clock.SubmissionWaitNs(nowNs, depth);
                if (waitNs > 0) { waited = true; nowNs += waitNs; }
                clock.Submitted();
                const double leadSeconds = clock.SourcePts() -
                    static_cast<double>(nowNs - baseNs) / 1e9;
                Assert::IsTrue(leadSeconds <= (depth + 1.0) * periodSeconds + 1e-8);
            }
            Assert::IsTrue(waited);
        }
        TEST_METHOD(SubmissionWaitAllowsMatched24And60HzWorkAhead)
        {
            const int64_t baseNs = 1000000000;
            for (const auto& rates : {std::pair<double, double>{24000.0 / 1001.0, 24.0},
                                      std::pair<double, double>{60.0, 60.0}}) {
                DisplayVsyncClock clock;
                clock.BeginSource(0.0, baseNs, 1, rates.first, false);
                const int64_t intervalNs = static_cast<int64_t>(
                    std::llround(1e9 / rates.second));
                int64_t nowNs = baseNs;
                for (unsigned slot = 0; slot < 240; ++slot) {
                    Assert::AreEqual(int64_t(0), clock.SubmissionWaitNs(nowNs, 2));
                    clock.Submitted();
                    nowNs += intervalNs;
                }
            }
        }
        TEST_METHOD(MatchedNear60HzLowWaterDoesNotCreateRepeatsOrRetirements)
        {
            struct SimulationResult
            {
                unsigned sourcePresents = 0;
                unsigned cachedRepeats = 0;
                unsigned retiredSources = 0;
            };

            auto simulate = [](double sourceHz, double displayHz,
                unsigned sourcePresentsToRun)
            {
                constexpr int64_t baseNs = 1'000'000'000LL;
                constexpr size_t desiredDepth = 3;
                constexpr unsigned presentDepth = 2;
                constexpr double timestampQuantum = 1e-5;
                constexpr int64_t workNs = 300'000;
                constexpr int64_t callbackJitterNs[] = {
                    100'000, 900'000, 200'000, 1'200'000,
                    400'000, 1'500'000, 300'000, 1'000'000 };

                DisplayVsyncClock clock;
                clock.BeginSource(0.0, baseNs, 7, displayHz, false,
                    timestampQuantum);
                auto sourcePts = [&](uint64_t sequence)
                {
                    const double raw = static_cast<double>(sequence) / sourceHz;
                    return std::round(raw / timestampQuantum) * timestampQuantum;
                };
                auto arrivalNs = [&](uint64_t sequence)
                {
                    const int64_t sourcePeriodNs = static_cast<int64_t>(
                        std::llround(1e9 / sourceHz));
                    const int64_t periodsAfterPrefill =
                        static_cast<int64_t>(sequence) - 2;
                    const int64_t jitter = callbackJitterNs[
                        sequence % (sizeof(callbackJitterNs) / sizeof(callbackJitterNs[0]))];
                    return baseNs + periodsAfterPrefill * sourcePeriodNs + jitter;
                };

                std::deque<double> queue;
                for (uint64_t sequence = 0; sequence < desiredDepth; ++sequence)
                    queue.push_back(sourcePts(sequence));
                uint64_t nextCapture = desiredDepth;
                int64_t nowNs = baseNs;
                SimulationResult result;

                auto publishArrivalsThrough = [&](int64_t throughNs)
                {
                    while (nextCapture < sourcePresentsToRun + 32 &&
                        arrivalNs(nextCapture) <= throughNs)
                    {
                        queue.push_back(sourcePts(nextCapture));
                        ++nextCapture;
                    }
                };

                for (unsigned iteration = 0;
                    result.sourcePresents < sourcePresentsToRun &&
                        iteration < sourcePresentsToRun * 8 + 64;
                    ++iteration)
                {
                    // Model bounded Present(1) backpressure. Capture callbacks
                    // can fill the queue while the render thread waits.
                    clock.SkipMissed(nowNs);
                    const int64_t waitNs = clock.SubmissionWaitNs(
                        nowNs, presentDepth);
                    if (waitNs > 0)
                    {
                        nowNs += waitNs;
                        publishArrivalsThrough(nowNs);
                    }
                    publishArrivalsThrough(nowNs);

                    auto canDequeue = [&]()
                    {
                        return AlphaQueuePolicy::CanDequeuePrepared(
                            queue.size(), desiredDepth, false,
                            false, false, false);
                    };

                    // Match the renderer's stale-head retirement rule.
                    while (queue.size() > desiredDepth && queue.size() >= 2 &&
                        canDequeue() && clock.CanRetireBefore(queue[1]))
                    {
                        queue.pop_front();
                        ++result.retiredSources;
                    }

                    if (canDequeue() && !queue.empty() &&
                        clock.SourceDue(queue.front()))
                    {
                        queue.pop_front();
                        ++result.sourcePresents;
                        clock.Submitted();
                        nowNs += workNs;
                        continue;
                    }

                    const bool repeat = ShouldPresentDisplayRepeat(clock,
                        !queue.empty(), false,
                        queue.empty() ? NAN : queue.front());
                    if (repeat)
                    {
                        ++result.cachedRepeats;
                        clock.Submitted();
                        nowNs += workNs;
                        continue;
                    }

                    // A due head below healthy low-water waits for capture to
                    // restore dequeue eligibility instead of presenting a copy.
                    if (nextCapture >= sourcePresentsToRun + 32)
                        break;
                    nowNs = arrivalNs(nextCapture);
                    publishArrivalsThrough(nowNs);
                }
                return result;
            };

            const double displayHz = 60000.0 / 1001.0;
            const auto matched = simulate(59.94097, displayHz, 600);
            Assert::AreEqual(600u, matched.sourcePresents);
            Assert::AreEqual(0u, matched.retiredSources);
            Assert::AreEqual(0u, matched.cachedRepeats);

            DisplayVsyncClock policy;
            const int64_t policyBaseNs = 1'000'000'000LL;
            policy.BeginSource(0.0, policyBaseNs, 9, displayHz, false);
            policy.Submitted();
            const double dueHeadPts = 1.0 / displayHz;
            Assert::IsTrue(policy.SourceDue(dueHeadPts));
            Assert::IsFalse(ShouldPresentDisplayRepeat(policy,
                true, false, dueHeadPts));
            Assert::IsTrue(ShouldPresentDisplayRepeat(policy,
                true, false, 2.0 / displayHz));
            Assert::IsFalse(ShouldPresentDisplayRepeat(policy,
                true, true, dueHeadPts));
            Assert::IsTrue(ShouldPresentDisplayRepeat(policy,
                false, false, NAN));
            Assert::IsFalse(ShouldPresentDisplayRepeat(policy,
                true, false, NAN));

            // A new output/source epoch starts a fresh clock domain.
            policy.BeginSource(0.0, policyBaseNs + 100'000'000LL,
                10, 60.0, false);
            Assert::IsFalse(policy.Matches(9, 60.0));
            Assert::IsTrue(policy.Matches(10, 60.0));
            Assert::AreEqual(0.0, policy.SourcePts(), 1e-9);
            // Preserve repeats when the source is genuinely ahead of its slot,
            // and when no source is queued.
            DisplayVsyncClock film;
            film.BeginSource(0.0, 1'000'000'000LL, 8, 60.0, false);
            Assert::IsTrue(ShouldPresentDisplayRepeat(film,
                true, false, 1.0 / 24.0));
            Assert::IsTrue(ShouldPresentDisplayRepeat(film,
                false, false, NAN));
        }
        TEST_METHOD(SubmissionWaitClampsDepthAndBoundsPostStallWorkAhead)
        {
            DisplayVsyncClock clock;
            const int64_t baseNs = 1000000000;
            clock.BeginSource(0.0, baseNs, 1, 60.0, false);
            for (int slot = 0; slot < 10; ++slot) clock.Submitted();
            Assert::AreEqual(clock.SubmissionWaitNs(baseNs, 1),
                clock.SubmissionWaitNs(baseNs, 0));
            Assert::AreEqual(clock.SubmissionWaitNs(baseNs, 8),
                clock.SubmissionWaitNs(baseNs, 100));

            clock.Reset();
            clock.BeginSource(0.0, baseNs, 1, 60.0, false);
            clock.Submitted();
            const int64_t afterStallNs = baseNs + 500000000;
            clock.SkipMissed(afterStallNs);
            unsigned immediateSlots = 0;
            int64_t waitNs = 0;
            do {
                waitNs = clock.SubmissionWaitNs(afterStallNs, 2);
                if (waitNs > 0) break;
                clock.Submitted();
                ++immediateSlots;
            } while (immediateSlots <= 3);
            Assert::AreEqual(3u, immediateSlots);
            Assert::IsTrue(waitNs > 0);
        }
        TEST_METHOD(IndependentSourceClockDriftDoesNotReanchorPlayback)
        {
            DisplayVsyncClock clock;
            clock.BeginSource(0.0, 1000000000, 1, 60.0, false);
            for (int frame = 1; frame <= 10000; ++frame) {
                clock.Submitted();
                clock.BeginSource(frame / 59.94,
                    1000000000LL + static_cast<int64_t>(frame * 1e9 / 60.0), 1, 60.0, false);
            }
            Assert::AreEqual(10000.0 / 60.0, clock.SourcePts(), 1e-9);
        }
        TEST_METHOD(BrokenSourceTimestampsUseOneAnchoredDomainForPeekAndAccept)
        {
            DisplaySourceClock source;
            Assert::AreEqual(10.0,source.Accept(10.0,100,24,1,false),1e-9);
            const double peek=source.Preview(10.0,101,24,1);
            Assert::AreEqual(10.0+1.0/24,peek,1e-9);
            Assert::AreEqual(peek,source.Accept(10.0,101,24,1,false),1e-9);
            Assert::IsTrue(source.Synthetic());
            Assert::AreEqual(10.0+2.0/24,source.Accept(1.0,102,24,1,false),1e-9);
            Assert::AreEqual(10.0+3.0/24,source.Accept(200.0,103,24,1,false),1e-9);
            Assert::AreEqual(2.0,source.Accept(2.0,1,24,2,false),1e-9);
            Assert::IsFalse(source.Synthetic());
        }
        TEST_METHOD(MissingTimestampsAndCadenceRepeatsShareTheSameFallback)
        {
            DisplaySourceClock source;
            Assert::AreEqual(4.0,source.Accept(NAN,96,24,1,false),1e-9);
            Assert::AreEqual(4.0,source.Preview(NAN,96,24,1),1e-9);
            const double next=source.Preview(NAN,97,24,1);
            Assert::AreEqual(4.0+1.0/24,next,1e-9);
            Assert::AreEqual(next,source.Accept(NAN,97,24,1,false),1e-9);
            Assert::AreEqual(0.0,source.Accept(0.0,0,24,1,true),1e-9);
        }
        TEST_METHOD(HealthySourceClockKeepsActualDriftAndRejectsBackwardJitter)
        {
            DisplaySourceClock source;
            source.Accept(1.0,1,60,1,false);
            Assert::AreEqual(1.0+1.0/59.94,source.Accept(1.0+1.0/59.94,2,60,1,false),1e-9);
            Assert::IsFalse(source.Synthetic());
            const double previous=1.0+1.0/59.94;
            Assert::AreEqual(previous+1.0/60,source.Accept(previous-1e-6,3,60,1,false),1e-9);
            Assert::IsTrue(source.Synthetic());
        }
        TEST_METHOD(HighRefreshRepeatsNominalFieldPicturesWithoutExtraTemporalWork)
        {
            DisplayVsyncClock clock;
            clock.BeginSource(0.0,1000000000,1,360,false);
            int slots=0;
            while(!clock.SourceDue(1.0/40)) { ++slots; clock.Submitted(); }
            Assert::AreEqual(9,slots);
            Assert::AreEqual(1.0/40,clock.SourcePts(),1e-9);
        }
        TEST_METHOD(FractionalFilmRatesKeepCadenceWithoutRetimingToDisplay)
        {
            for(double hz:{119.88,120.0}) {
                DisplayVsyncClock clock;
                clock.BeginSource(0,1000000000,1,hz,false);
                int slots=0;
                for(int source=1;source<=23976;++source)
                    while(!clock.SourceDue(source/23.976)) { clock.Submitted(); ++slots; }
                Assert::AreEqual(hz==120.0?120000:119880,slots);
            }
        }
        TEST_METHOD(SecondaryMonitorStatisticsCannotMoveProjectorSchedule)
        {
            constexpr double target=59.941, other=59.95061;
            DisplayVsyncClock clock;
            DisplayCadenceRecovery recovery;
            DisplayCadenceHealth diagnostics;
            recovery.SetTarget(2,target);
            int doubled=0;
            uint32_t previous=0;
            for (uint32_t i=0;i<60000;++i) {
                const int64_t now=1000000000LL+std::llround(i*1e9/target);
                AlphaDxgiPresentationSample sample{};
                sample.generation=1; sample.expectedDisplayHz=target;
                sample.qpcFrequency=1000000000;
                sample.available=true;
                sample.timingStatus=AlphaPresentationTimingStatus::Available;
                sample.syncRefreshCount=static_cast<uint32_t>(std::floor(i*other/target));
                sample.syncQpc=1000000000LL+std::llround(sample.syncRefreshCount*1e9/other);
                if (sample.syncRefreshCount-previous==2) ++doubled;
                previous=sample.syncRefreshCount;
                diagnostics.Observe(sample,now,2);
                if (i && (!clock.SourceDue(i/target,i+1) ||
                    clock.CanRetireBefore((i+1)/target,i+2))) Assert::Fail(L"Incorrect frame selection");
                clock.BeginSource(i/target,now,1,target,false,0,i+1,60000./1001);
                if (std::abs(clock.DeadlineNs()-now)>1) Assert::Fail(L"Projector deadline moved");
                clock.Submitted();
                recovery.ObserveSubmission(i+1,now,3,true);
                if (recovery.Fallback() || recovery.Pending()) Assert::Fail(L"Unexpected output recovery");
            }
            Assert::IsTrue(doubled>=9);
            Assert::AreEqual<uint64_t>(1,clock.ScheduleSerial());
        }

        TEST_METHOD(SceneCorrectionUsesTargetRateAndLocalQueueProgress)
        {
            AlphaCadenceCorrectionInput input;
            input.enabled=true; input.generation=1; input.desiredQueueDepth=4;
            input.captureRateHz=59.941133;
            input.queueDepth=3;
            input.SetLocalProgress(1,0,59.941,true);
            Assert::IsTrue(input.presentationEvidence==AlphaPresentationEvidence::Unavailable);
            AlphaCadenceCorrectionPolicy policy;
            for (uint32_t n=1;n<=60000;++n) {
                input.sourceSequence=n;
                input.SetLocalProgress(1,n,59.941,true);
                if (policy.Evaluate(input).action!=AlphaCadenceAction::None) Assert::Fail(L"False correction");
            }
            Assert::AreEqual<uint64_t>(0,input.presentationDebt);
            input.queueDepth=5;
            input.SetLocalProgress(2,60001,59.941,true);
            Assert::AreEqual<uint64_t>(2,input.presentationDebt);
            Assert::AreEqual<uint32_t>(60001,input.lastPresentId);
            input.SetLocalProgress(3,60002,59.941,false);
            Assert::IsTrue(input.presentationEvidence==AlphaPresentationEvidence::Unavailable);
        }

        TEST_METHOD(OptionalWorkIsBoundedByLocalSubmissionAndPresentCost)
        {
            PresentationAnalysisBudget budget;
            budget.ObserveSubmission(1,1000000,1000500,1000000,59.94,59.941,4);
            const auto normal=budget.Begin(1,1002000,1000000,false,false);
            Assert::IsTrue(normal.phaseKnown && normal.allowanceMs>0 && normal.allowanceMs<=2);
            budget.ObserveSubmission(1,1016683,1029333,1000000,59.94,59.941,5.561);
            Assert::AreEqual<int64_t>(0,budget.Begin(1,1030000,1000000,false,false).deadlineQpc);
            Assert::AreEqual<int64_t>(0,budget.Begin(1,1030000,1000000,false,true).deadlineQpc);
            budget.ObserveSubmission(2,1050000,1050100,1000000,24,120,9);
            Assert::AreEqual<int64_t>(0,budget.Begin(2,1050500,1000000,false,false).deadlineQpc);
            budget.ObserveSubmission(2,1060000,1060300,1000000,24,0,3);
            Assert::IsFalse(budget.Begin(2,1060500,1000000,false,false).phaseKnown);
        }

        TEST_METHOD(NonfiniteTimestampCannotDrainAnActiveSlotClock)
        {
            DisplayVsyncClock clock;
            clock.BeginSource(1.0,1000000000,1,60,false);
            Assert::IsFalse(clock.SourceDue(NAN));
        }
        TEST_METHOD(UnknownOrInvalidRefreshDisablesTheClock)
        {
            DisplayVsyncClock clock;
            for (double hz : {0.0, -1.0, 1000.0, std::numeric_limits<double>::quiet_NaN()}) {
                clock.BeginSource(1.0, 1000000000, 1, hz, false);
                Assert::IsFalse(clock.Active());
            }
            clock.BeginSource(1.0, 1000000000, 1, 60.0, false);
            clock.Reset(); Assert::IsFalse(clock.Active());
        }
    };
}
