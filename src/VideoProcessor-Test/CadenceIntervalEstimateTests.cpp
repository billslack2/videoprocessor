#include "pch.h"
#include "CppUnitTest.h"
#include <CadenceIntervalEstimate.h>
#include <OsdDisplayRate.h>
#include <vprenderer/DisplayObserverRetry.h>
#include <SettledVideoDelay.h>
#include <limits>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests
{
    TEST_CLASS(CadenceIntervalEstimateTests)
    {
        using Estimate = CadenceIntervalEstimate;
        static void Feed(Estimate& estimate, uint64_t begin, uint64_t end,
            double difference, const Estimate::Contract& contract = {})
        {
            for (uint64_t ms = begin; ms <= end; ms += 1000)
                estimate.Update(ms, 24.0 + difference, 24.0, contract);
        }
    public:
        TEST_METHOD(OsdDisplayRateUsesScreenTimeAcrossHoldsRepeatsAndDiscards)
        {
            for (int cycles : {24, 60}) {
                OsdDisplayRate rate;
                const double actual = cycles / 1.001;
                for (int i = 0; i <= 620; ++i) {
                    auto s = Observation(i, 0, actual + 0.001);
                    s.screen = (10LL * s.frequency) + i * 10010000LL;
                    s.counts.intervals = s.counts.displayed = 10 + i * (cycles - 1);
                    s.counts.held = s.counts.repeated = s.counts.discarded = i;
                    s.counts.dxgiHeld = i * 3;
                    s.totalMs = 0; // Startup delay is independent of ScreenTime.
                    const double expected = i < 5 ? 0.0 : actual;
                    Assert::AreEqual(expected, rate.Observe(s), 1e-8);
                    Assert::AreEqual(expected, rate.Observe(s), 1e-8);
                }
            }
        }

        TEST_METHOD(OsdDisplayRateFallsBackAndRequalifiesAfterGapsOrReset)
        {
            OsdDisplayRate rate;
            for (int i = 0; i <= 5; ++i)
                Assert::AreEqual(i < 5 ? 0.0 : 60.0, rate.Observe(Observation(i, 0)), 1e-8);
            for (int i = 6; i <= 11; ++i) {
                auto s = Observation(i, 0);
                ++s.counts.gaps;
                Assert::AreEqual(i < 11 ? 0.0 : 60.0, rate.Observe(s), 1e-8);
            }
            auto next = Observation(12, 0);
            ++next.counts.gaps;
            auto rejects = [&](ObservedVideoDelayV1 changed) {
                auto copy = rate;
                Assert::AreEqual(0.0, copy.Observe(changed));
            };
            auto s = next; s.counts.fresh = false; rejects(s);
            s = next; s.counts.error = 1; rejects(s);
            s = next; ++s.counts.cutoff; rejects(s);
            s = next; ++s.monitor; rejects(s);
            s = next; ++s.generation; rejects(s);
            s = next; ++s.mode; rejects(s);
            s = next; --s.counts.intervals; rejects(s);
            s = next; s.screen += 4*s.frequency; rejects(s);
            s = next; s.screen -= 2*s.frequency; rejects(s);
            s = next; s.hz = 59.94; rejects(s);
            rate.Reset();
            Assert::AreEqual(0.0, rate.Observe(next));
        }

        TEST_METHOD(OsdDisplayRateRejectsUnmatchedCadenceAndImplausibleRates)
        {
            OsdDisplayRate rate;
            for (int i = 0; i <= 12; ++i) {
                auto s = Observation(i, 0);
                if (i < 6) s.counts.intervals = 0;
                else s.counts.displayed = s.counts.intervals = 24 * i;
                Assert::AreEqual(0.0, rate.Observe(s));
            }
        }

        static ObservedVideoDelayV1 Observation(int sec, double deltaHz, double hz=60)
        {
            ObservedVideoDelayV1 s{};
            s.counts.fresh=true;
            s.counts.cutoff=1;
            s.generation=s.epoch=s.revision=s.viewport=s.chain=s.monitor=1;
            s.mode=3;
            s.hz=hz;
            s.frequency=10000000;
            s.screen=(sec+10)*s.frequency;
            s.source=s.counts.intervals=s.counts.displayed=uint64_t((sec+10)*hz);
            s.totalMs=130+sec*1000.0*deltaHz/hz;
            return s;
        }
        TEST_METHOD(TrendUsesRealTimeAndCorrectSignAcrossMatchedRates)
        {
            for (double hz : {24000.0/1001, 25.0, 50.0, 59.941, 120.0}) {
                for (double diff : {1.0/14400, -1.0/14400}) {
                    Estimate e;
                    Estimate::Contract c{};
                    c.rateSource=3;
                    for(int sec=0;sec<=720;++sec) {
                        auto s=Observation(sec,diff,hz);
                        if (sec%5==4) continue;
                        e.Update(sec*1000,hz,hz-0.0002,c,false,&s);
                        e.Update(sec*1000+1,hz,hz-0.0002,c,false,&s);
                        Assert::IsTrue(e.UsingTrend()==(sec>=60));
                        if (sec%5==0)
                            Assert::AreEqual(double(sec),e.TrendSeconds());
                        Assert::AreEqual(sec < 599 ? 0.0 : diff, e.ProjectionHz(), 1e-10);
                    }
                    Assert::AreEqual(600.0,e.EvidenceSeconds());
                    Assert::AreEqual(diff,e.EstimatedDifferenceHz(),1e-10);
                    Assert::AreEqual(diff>0 ? L"Drop every 4h0m0s" : L"Repeat every 4h0m0s",e.Text().c_str());
                }
            }
        }
        TEST_METHOD(LongTrendSmoothsTimestampVariationAndExpiresOldObservations)
        {
            Estimate e;
            Estimate::Contract c{};
            c.rateSource=3;
            constexpr double drift=1.0/28800;
            for (int sec=0;sec<=2700;++sec) {
                auto s=Observation(sec,drift);
                // A 20 microsecond oscillation can distort a three-minute fit.
                // Stop it at a zero crossing so the last window is noise free.
                if (sec<900)
                    s.totalMs+=0.020*std::sin(2.0*3.141592653589793*sec/180.0);
                e.Update(sec*1000,60,59.999,c,false,&s);
                if (sec>=600 && sec<=900) {
                    Assert::IsTrue(e.UsingTrend());
                    Assert::AreEqual(drift,e.EstimatedDifferenceHz(),5e-7);
                }
            }
            Assert::AreEqual(1800.0,e.TrendSeconds());
            Assert::AreEqual(drift,e.EstimatedDifferenceHz(),1e-10);
            auto step=Observation(2701,drift);
            ++step.counts.held;
            e.Update(2701000,60,59.999,c,false,&step);
            Assert::AreEqual(0.0,e.ProjectionHz());
            Assert::IsFalse(e.UsingTrend());
            Assert::AreEqual(0.0,e.TrendSeconds());
            Assert::AreEqual(600.0,e.EvidenceSeconds());
        }
        // Advance the two clocks by whole source periods. The Epson outage
        // lost about 719 observations, with 119 observer gap notifications.
        static ObservedVideoDelayV1 EpsonPoint(int sec, double diff, unsigned outages = 0)
        {
            const double hz = 59.941;
            auto s = Observation(sec, diff, hz);
            const auto frames = std::llround(sec * hz);
            const auto ticks = std::llround(double(frames) * s.frequency / hz);
            s.source = 600 + frames;
            s.screen = 10 * s.frequency + ticks;
            s.counts.lastPresent = s.screen - 400000;
            s.counts.gaps = 119 * outages;
            s.counts.displayed = s.source - 719 * outages;
            s.counts.intervals = s.counts.displayed - 1 - 4 * outages;
            s.totalMs = 130 + double(ticks) / s.frequency * 1000.0 * diff / hz + 0.2 * outages;
            return s;
        }

        TEST_METHOD(ClockHistorySurvivesOnlyProvenFramingChanges)
        {
            Estimate::Contract c{}; c.rateSource=3;
            constexpr double diff=1.0/45000;
            Estimate baseline;
            OsdDisplayRate rate;
            for(int sec=0;sec<=540;++sec) {
                auto s=EpsonPoint(sec,diff);
                baseline.Update(sec*1000,s.hz,s.hz,c,false,&s);
                rate.Observe(s);
            }
            for (int fault=0;fault<=13;++fault) {
                auto e=baseline;
                auto hz=rate;
                auto s=EpsonPoint(541,diff);
                ++s.viewport; s.revision+=2;
                switch(fault) {
                case 1: ++s.epoch; break;
                case 2: ++s.generation; break;
                case 3: ++s.counts.gaps; break;
                case 4: ++s.source; break;
                case 5: s.mode=4; break;
                case 6: ++s.counts.held; break;
                case 7: ++s.counts.repeated; break;
                case 8: ++s.counts.discarded; break;
                case 9: ++s.monitor; break;
                case 10: ++s.counts.cutoff; break;
                case 11: ++s.chain; break;
                case 12: s.screen+=s.frequency/60; break;
                case 13: s.totalMs+=16.68; break;
                }
                e.Update(541000,s.hz,s.hz,c,false,&s);
                Assert::IsTrue((hz.Observe(s)>0)==(!fault || fault==13));
                Assert::IsTrue((e.TrendSeconds()>539)==!fault);
                if (fault) continue;
                for(int sec=542;sec<=603;++sec) {
                    s=EpsonPoint(sec,diff);
                    ++s.viewport; s.revision+=2;
                    s.totalMs+=0.1;
                    e.Update(sec*1000,s.hz,s.hz,c,false,&s);
                }
                Assert::AreEqual(diff,e.ProjectionHz(),1e-7);
            }
        }

        TEST_METHOD(ScanoutStepsLeaveContinuousMeasuredDriftAndAreAppliedOnce)
        {
            OsdClockOffset clock;
            ScanoutProgress p{};
            p.tracked=p.paired=true;
            double ms=0;
            for(int i=0;i<35;++i) {
                auto s=Observation(0,0);
                s.screen+=i*s.frequency/5;
                s.counts.lastPresent=s.screen-480000;
                s.source+=12*i; s.counts.intervals+=12*i; s.counts.displayed+=12*i;
                s.totalMs=148+(i>=6 ? 0.3 : 0);
                if(i>=12 && i<18) s.totalMs-=1000.0/60;
                if(i==12 || i==18 || i==24) {
                    ++p.serial; p.screen=s.screen;
                    if(i==12) ++p.skipped;
                    if(i==18) ++p.reused;
                    if(i==24) { ++p.skipped; ++p.held; }
                }
                clock.Observe(s,ms,1,p);
                if(i>=11) {
                    Assert::IsTrue(clock.Observe(s,ms,1,p));
                    Assert::AreEqual(0.3,ms,1e-8);
                }
            }
            Assert::AreEqual(0.0,clock.AccountedMs(),1e-8);
        }

        TEST_METHOD(PhysicalClockSurvivesProfileOutageAndSceneCorrections)
        {
            Estimate::Contract c{};
            c.monitor=L"Epson"; c.rateSource=3; c.signalGeneration=7;
            c.captureNominalHz=c.displayNominalHz=59.941;
            constexpr double diff=0.000020;
            Estimate baseline;
            OsdClockOffset offset;
            double ms=0;
            for(int sec=0;sec<=1050;++sec) {
                auto s=EpsonPoint(sec,diff);
                if(sec>=410) {++s.viewport; ++s.revision;}
                baseline.Update(sec*1000,s.hz,s.hz,c,false,&s);
                offset.Observe(s,ms,c.signalGeneration);
            }
            const double before=baseline.TrendSeconds();
            Assert::IsTrue(before>1048 && baseline.UsingTrend());
            const double origin=offset.OriginMs();
            for(int fault=0;fault<=6;++fault) {
                auto e=baseline; auto measured=offset; auto contract=c;
                for(int sec=1051;sec<1160;++sec) e.Update(sec*1000,59.941,59.941,c);
                if(fault!=1) e.PauseRenderer();
                if(fault==2) ++contract.signalGeneration;
                if(fault==3) contract.monitor=L"Other";
                if(fault==4) contract.displayNominalHz=60;
                for(int sec=1160;sec<=1185;++sec) {
                    auto s=EpsonPoint(sec,diff);
                    s.counts.gaps=4533;
                    if(fault!=1) {
                        ++s.epoch; ++s.chain; ++s.counts.cutoff; s.source-=60000;
                    }
                    if(fault==5) ++s.monitor;
                    if(fault==6) ++s.frequency;
                    // Late after the interruption, then drop and repeat on
                    // distinct cuts. Preserve the slope, expose the steps.
                    if(sec<1170 || sec>=1178) s.totalMs+=1000/s.hz;
                    if(sec>=1170) ++s.source;
                    if(sec>=1178) {--s.source; ++s.counts.repeated;}
                    e.Update(sec*1000,s.hz,s.hz,contract,false,&s);
                    const bool fresh=measured.Observe(s,ms,contract.signalGeneration);
                    if(fault<2) {
                        Assert::IsTrue(fresh);
                        Assert::AreEqual(origin,measured.OriginMs());
                        Assert::IsTrue((ms>16)==(sec<1170 || sec>=1178));
                        if(sec<1163) {
                            Assert::IsFalse(e.UsingTrend());
                            Assert::AreEqual(before,e.TrendSeconds());
                        }
                        if(sec==1169 || sec==1177 || sec==1185)
                            Assert::AreEqual(diff,e.ProjectionHz(),1e-9);
                    } else if(sec==1160 && (fault==2 || fault>=5))
                        Assert::IsFalse(fresh);
                }
                if(fault<2) Assert::IsTrue(e.TrendSeconds()>before && e.TrendSeconds()<before+20);
                else Assert::IsTrue(e.TrendSeconds()<30 && !e.UsingTrend());
            }
        }

        TEST_METHOD(MeasuredClockOffsetKeepsOriginAcrossNlsAndRejectsStaleOutput)
        {
            OsdClockOffset clock;
            double ms=0;
            auto point=[](int i) {
                auto s=Observation(0,0);
                s.screen+=i*s.frequency/5;
                s.counts.lastPresent=s.screen-480000;
                s.source+=12*i; s.counts.intervals+=12*i; s.counts.displayed+=12*i;
                s.totalMs=i<6 ? 156.427 : 156.611;
                if(i>=15) { ++s.viewport; ++s.revision; }
                return s;
            };
            for(int i=0;i<=20;++i) {
                auto s=point(i);
                if(i==12) s.totalMs+=1.25;
                Assert::IsTrue(clock.Observe(s,ms)==(i>=4));
                if(i>=10) Assert::AreEqual(0.184,ms,1e-8);
            }
            auto duplicate=point(20);
            Assert::IsTrue(clock.Observe(duplicate,ms));
            Assert::AreEqual(0.184,ms,1e-8);
            auto stale=point(21); stale.counts.fresh=false;
            Assert::IsFalse(clock.Observe(stale,ms));
            auto step=point(22); step.totalMs+=1000.0/60;
            Assert::IsTrue(clock.Observe(step,ms));
            Assert::AreEqual(0.184+1000.0/60,ms,1e-8);
            for(int fault=0;fault<7;++fault) {
                auto copy=clock;
                auto s=point(23);
                if(fault==0) ++s.generation;
                if(fault==1) ++s.epoch;
                if(fault==2) ++s.monitor;
                if(fault==3) ++s.chain;
                if(fault==4) ++s.counts.cutoff;
                if(fault==5) { ++s.revision; ++s.viewport; ++s.counts.gaps; }
                if(fault==6) s.hz=24;
                Assert::IsFalse(copy.Observe(s,ms));
                Assert::AreEqual(0.0,copy.OriginMs());
            }
        }

        TEST_METHOD(BriefCompositionAndSceneStepPreserveOnlyMeasuredSegments)
        {
            constexpr double drift=0.00002;
            DisplayDelayTrend baseline;
            for (int sec=0;sec<=410;++sec) baseline.Observe(EpsonPoint(sec,drift),59.941);
            const double before=baseline.Seconds();
            for(int fault=0;fault<=7;++fault) {
                auto trend=baseline;
                for(int sec=411;sec<=420;++sec) {
                    auto s=EpsonPoint(sec,drift);
                    if(sec<=412) s.mode=4;
                    s.counts.gaps=3; s.counts.intervals-=7;
                    s.screen+=std::llround(s.frequency/s.hz);
                    s.totalMs+=1000.0/s.hz;
                    if(fault==1) ++s.epoch;
                    if(fault==2) ++s.monitor;
                    if(fault==3) ++s.source;
                    if(fault==4) s.counts.lastPresent-=s.frequency/10;
                    if(fault==5) s.totalMs+=6;
                    if(fault==6) s.mode=4;
                    if(fault==7) ++s.generation;
                    trend.Observe(s,59.941);
                    if(sec<=415 && !fault) {
                        Assert::IsFalse(trend.Ready());
                        Assert::AreEqual(before,trend.Seconds());
                    }
                }
                Assert::IsTrue(trend.Ready()==!fault);
                if(fault) {
                    trend.Observe(EpsonPoint(422,drift),59.941);
                    Assert::IsTrue(trend.Seconds()<15);
                } else {
                    Assert::AreEqual(drift,trend.DifferenceHz(),1e-9);
                    const auto retained=trend.Seconds();
                    for(int sec=421;sec<=430;++sec) {
                        auto s=EpsonPoint(sec,drift);
                        s.counts.gaps=3; s.counts.intervals-=8; --s.counts.displayed;
                        trend.Observe(s,59.941);
                    }
                    Assert::IsTrue(trend.Ready() && trend.Seconds()>retained);
                    Assert::AreEqual(drift,trend.DifferenceHz(),1e-9);
                }
            }
        }

        TEST_METHOD(WholeScanoutStepsKeepOnlyVerifiedClockHistory)
        {
            for (int step : {-2,-1,1,2,3}) for(int fault=0;fault<4;++fault) {
                DisplayDelayTrend trend;
                for(int sec=0;sec<=375;++sec) trend.Observe(EpsonPoint(sec,0.00002),59.941);
                for(int sec=376;sec<=378;++sec) {
                    auto s=EpsonPoint(sec,0.00002);
                    s.counts.gaps=3; s.counts.intervals-=7;
                    s.screen+=std::llround(step*s.frequency/s.hz);
                    s.totalMs+=step*1000.0/s.hz;
                    if(fault==1) ++s.counts.held;
                    if(fault==2) s.counts.lastPresent+=s.frequency/60;
                    if(fault==3) s.totalMs+=2;
                    trend.Observe(s,59.941);
                    Assert::IsTrue(trend.Ready()==(sec==378 && !fault && step!=3));
                }
                if(trend.Ready()) Assert::AreEqual(0.00002,trend.DifferenceHz(),1e-9);
            }
        }

        TEST_METHOD(VerifiedObserverLossKeepsOnlyWithinSegmentDriftAndMeasuredSeconds)
        {
            Estimate::Contract c{};
            c.rateSource = 3;
            for (double diff : {1.0/14400, -1.0/14400}) {
                Estimate e;
                auto feed = [&](int sec, unsigned losses) {
                    auto s = EpsonPoint(sec, diff, losses);
                    e.Update(sec*1000, s.hz, s.hz, c, false, &s);
                };
                for (int sec=0; sec<=626; ++sec) feed(sec,0);
                Assert::AreEqual(diff,e.ProjectionHz(),1e-10);
                const double before = e.TrendSeconds();
                auto delayed = EpsonPoint(626,diff);
                delayed.counts.gaps = 119;
                e.Update(627000,delayed.hz,delayed.hz,c,false,&delayed);
                Assert::IsFalse(e.UsingTrend());
                Assert::AreEqual(before,e.TrendSeconds());
                e.Update(628000,0,0,c,true);
                Assert::IsFalse(e.UsingTrend());
                Assert::AreEqual(before,e.TrendSeconds());
                for (int sec=629; sec<640; ++sec) e.Update(sec*1000,59.941,59.941,c);
                feed(640,1);
                feed(640,1);
                Assert::AreEqual(before,e.TrendSeconds());
                Assert::AreEqual(0.0,e.ProjectionHz());
                feed(641,1);
                Assert::IsFalse(e.UsingTrend());
                feed(642,1);
                Assert::AreEqual(diff,e.ProjectionHz(),1e-10);
                Assert::AreEqual(before+2,e.TrendSeconds(),0.02);
                // A second outage is a separate intercept, never another clock step.
                feed(656,2);
                feed(657,2);
                feed(658,2);
                Assert::AreEqual(diff,e.ProjectionHz(),1e-10);
                Assert::AreEqual(before+4,e.TrendSeconds(),0.04);
                if (diff > 0) {
                    for (int sec=659; sec<=2500; ++sec) feed(sec,2);
                    Assert::AreEqual(1800.0,e.TrendSeconds(),1.1);
                    Assert::AreEqual(diff,e.ProjectionHz(),1e-10);
                }
            }
        }

        TEST_METHOD(VerifiedOutagesDuringAcquisitionNeverSupplyCountdownEvidence)
        {
            Estimate e;
            Estimate::Contract c{};
            c.rateSource = 3;
            const double diff = 1.0/14400;
            for (int sec=0; sec<=630; ++sec) {
                if ((sec>120 && sec<134) || (sec>250 && sec<264)) {
                    e.Update(sec*1000,59.941,59.941,c);
                    continue;
                }
                auto s = EpsonPoint(sec,diff,(sec>=134)+(sec>=264));
                e.Update(sec*1000,s.hz,s.hz,c,false,&s);
                if (sec==136 || sec==266) Assert::IsTrue(e.UsingTrend());
                if (sec<=626) Assert::AreEqual(0.0,e.ProjectionHz());
            }
            Assert::AreEqual(602.0,e.TrendSeconds(),0.05);
            Assert::AreEqual(diff,e.ProjectionHz(),1e-10);
        }

        TEST_METHOD(ObserverRecoveryRejectsUnprovenClocksAndContradictoryFollowup)
        {
            Estimate baseline;
            Estimate::Contract c{};
            c.rateSource = 3;
            const double diff = 1.0/14400;
            for (int sec=0; sec<=626; ++sec) {
                auto s = EpsonPoint(sec,diff);
                baseline.Update(sec*1000,s.hz,s.hz,c,false,&s);
            }
            for (int fault=0; fault<=23; ++fault) {
                Estimate e=baseline;
                auto s=EpsonPoint(fault==0 ? 657 : 640,diff,1);
                switch (fault) {
                case 0: break; // >30 s
                case 1: s.counts.gaps=0; break;
                case 2: ++s.source; break;
                case 3: s.totalMs+=1.5; break;
                case 4: s.screen+=s.frequency/60; break;
                case 5: s.counts.lastPresent-=s.frequency/10; break;
                case 6: s.counts.intervals=s.counts.displayed+1; break;
                case 7: s.counts.displayed=1; break;
                case 8: ++s.counts.held; break;
                case 9: ++s.counts.repeated; break;
                case 10: ++s.counts.discarded; break;
                case 11: ++s.counts.dxgiHeld; break;
                case 12: ++s.counts.cutoff; break;
                case 13: ++s.revision; break;
                case 14: ++s.generation; break;
                case 15: ++s.chain; break;
                case 16: ++s.epoch; break;
                case 17: ++s.viewport; break;
                case 18: ++s.monitor; break;
                case 19: s.mode=4; break;
                case 20: s.counts.error=1; break;
                case 21: s.totalMs=std::numeric_limits<double>::quiet_NaN(); break;
                case 22: ++s.frequency; break;
                case 23: s.hz=60; break;
                }
                e.Update(657000,59.941,59.941,c,false,&s);
                Assert::IsFalse(e.UsingTrend());
                Assert::AreEqual(0.0,e.TrendSeconds());
            }
            for (int fault=0; fault<3; ++fault) {
                Estimate e=baseline;
                for (int sec=628; sec<=630; ++sec) {
                    auto s=EpsonPoint(sec,diff);
                    s.counts.gaps=1;
                    s.counts.intervals-=100; // Few measured intervals, but all sources shown.
                    if (sec==629 && fault==1) ++s.counts.held;
                    if (sec==629 && fault==2) ++s.source;
                    e.Update(sec*1000,s.hz,s.hz,c,false,&s);
                    if (sec<630) Assert::IsFalse(e.UsingTrend());
                }
                Assert::AreEqual(fault ? 0.0 : diff,e.ProjectionHz(),1e-10);
            }
        }

        TEST_METHOD(ObserverRetrySurvivesRepeatedTimeoutsAndResetsAfterHealth)
        {
            DisplayObserverRetry retry;
            for (unsigned delay : {1u,2u,4u,8u,16u,32u,32u,32u}) {
                retry.Health(1000,true);
                retry.Health(30000,true);
                Assert::AreEqual(delay,retry.BackoffSeconds());
            }
            retry.Health(1000,true);
            retry.Health(30000,false);
            retry.Health(33000,true);
            Assert::AreEqual(32u,retry.BackoffSeconds());
            for (unsigned session=0;session<8;++session) {
                retry.Health(1000,true);
                retry.Health(31000,true);
                Assert::AreEqual(1u,retry.BackoffSeconds());
            }
        }
        TEST_METHOD(ObserverGapsPreserveOnlyProvenClockContinuity)
        {
            Estimate::Contract c{};
            c.rateSource=3;
            for (double diff : {1.0/14400, -1.0/14400}) {
                Estimate baseline;
                for (int sec=0;sec<=780;++sec) {
                    auto s=Observation(sec,diff);
                    baseline.Update(sec*1000,60,60-diff,c,false,&s);
                }
                auto stale=Observation(781,diff);
                stale.counts.fresh=false;
                baseline.Update(781000,60,60-diff,c,false,&stale);
                Assert::AreEqual(0.0,baseline.ProjectionHz());
                for (int fault=0;fault<=13;++fault) {
                    auto e=baseline;
                    auto s=Observation(782,diff);
                    s.counts.gaps=4;
                    s.counts.intervals-=16;
                    switch (fault) {
                    case 1: ++s.counts.discarded; break;
                    case 2: ++s.counts.held; break;
                    case 3: ++s.counts.repeated; break;
                    case 4: ++s.counts.dxgiHeld; break;
                    case 5: ++s.source; break;
                    case 6: ++s.epoch; break;
                    case 7: s.totalMs+=1.5; break;
                    case 8: s.screen+=s.frequency/60; break;
                    case 9: ++s.monitor; break;
                    case 10: s.counts.intervals-=60; break;
                    case 11: ++s.counts.cutoff; break;
                    case 12: s.screen+=2*s.frequency; break;
                    case 13: s.mode=4; break;
                    }
                    e.Update(782000,60,60-diff,c,false,&s);
                    Assert::AreEqual(fault ? 0.0 : diff,e.ProjectionHz(),1e-10);
                }
            }
        }
        TEST_METHOD(ObserverCatchupRequiresMatchingPresentAndScreenProgress)
        {
            Estimate::Contract c{};
            c.rateSource=3;
            Estimate baseline;
            constexpr double diff=1.0/14400;
            for (int sec=0;sec<=700;++sec) {
                auto s=Observation(sec,diff);
                s.counts.lastPresent=s.screen-480000;
                baseline.Update(sec*1000,60,60-diff,c,false,&s);
            }
            baseline.Update(704000,60,60-diff,c);
            Assert::AreEqual(0.0,baseline.ProjectionHz());
            for (int fault=0;fault<=5;++fault) {
                auto e=baseline;
                auto s=Observation(fault==5?711:708,diff);
                s.counts.lastPresent=s.screen-480000;
                if (fault==1) s.counts.lastPresent=0;
                if (fault==2) s.counts.lastPresent-=s.frequency/10;
                if (fault==3) ++s.counts.held;
                if (fault==4) ++s.source;
                e.Update(fault==5?711000:708000,60,60-diff,c,false,&s);
                Assert::AreEqual(fault ? 0.0 : diff,e.ProjectionHz(),1e-10);
            }
        }
        TEST_METHOD(EpsonTrendRejectsJumpsAndUsesExistingEstimateDuringReacquisition)
        {
            Estimate::Contract c{};
            c.rateSource=3;
            for(int fault=0;fault<=20;++fault) {
                Estimate e;
                for(int sec=0;sec<=180;++sec) {
                    auto s=Observation(sec,0.0000729);
                    s.totalMs+=0.012*std::sin(2.0*sec);
                    e.Update(sec*1000,60,59.999,c,false,&s);
                }
                Assert::IsTrue(e.UsingTrend());
                Assert::AreEqual(0.0000729,e.EstimatedDifferenceHz(),0.000003);
                auto s=Observation(181,0.0000729);
                switch(fault) {
                case 0: s.totalMs+=16.68; break;
                case 1: ++s.source; break;
                case 2: ++s.counts.held; break;
                case 3: ++s.counts.repeated; break;
                case 4: ++s.counts.discarded; break;
                case 5: ++s.counts.gaps; break;
                case 6: ++s.counts.cutoff; break;
                case 7: ++s.revision; break;
                case 8: ++s.generation; break;
                case 9: ++s.chain; break;
                case 10: ++s.epoch; break;
                case 11: ++s.viewport; break;
                case 12: ++s.monitor; break;
                case 13: s.mode=4; break;
                case 14: s.counts.fresh=false; break;
                case 15: s.counts.error=1; break;
                case 16: s.screen-=5*s.frequency; break;
                case 17: s.screen+=5*s.frequency; break;
                case 18: s.hz=60000.0/1001; break;
                case 19: s.totalMs=std::numeric_limits<double>::quiet_NaN(); break;
                case 20: break;
                }
                e.Update(181000,60,59.999,c,false,fault==20?nullptr:&s);
                Assert::IsFalse(e.UsingTrend());
                Assert::AreEqual(L"Drop every 16m40s",e.Text().c_str());
            }
        }
        static ObservedVideoDelayV1 LgSample(uint64_t n)
        {
            constexpr double display=59.9506, capture=59.94102;
            auto s=Observation(0,0,display);
            s.screen+=std::llround(double(n)*s.frequency/display);
            s.counts.firstPresent=100;
            s.counts.lastPresent=s.screen-400000;
            s.source=600+n;
            s.counts.displayed=s.source;
            s.counts.intervals=s.source-1;
            s.totalMs=180.0+1000.0*n*(1.0/display-1.0/capture);
            return s;
        }
        static Estimate::Contract LgContract()
        {
            Estimate::Contract c{};
            c.monitor=L"LG"; c.signalGeneration=1; c.rateSource=3;
            c.captureNominalHz=59.94102; c.displayNominalHz=59.9506;
            return c;
        }
        static Estimate LgHistory(int seconds)
        {
            Estimate e;
            const auto c=LgContract();
            for (int n=0;n<=seconds;++n) {
                const auto s=LgSample(n*60);
                e.Update(n*1000,59.94102,s.hz,c,false,&s);
            }
            return e;
        }
        TEST_METHOD(TrendReadContinuesAfterOneMissAcross120And121Refreshes)
        {
            const auto c=LgContract();
            for (int sec : {50,90,620}) {
                const auto base=LgHistory(sec);
                for (int frames : {120,121,180}) {
                    auto e=base;
                    const auto before=e.TrendSeconds();
                    const auto prior=LgSample(sec*60);
                    e.Update((sec+1)*1000,59.94102,prior.hz,c);
                    Assert::IsTrue(e.MissedReads()==1 && !e.RecoveringTrend() && !e.UsingTrend());
                    Assert::AreEqual(before,e.TrendSeconds());
                    // A duplicate sample on redraw contributes no evidence.
                    e.Update((sec+1)*1000+10,59.94102,prior.hz,c,false,&prior);
                    Assert::IsTrue(e.MissedReads()==1 && !e.UsingTrend());
                    auto next=LgSample(sec*60+frames);
                    e.Update((sec+2)*1000,59.94102,next.hz,c,false,&next);
                    Assert::IsTrue(!e.RecoveringTrend() && !e.MissedReads());
                    Assert::IsTrue(e.UsingTrend()==(sec>=60));
                    Assert::AreEqual(before+double(next.screen-prior.screen)/next.frequency,e.TrendSeconds(),1e-8);
                    if (sec>=60) Assert::AreEqual(59.94102-59.9506,e.EstimatedDifferenceHz(),1e-7);
                    if (sec>=620) Assert::IsTrue(e.ProjectionHz()<0);
                }
            }
        }

        TEST_METHOD(TrendReadRequiresMatchingClocksCountersAndIdentityAndReportsReason)
        {
            const auto base=LgHistory(90);
            const auto c=LgContract();
            for (int fault=0;fault<19;++fault) {
                auto e=base;
                auto s=LgSample(5400+121);
                e.Update(91000,59.94102,s.hz,c);
                const char* reason=nullptr;
                switch(fault) {
                case 0: ++s.counts.held; reason="held_refresh"; break;
                case 1: ++s.counts.repeated; reason="repeated_present"; break;
                case 2: ++s.counts.discarded; reason="discarded_present"; break;
                case 3: ++s.counts.gaps; reason="observer_gap"; break;
                case 4: --s.counts.intervals; reason="interval_count"; break;
                case 5: ++s.source; reason="source_display_mismatch"; break;
                case 6: ++s.counts.dxgiHeld; reason="dxgi_hold"; break;
                case 7: ++s.counts.firstPresent; reason="present_origin"; break;
                case 8: s.counts.lastPresent=0; reason="present_progress"; break;
                case 9: s.counts.lastPresent+=s.frequency/20; reason="present_elapsed"; break;
                case 10: ++s.revision; reason="output_revision"; break;
                case 11: ++s.epoch; reason="output_epoch"; break;
                case 12: s.mode=4; reason="present_mode"; break;
                case 13: s.totalMs+=1.8; reason="delay_change"; break;
                case 14: s.screen+=s.frequency/60; reason="capture_elapsed"; break;
                case 15: s=LgSample(6001); reason="sample_span"; break;
                case 16: ++s.counts.cutoff; reason="counter_cutoff"; break;
                case 17: ++s.counts.error; reason="observer_error"; break;
                case 18: s.screen+=36000; s.counts.lastPresent+=36000;
                         s.totalMs+=0.6; reason="screen_elapsed"; break;
                }
                e.Update(92000,59.94102,s.hz,c,false,&s);
                Assert::IsTrue(e.RecoveringTrend() && !e.UsingTrend());
                Assert::AreEqual(reason,e.PauseReason());
                Assert::AreEqual(base.TrendSeconds(),e.TrendSeconds());
            }
        }
        TEST_METHOD(TrendReadKeepsScenePauseAndItsReasonUntilRevalidated)
        {
            auto e=LgHistory(90);
            const auto c=LgContract();
            const auto before=e.TrendSeconds();
            e.Update(91000,59.94102,59.9506,c);
            e.PauseRenderer("planned_repeat");
            for (int n=0;n<=3;++n) {
                auto s=LgSample(5521+60*n);
                ++s.counts.repeated; ++s.counts.intervals; ++s.counts.displayed;
                s.screen+=166804; s.counts.lastPresent+=166804; s.totalMs+=16.6804;
                e.Update((92+n)*1000,59.94102,s.hz,c,false,&s);
                Assert::IsTrue(e.RecoveringTrend()==(n<3));
                Assert::AreEqual("planned_repeat",e.PauseReason());
                Assert::AreEqual(before,e.TrendSeconds());
            }
            Assert::IsTrue(!e.MissedReads() && e.UsingTrend());
        }

        TEST_METHOD(MissedReadCanResumeOnlyWithContinuousFreshEvidence)
        {
            Estimate::Contract c{};
            c.rateSource=3;
            for (int fault=0; fault<6; ++fault) {
                Estimate e;
                auto s=Observation(0,0.00007);
                for (int sec=0;sec<=70;++sec) {
                    s=Observation(sec,0.00007);
                    e.Update(sec*1000,60,59.999,c,false,&s);
                }
                Assert::IsTrue(e.UsingTrend());
                e.Update(71000,60,59.999,c);
                Assert::IsFalse(e.UsingTrend());
                e.Update(71001,60,59.999,c,false,&s);
                Assert::IsFalse(e.UsingTrend());
                auto next=Observation(fault==1 ? 75 : 72,0.00007);
                if (fault==2) ++next.counts.discarded;
                if (fault==3) ++next.counts.cutoff;
                if (fault==4) next.screen=s.screen;
                if (fault==5) {
                    next.source=s.source;
                    next.counts.displayed=s.counts.displayed;
                }
                e.Update(fault==1 ? 75000 : 72000,60,59.999,c,false,&next);
                Assert::IsTrue(e.UsingTrend()==(fault==0));
            }
        }
        TEST_METHOD(NoiseOrNonVpRatesNeverOverrideFallback)
        {
            for(int k=0;k<5;++k) {
                Estimate e;
                Estimate::Contract c{};
                c.rateSource=k==1 ? 2 : 3;
                if(k==2) c.overrideHz=60.0;
                for(int sec=0;sec<=180;++sec) {
                    auto s=Observation(sec, k==0 ? 0 : 0.00008);
                    if (!k) s.totalMs+=sec%2 ? 0.02 : -0.02;
                    e.Update(sec*1000,k==3?24:60,59.999,c,false,k==4?nullptr:&s);
                }
                Assert::IsFalse(e.UsingTrend());
            }
        }
        TEST_METHOD(ValidatedStartupFeedsEstimateBeforeScenePhaseIsReady)
        {
            DisplayRefreshRateInput input;
            input.candidateRateHz = 59.9508;
            input.rawWaitRateHz = 59.9508;
            input.nominalRateHz = 59.951;
            input.minimumWaitIntervalMs = 16.5;
            input.maximumWaitIntervalMs = 16.9;
            input.rawWaitIntervals = 120;
            input.compensatedIntervals = 120;
            input.fresh = true;
            const auto phase = EvaluateDisplayRefreshRate(input);
            input.startupObservationSeconds = 2.0;
            const auto startup = EvaluateDisplayRefreshRate(input);
            Assert::AreEqual(0.0, phase.selectedRateHz);
            Assert::IsTrue(startup.startupValidated);
            const double rate = Estimate::SelectPhysicalDisplayRate(phase, {}, startup);
            Assert::AreEqual(59.9508, rate, 1e-9);
            Estimate estimate;
            for (uint64_t ms = 0; ms <= 30000; ms += 1000)
                estimate.Update(ms, 59.941078, rate, {});
            Assert::AreEqual(L"Repeat every 1m43s", estimate.Text(true).c_str());
        }
        TEST_METHOD(UnvalidatedOrStaleStartupCannotFeedTheEstimate)
        {
            DisplayRefreshRateInput input;
            input.candidateRateHz = 59.95;
            input.rawWaitRateHz = 59.95;
            input.nominalRateHz = 59.951;
            input.minimumWaitIntervalMs = 16.5;
            input.maximumWaitIntervalMs = 16.9;
            input.rawWaitIntervals = 120;
            input.compensatedIntervals = 120;
            input.startupObservationSeconds = 2.0;
            input.fresh = false;
            const auto stale = EvaluateDisplayRefreshRate(input);
            Assert::AreEqual(0.0, Estimate::SelectPhysicalDisplayRate({}, {}, stale));
            input.fresh = true;
            input.candidateRateHz = 119.9;
            const auto rejected = EvaluateDisplayRefreshRate(input);
            Assert::AreEqual(0.0, Estimate::SelectPhysicalDisplayRate({}, {}, rejected));
        }
        TEST_METHOD(ResetWaitPreservesEstablishedEstimateButInactiveInputClearsIt)
        {
            Estimate estimate;
            estimate.Update(0, 0.0, 0.0, {}, true);
            Assert::AreEqual(L"Warming", estimate.Text(true).c_str());
            Feed(estimate, 1000, 31000, 0.001);
            Assert::AreEqual(L"Drop every 16m40s", estimate.Text(true).c_str());
            estimate.Update(32000, 24.001, 0.0, {}, true);
            Assert::AreEqual(L"Drop every 16m40s", estimate.Text(true).c_str());
            Assert::AreEqual(30.0, estimate.EvidenceSeconds());
            Assert::IsTrue(estimate.HoldingMeasurements());
            estimate.Update(33000, 0.0, 0.0, {}, false);
            Assert::AreEqual(L"Unavailable", estimate.Text(true).c_str());
        }
        TEST_METHOD(DisabledWarmupPublishesFirstPairAndKeepsRollingAverage)
        {
            Estimate estimate;
            estimate.Update(0, 24.001, 24.0, {});
            Assert::AreEqual(L"Drop every 16m40s", estimate.Text(false).c_str());
            Assert::AreEqual(L"Warming", estimate.Text(true).c_str());
            estimate.Update(1000, 24.003, 24.0, {});
            estimate.Update(2000, 23.999, 24.0, {});
            Assert::AreEqual(0.001, estimate.MeanDifferenceHz(), 1e-12);
            Assert::AreEqual(L"Drop every 16m40s", estimate.Text(false).c_str());
            estimate.Reset();
            Assert::AreEqual(L"Unavailable", estimate.Text(false).c_str());
        }
        TEST_METHOD(DisabledWarmupUsesFreshNumbersAndPreservesRejectedRates)
        {
            DisplayRefreshRateInput input;
            input.candidateRateHz = input.rawWaitRateHz = input.nominalRateHz = 60.0;
            input.minimumWaitIntervalMs = input.maximumWaitIntervalMs = 1000.0 / 60.0;
            input.rawWaitIntervals = input.compensatedIntervals = 20;
            input.fresh = true;
            Assert::AreEqual(60.0, OsdTimingPolicy::DisplayRate(input, false));
            Assert::AreEqual(0.0, OsdTimingPolicy::DisplayRate(input, true));
            input.fresh = false;
            Assert::AreEqual(0.0, OsdTimingPolicy::DisplayRate(input, false));
            input.fresh = true;
            input.candidateRateHz = 120.0;
            Assert::AreEqual(0.0, OsdTimingPolicy::DisplayRate(input, false));
            Assert::AreEqual(L"Measuring", OsdTimingPolicy::Status(L"Warming", false).c_str());
            Assert::AreEqual(L"Warming", OsdTimingPolicy::Status(L"Warming", true).c_str());
        }
        TEST_METHOD(ResetPauseNeverAddsSyntheticEvidenceAndResumesSmoothing)
        {
            Estimate estimate;
            Feed(estimate, 0, 30000, 0.001);
            for (uint64_t ms = 31000; ms <= 90000; ms += 1000)
                estimate.Update(ms, 0.0, 0.0, {}, true);
            Assert::AreEqual(L"Drop every 16m40s", estimate.Text(true).c_str());
            Assert::AreEqual(30.0, estimate.EvidenceSeconds());
            estimate.Update(91000, 24.003, 24.0, {});
            Assert::IsFalse(estimate.HoldingMeasurements());
            Assert::AreEqual(30.0, estimate.EvidenceSeconds());
            Assert::AreEqual(0.001, estimate.MeanDifferenceHz(), 1e-12);
            estimate.Update(92000, 24.003, 24.0, {});
            Assert::AreEqual(31.0, estimate.EvidenceSeconds());
            Assert::AreEqual(0.033 / 31.0, estimate.MeanDifferenceHz(), 1e-12);
            estimate.Reset(); // Renderer restart creates a new session.
            Assert::AreEqual(L"Unavailable", estimate.Text(false).c_str());
        }
        TEST_METHOD(RealContractChangeWhileWaitingCannotKeepOldEstimate)
        {
            Estimate estimate;
            Estimate::Contract contract;
            contract.captureNominalHz = 24.0;
            Feed(estimate, 0, 30000, 0.001, contract);
            contract.captureNominalHz = 60.0;
            estimate.Update(31000, 0.0, 0.0, contract, true);
            Assert::AreEqual(L"Unavailable", estimate.Text(false).c_str());
            Assert::AreEqual(0.0, estimate.EvidenceSeconds());
        }
        TEST_METHOD(FrameBudgetSurvivesMeasuredRateResetUsingKnownInputRate)
        {
            Assert::AreEqual(59.941, OsdTimingPolicy::FrameBudgetRate(59.941, 59.94));
            Assert::AreEqual(59.94, OsdTimingPolicy::FrameBudgetRate(0.0, 59.94));
            Assert::AreEqual(23.976, OsdTimingPolicy::FrameBudgetRate(
                std::numeric_limits<double>::quiet_NaN(), 23.976));
            Assert::AreEqual(0.0, OsdTimingPolicy::FrameBudgetRate(0.0, 0.0));
            Assert::AreEqual(0.0, OsdTimingPolicy::FrameBudgetRate(600.0, 1.0));
        }
        TEST_METHOD(RenderLoadUsesActualTemporalCadenceNotMonitorOrSourceAlone)
        {
            Assert::AreEqual(60.0, OsdTimingPolicy::RenderBudgetRate(24.0, 24.0, 60.0));
            Assert::AreEqual(48.0, OsdTimingPolicy::RenderBudgetRate(24.0, 24.0, 48.0));
            Assert::AreEqual(30.0, OsdTimingPolicy::RenderBudgetRate(30.0, 30.0, 30.0));
            Assert::AreEqual(24.0, OsdTimingPolicy::RenderBudgetRate(24.0, 24.0, 0.0));
            Assert::AreEqual(23.976, OsdTimingPolicy::RenderBudgetRate(0.0, 23.976,
                std::numeric_limits<double>::quiet_NaN()));
            Assert::AreEqual(24.0, OsdTimingPolicy::RenderBudgetRate(24.0, 24.0, 600.0));
            Assert::AreEqual(0.0, OsdTimingPolicy::RenderBudgetRate(0.0, 0.0, 0.0));
        }
        TEST_METHOD(SmoothMotionKeepsSourceAndOutputIntervalsSeparate)
        {
            const double nominalSourceHz = 24000.0 / 1001.0;
            const double outputHz = OsdTimingPolicy::RenderBudgetRate(
                nominalSourceHz, nominalSourceHz, 75.0);
            Assert::AreEqual(13.3333333333333, 1000.0 / outputHz, 1e-9);
            const double measuredSourceHz = OsdTimingPolicy::FrameBudgetRate(
                nominalSourceHz, 24.0);
            Assert::AreEqual(41.7083333333333, 1000.0 / measuredSourceHz, 1e-9);
            const double fallbackSourceHz = OsdTimingPolicy::FrameBudgetRate(
                0.0, nominalSourceHz);
            Assert::AreEqual(measuredSourceHz, fallbackSourceHz, 1e-9);
            // A known output rate cannot invent an unavailable input interval.
            Assert::AreEqual(0.0, OsdTimingPolicy::FrameBudgetRate(0.0, 0.0));
            Assert::AreEqual(75.0, OsdTimingPolicy::RenderBudgetRate(0.0, 0.0, 75.0));
        }
        TEST_METHOD(FormatsRequestedIntervalsAndRoundingBoundaries)
        {
            Assert::AreEqual(L"1h5m30s", Estimate::FormatInterval(3930.0).c_str());
            Assert::AreEqual(L"48m5s", Estimate::FormatInterval(2885.0).c_str());
            Assert::AreEqual(L"1h0m0s", Estimate::FormatInterval(3599.9).c_str());
            Assert::AreEqual(L"<1s", Estimate::FormatInterval(0.5).c_str());
        }
        TEST_METHOD(PublishesDropAndRepeatAfterInitialEvidence)
        {
            Estimate estimate;
            Feed(estimate, 0, 29000, 1.0 / 3930.0);
            Assert::AreEqual(L"Warming", estimate.Text(true).c_str());
            Feed(estimate, 30000, 30000, 1.0 / 3930.0);
            Assert::AreEqual(L"Drop every 1h5m30s", estimate.Text(true).c_str());
            estimate.Reset();
            Feed(estimate, 0, 30000, -1.0 / 2885.0);
            Assert::AreEqual(L"Repeat every 48m5s", estimate.Text(true).c_str());
        }
        TEST_METHOD(AveragesSignedDifferenceBeforeReciprocalAndAgesOutOldRate)
        {
            Estimate estimate;
            Feed(estimate, 0, 90000, 0.002);
            Feed(estimate, 91000, 180000, -0.001);
            Assert::AreEqual(0.0005, estimate.MeanDifferenceHz(), 1e-12);
            Assert::AreEqual(L"Drop every 33m20s", estimate.Text(true).c_str());
            Feed(estimate, 181000, 270000, -0.001);
            Assert::AreEqual(180.0, estimate.EvidenceSeconds(), 1e-9);
            Assert::AreEqual(L"Repeat every 16m40s", estimate.Text(true).c_str());
        }
        TEST_METHOD(ModeOnlySamplesCannotEstablishDelayOrDrift)
        {
            Estimate e;
            Estimate::Contract c{};
            c.rateSource=3;
            SettledVideoDelay action;
            action.Arm(1);
            for (int sec=0;sec<=90;++sec) {
                auto s=Observation(sec,0.00007);
                s.totalMs=0;
                Assert::AreEqual(0,action.Observe(s));
                e.Update(sec*1000,60,59.999,c,false,&s);
            }
            Assert::IsTrue(action.Pending());
            Assert::IsFalse(e.UsingTrend());
            Assert::AreEqual(0.0,e.TrendSeconds());
            Assert::AreEqual(90.0,e.EvidenceSeconds());
        }
        TEST_METHOD(ComposedVpKeepsTenMinutesOfRatesAcrossFlipChanges)
        {
            Estimate e;
            Estimate::Contract c{};
            c.rateSource=3;
            for (int sec=0;sec<=900;++sec) {
                auto s=Observation(sec,0.00007,24);
                s.mode=sec<=300 ? 3 : 4;
                e.Update(sec*1000,24+(sec<=300 ? 0.002 : -0.001),24,c,false,&s);
                if (sec==300) Assert::IsTrue(e.UsingTrend());
                if (sec==301) Assert::IsFalse(e.UsingTrend());
                if (sec==600) {
                    Assert::AreEqual(600.0,e.EvidenceSeconds());
                    Assert::AreEqual(0.0005,e.MeanDifferenceHz(),1e-12);
                }
            }
            Assert::AreEqual(600.0,e.EvidenceSeconds());
            Assert::AreEqual(L"Repeat every 16m40s",e.Text().c_str());
            c.monitor=L"new-output";
            e.Update(901000,24,24,c);
            Assert::AreEqual(0.0,e.EvidenceSeconds());
        }
        TEST_METHOD(WeightsElapsedTimeRatherThanUiRefreshCount)
        {
            Estimate estimate;
            estimate.Update(0, 24.001, 24.0, {});
            estimate.Update(1000, 24.001, 24.0, {});
            for (uint64_t ms = 1001; ms < 2000; ++ms)
                estimate.Update(ms, 24.5, 24.0, {});
            estimate.Update(4000, 24.003, 24.0, {});
            Assert::AreEqual(0.0025, estimate.MeanDifferenceHz(), 1e-12);
        }
        TEST_METHOD(ResyncAndContractChangesDiscardOldEvidence)
        {
            Estimate estimate;
            Estimate::Contract contract;
            contract.displayNominalHz = 24.0;
            Feed(estimate, 0, 180000, 0.001, contract);
            estimate.Reset(); // HDMI loss or resync, even at the same rate.
            Feed(estimate, 181000, 210000, -0.001, contract);
            Assert::AreEqual(L"Warming", estimate.Text(true).c_str());
            Feed(estimate, 211000, 211000, -0.001, contract);
            Assert::AreEqual(L"Repeat every 16m40s", estimate.Text(true).c_str());
            contract.displayNominalHz = 24000.0 / 1001.0;
            Feed(estimate, 212000, 212000, -0.001, contract);
            Assert::AreEqual(0.0, estimate.EvidenceSeconds());
            Feed(estimate, 213000, 242000, -0.001, contract);
            contract.monitor = L"other monitor";
            Feed(estimate, 243000, 243000, 0.001, contract);
            Assert::AreEqual(L"Warming", estimate.Text(true).c_str());
            contract.overrideHz = 23.9761;
            Feed(estimate, 244000, 244000, 0.001, contract);
            Assert::AreEqual(0.0, estimate.EvidenceSeconds());
        }
        TEST_METHOD(InvalidInputClearsEstimateButSameContractTimingGapRetainsIt)
        {
            Estimate estimate;
            Feed(estimate, 0, 30000, 0.001);
            estimate.Update(31000, 0.0, 24.0, {});
            Assert::AreEqual(L"Unavailable", estimate.Text(true).c_str());
            Feed(estimate, 32000, 62000, 0.001);
            estimate.Update(63000, std::numeric_limits<double>::quiet_NaN(), 24.0, {});
            Assert::AreEqual(L"Unavailable", estimate.Text(true).c_str());
            Feed(estimate, 64000, 94000, 0.001);
            estimate.Update(100000, 24.001, 24.0, {});
            Assert::AreEqual(L"Drop every 16m40s", estimate.Text(true).c_str());
            estimate.Update(99000, 24.001, 24.0, {});
            Assert::AreEqual(0.0, estimate.EvidenceSeconds());
        }
        TEST_METHOD(IntervalsBeyondTwoDaysKeepDirectionForBothDirections)
        {
            Estimate estimate;
            Feed(estimate, 0, 30000, 1.0 / 172801.0);
            Assert::AreEqual(L"Drop interval >48h", estimate.Text(true).c_str());
            estimate.Reset();
            Feed(estimate, 0, 30000, -1.0 / 172801.0);
            Assert::AreEqual(L"Repeat interval >48h", estimate.Text(true).c_str());
            estimate.Reset();
            Feed(estimate, 0, 30000, 1.0 / 172799.0);
            Assert::AreEqual(L"Drop every 47h59m59s", estimate.Text(true).c_str());
            estimate.Reset();
            Feed(estimate, 0, 30000, 1.0 / 172800.0);
            Assert::AreEqual(L"Drop every 48h0m0s", estimate.Text(true).c_str());
            estimate.Reset();
            Feed(estimate, 0, 30000, -1.0 / 90000.0);
            Assert::AreEqual(L"Repeat every 25h0m0s", estimate.Text(true).c_str());
        }
        TEST_METHOD(MatchedRatesDoNotInventADropOrRepeat)
        {
            Estimate estimate;
            Feed(estimate, 0, 180000, 0.0);
            Assert::AreEqual(L"No drift measured", estimate.Text(true).c_str());
        }
    };
}
