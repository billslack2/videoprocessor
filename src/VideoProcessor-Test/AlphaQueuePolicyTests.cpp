#include "pch.h"
#include "CppUnitTest.h"

#include <vprenderer/AlphaQueuePolicy.h>
#include <vprenderer/RefillPhase.h>
#include <vprenderer/PassiveDisplayStatistics.h>
#include <vprenderer/PlaybackPreparation.h>
#include <PresentationRates.h>
#include <vprenderer/DxgiFlipQueue.h>
#include <vprenderer/D3D11PlanarStage.h>
#include <vprenderer/EarlyHdrReadback.h>
#include <vprenderer/FrameQueueSignal.h>
#include <thread>
#include <vprenderer/AlphaRecoveryHistory.h>
#include <vprenderer/DisplayVsyncClock.h>
#include <vprenderer/AlphaConversionTimingWindow.h>

#include <limits>
#include <deque>

#pragma comment(lib,"d3d11.lib")

using namespace Microsoft::VisualStudio::CppUnitTestFramework;

namespace Tests
{
	TEST_CLASS(AlphaQueuePolicyTests)
	{
	public:
        TEST_METHOD(NativeHistoryUploadsRequireMatchedFilmAndRetainablePlanes)
        {
            using Stage=D3D11PlanarStage;
            const double hz=60000./1001;
            Assert::IsTrue(Stage::NativeHistoryEligible(true,true,true,hz,59.941));
            Assert::IsTrue(Stage::NativeHistoryEligible(true,true,true,60.,60.));
            Assert::IsFalse(Stage::NativeHistoryEligible(false,true,true,hz,hz));
            Assert::IsFalse(Stage::NativeHistoryEligible(true,false,true,hz,hz));
            Assert::IsFalse(Stage::NativeHistoryEligible(true,true,false,hz,hz));
            Assert::IsFalse(Stage::NativeHistoryEligible(true,true,true,hz,60.));
            Assert::IsFalse(Stage::NativeHistoryEligible(true,true,true,24.,hz));
            Assert::IsFalse(Stage::NativeHistoryEligible(true,true,true,0.,0.));
            Assert::IsFalse(Stage::SupportsHistoryViews(nullptr));
        }

        TEST_METHOD(RefillSameDisplayEdgeDespiteDifferentFirstDrawCosts)
        {
            // Two identical phase observations with a 1 ms margin on either
            // side of a refresh used to settle one frame apart.
            constexpr int64_t start=10000000, ticks=2400000, period=100000;
            for(int offset : {26000,27000,28000,45000,63000}) {
                RefillPhase::Clock c{start-period+offset,ticks,24,2,5,4,3};
                const auto p=RefillPhase::Schedule(c,start,start+4*period);
                Assert::IsTrue(p && p.release>start+4*period && p.release<start+5*period);
                Assert::IsTrue(p.target==start+5*period+offset);
                for(int cost : {offset-2400,offset+2400}) {
                    Assert::IsTrue(p.release+cost>p.target-period && p.release+cost<p.target);
                }
            }
        }

        TEST_METHOD(RefillDeadlineUsesOnlyOriginalCaptureWait)
        {
            for (double hz : {24000.0/1001,24.,60000.0/1001,60.}) {
                constexpr int64_t ticks=10000000, start=20000000;
                const double period=ticks/hz;
                for(size_t reserve : {2u,3u,4u,5u}) {
                    const auto now=start+std::llround(period*(reserve+1));
                    const auto limit=start+std::llround(period*(reserve+2));
                    unsigned opens=0;
                    for (int j=0;j<1000;++j) {
                        const auto edge=start-std::llround((1.-j/1000.)*period);
                        RefillPhase::Clock c{edge,ticks,hz,2,5,4,reserve};
                        const auto p=RefillPhase::Schedule(c,start,now);
                        if(!p) continue;
                        ++opens;
                        Assert::IsTrue(p.release>=now && p.release<=limit);
                        Assert::IsTrue(std::abs((p.target-p.release)/period-0.875)<0.0001);
                        Assert::IsTrue(std::abs((p.target-edge)/period-std::round((p.target-edge)/period))<0.0001);
                    }
                    Assert::IsTrue(opens>=740 && opens<=760);
                }
            }
        }

        TEST_METHOD(RefillNeverBorrowsStaleOrUnsupportedClocks)
        {
            RefillPhase::Clock c{9999000,2400000,24,2,5,4,3};
            for(double hz : {0.,25.,30.,50.,120.,std::numeric_limits<double>::quiet_NaN()}) {
                c.hz=hz;
                Assert::IsFalse(bool(RefillPhase::Schedule(c,10000000,10400000)));
            }
            c.hz=24;
            Assert::IsFalse(bool(RefillPhase::Schedule(c,0,10400000)));
            Assert::IsFalse(bool(RefillPhase::Schedule(c,10000000,10501000)));
            Assert::IsFalse(bool(RefillPhase::Schedule(c,10000000,10200000)));
            c.screen=9000000;
            Assert::IsFalse(bool(RefillPhase::Schedule(c,10000000,10400000)));
            // The real observer can publish a batch 300 ms behind the
            // renderer. Bind it at the new queue, still within 500 ms.
            PassiveDisplayStatistics::DisplayDelay d{};
            d.generation=1; d.epoch=3; d.revision=4; d.viewport=4; d.chain=7;
            d.mode=3; d.phaseSince=8000000; d.screen=9678000;
            c.screen=0; c.frequency=0;
            const auto bind=[&] {return RefillPhase::Bind(c,d,2400000,10400000,3,7);};
            ++d.viewport; Assert::IsFalse(bind()); --d.viewport;
            ++d.generation; Assert::IsFalse(bind()); --d.generation;
            ++d.revision; Assert::IsFalse(bind()); --d.revision;
            ++d.chain; Assert::IsFalse(bind()); --d.chain;
            ++d.epoch; Assert::IsFalse(bind()); --d.epoch;
            ++d.mode; Assert::IsFalse(bind()); --d.mode;
            d.phaseSince=9600000; Assert::IsFalse(bind()); d.phaseSince=8000000;
            d.screen=9199999; Assert::IsFalse(bind()); d.screen=9678000;
            Assert::IsTrue(bind() && bool(RefillPhase::Schedule(c,10000000,10400000)));
            c.screen=10400001;
            Assert::IsFalse(bool(RefillPhase::Schedule(c,10000000,10400000)));
        }

        TEST_METHOD(RefillAndKeepChooseTheSameRefresh)
        {
            using RefillPhase::Outside;
            Assert::IsTrue(Outside(258.98,125.695,3,23.976));
            // Same Disney+ menu lock with a presentation-slot wait. All
            // four sources remained buffered after dequeue in both runs.
            Assert::IsTrue(Outside(122.256,72.325,4,59.941));
            Assert::IsFalse(Outside(106.583,66.910,4,59.941));
            Assert::IsFalse(Outside(122.256,84.0,4,59.941));
            Assert::IsFalse(Outside(98.0,72.325,4,59.941));
            Assert::IsFalse(Outside(230.121,125.457,3,23.976));
            Assert::IsFalse(Outside(258.98,80,3,23.976));
            Assert::IsFalse(Outside(258.98,125.695,3,25));
            for(double hz : {23.976,24.,59.94,60.}) {
                const auto period=10000000.0/hz;
                const int64_t start=10000000;
                for(int n=0;n<1000;++n) {
                    RefillPhase::Clock c{start-std::llround(period*(1.-n/1000.)),10000000,hz,2,5,4,3};
                    const auto p=RefillPhase::Schedule(c,start,start+std::llround(period*4));
                    if(!p) continue;
                    const auto elapsed=(p.target-start)/10000.0;
                    const auto ms=period/10000;
                    Assert::IsFalse(Outside(elapsed,3*ms,3,hz));
                    if(n>170) Assert::IsTrue(Outside(elapsed+ms,3*ms,3,hz));
                    Assert::IsTrue(Outside(elapsed-ms,3*ms,3,hz));
                }
            }
        }

        TEST_METHOD(RefillDoesNotDoubleCorrectWhileSlotsAreFilling)
        {
            // Sources 72 and 73 caught their scheduled Epson refreshes.
            // The old age threshold alone retired 74 at 177.496 ms.
            const auto hz=24000.0/1001;
            RefillPhase::Clock c{2622178493380,10000000,hz,2,3,1,3};
            RefillPhase::Plan p{2622181894340,2622182246490};
            Assert::IsTrue(AlphaQueuePolicy::ShouldRecoverBacklog(5,3,177.496,31.054,hz));
            using RefillPhase::TransferringOnTime;
            const int64_t now=2622182484000;
            Assert::IsTrue(TransferringOnTime(c,p,72,73,3,5,now));
            Assert::IsFalse(TransferringOnTime(c,p,72,73,0,5,now));
            Assert::IsFalse(TransferringOnTime(c,p,72,73,3,6,now));
            Assert::IsFalse(TransferringOnTime(c,p,72,73,3,5,now+200000));
            Assert::IsFalse(TransferringOnTime(c,{},72,73,3,5,now));
            Assert::IsFalse(TransferringOnTime(c,p,72,77,3,5,now));
        }

        TEST_METHOD(RefillVerificationCannotExtendOrCrossTheStartup)
        {
            RefillPhase::Verification v;
            v.Begin(1000,1100,4,7);
            Assert::IsFalse(v.Take(2099,4,7));
            Assert::IsTrue(v.Take(2100,4,7));
            Assert::IsFalse(v.Take(2100,4,7));
            v.Restarted(2100);
            Assert::IsTrue(v.Take(3100,4,7) && v.CanCorrect(3100));
            v.Restarted(3100);
            Assert::IsTrue(v.Take(4100,4,7));
            Assert::IsFalse(v.CanCorrect(4100));
            Assert::IsTrue(v.Attempts()==2);
            v.Begin(1000,1800,4,7);
            Assert::IsFalse(v.Take(2800,5,7) || v.Take(2900,4,7));
            v.Begin(1000,1800,4,7);
            Assert::IsFalse(v.Take(2800,4,8) || v.Take(2900,4,7));
            // Even a late ordinary admission gets an observation, but a
            // late callback must never authorize another interruption.
            v.Begin(1000,6000,4,7);
            Assert::IsTrue(v.Take(7000,4,7));
            Assert::IsFalse(v.CanCorrect(7000) || v.Take(9000,4,7));
            v.Begin(1000,4100,4,7);
            Assert::IsTrue(v.CanCorrect(5499));
            Assert::IsFalse(v.CanCorrect(5500));
        }

        TEST_METHOD(QueueTargetUsesMeasuredCaptureDeliveryAndOnlyReachableEdges)
        {
            using RefillPhase::Target;
            const double film=24000.0/1001;
            const auto t=Target(230.476,224.595,125.410,3,film,0);
            Assert::IsTrue(t && !t.retry && t.center==t.requested);
            Assert::AreEqual(5.625*1000/film+5.881,t.center,0.001);
            Assert::AreEqual(25.025,t.tolerance,0.001);
            const auto late=Target(274.341,268.599,125.401,3,film,0);
            Assert::IsTrue(late && late.retry);
            const auto menu=Target(119.868,115.2,66.9,4,60000.0/1001,0);
            Assert::IsTrue(menu && !menu.retry);
            Assert::AreEqual(6.625*1001/60+4.668,menu.center,0.001);
            Assert::IsFalse(bool(Target(100,0,0,3,film,0)));
            Assert::IsFalse(bool(Target(200,230,125,3,film,0)));
            Assert::IsFalse(bool(Target(230,225,125,3,25,0)));
            Assert::IsFalse(bool(Target(230,225,120,1,film,0)));
            Assert::IsFalse(bool(Target(280,220,125,3,film,0)));
        }

        TEST_METHOD(QueueTargetClampsManualPreferenceWithoutSacrificingReserve)
        {
            using RefillPhase::Target;
            auto low=Target(239,233,125.2,3,24,1);
            auto high=Target(239,233,125.2,3,24,2000);
            Assert::IsTrue(low && high && !low.retry && !high.retry);
            Assert::AreEqual(5.125*1000/24+6,low.requested,0.001);
            Assert::AreEqual(6.125*1000/24+6,high.requested,0.001);
            Assert::IsFalse(Target(258,252,125.2,3,24,221).retry);
            Assert::IsTrue(Target(262,256,125.2,3,24,221).retry);
            Assert::IsFalse(Target(262,256,125.2,3,24,0).retry);
            Assert::IsTrue(Target(274,268,125.2,3,24,0).retry);
            Assert::IsTrue(Target(274,268,125.2,3,24,255).preferCurrent);
            Assert::IsFalse(Target(274,268,140.0,3,24,255).preferCurrent);
            Assert::IsTrue(Target(282,276,125.2,3,24,2000).retry);
            Assert::IsTrue(Target(282,276,125.2,3,24,260).retry);
            Assert::IsTrue(Target(274,268,125.2,3,24,2000).retry);
        }

        TEST_METHOD(StartupExcessRequiresBothFifoAndPresentationEvidence)
        {
            using RefillPhase::StartupSurplus;
            const double hz=24000.0/1001;
            Assert::IsTrue(StartupSurplus(357.7,154.0,352.0,174.0,3,hz));
            for (double dequeue : {155.906,156.593,164.954,165.560,158.440,158.843,167.399,167.739})
                Assert::IsTrue(StartupSurplus(357.7,154.0,352.0,dequeue,3,hz));
            Assert::IsFalse(StartupSurplus(350,154,344,156,3,hz));
            Assert::IsFalse(StartupSurplus(357.7,154,352,149,3,hz));
            Assert::IsTrue(StartupSurplus(357.682,143.0809,351.9111,167.3988,3,hz));
            Assert::IsFalse(StartupSurplus(357.682,133,351.9111,167.3988,3,hz));
            Assert::IsFalse(StartupSurplus(357.7,154.0,352.0,125.3,3,hz));
            Assert::IsFalse(StartupSurplus(357.7,100.0,352.0,174.0,3,hz));
            Assert::IsFalse(StartupSurplus(357.7,154.0,0,0,3,hz));
            Assert::IsFalse(StartupSurplus(357.7,154.0,352.0,174.0,3,25));
        }

        TEST_METHOD(RefillRequiresTheExactNewSourceWindowAndOutput)
        {
            struct Sample {
                struct { uint64_t sourceFormatGeneration=3; } activePictureIdentity;
                struct { bool gap=false; bool IsSourceDiscontinuity() const { return gap; } } frame;
                uint64_t generation=4, sourceSequence=0;
                bool cadenceRepeat=false, conversionFailed=false;
                int64_t callbackQpc=0;
            };
            std::deque<Sample> q(5);
            for(int i=0;i<5;++i) { q[i].sourceSequence=i+5; q[i].callbackQpc=1000000+i*100000; }
            const auto base=q;
            RefillPhase::Clock clock{900000,2400000,24,4,3,1,3};
            auto check=[&](size_t slots=3,size_t future=3,size_t pre=3,double hz=24.) {
                return RefillPhase::Ready(clock,q,4,3,1,3,static_cast<unsigned>(slots),pre,future,hz,hz);
            };
            Assert::IsTrue(check());
            Assert::IsFalse(check(2) || check(3,4) || check(3,3,4) || check(3,3,3,23.976));
            ++clock.revision; Assert::IsFalse(check()); --clock.revision;
            ++clock.viewport; Assert::IsFalse(check()); --clock.viewport;
            ++clock.generation; Assert::IsFalse(check()); --clock.generation;
            auto reject=[&]() { Assert::IsFalse(check()); q=base; };
            q[3].sourceSequence++; reject();
            q[0].generation++; reject();
            q[1].cadenceRepeat=true; reject();
            q[1].activePictureIdentity.sourceFormatGeneration++; reject();
            q[2].callbackQpc+=80000; reject();
            q[2].conversionFailed=true; reject();
            q[3].frame.gap=true; reject();
            q.pop_back(); reject();
            q.emplace_back(); reject();
        }

        TEST_METHOD(DirectFilmStagesOnlyExactHdrWithoutGrantingMatchedCadence)
        {
            auto p=pl_render_default_params;
            auto peak=pl_peak_detect_high_quality_params;
            peak.allow_delayed=false;
            p.peak_detect_params=&peak;
            for (double film : {24.,24000./1001,23.97654}) {
                for (double display : {60.,60000./1001,59.95084}) {
                    Assert::IsTrue(EarlyHdrReadback::TransferRate(film,display,true,p));
                    Assert::IsFalse(EarlyHdrReadback::TransferRate(film,display,false,p));
                    Assert::IsFalse(PresentationConfig::MatchedSourceRate(film,display));
                    Assert::IsFalse(PresentationConfig::MatchedCaptureRate(film,display));
                }
            }
            for (double hz : {0.,23.5,25.,30.,50.,55.})
                Assert::IsFalse(EarlyHdrReadback::TransferRate(hz,59.951,true,p));
            for (double display : {0.,25.,48.,50.,75.,120.})
                Assert::IsFalse(EarlyHdrReadback::TransferRate(24.,display,true,p));
            p.num_hooks=1;
            Assert::IsFalse(EarlyHdrReadback::TransferRate(24.,60.,true,p));
            p.num_hooks=0;
            peak.allow_delayed=true;
            Assert::IsFalse(EarlyHdrReadback::TransferRate(24.,60.,true,p));
            p.peak_detect_params=nullptr;
            Assert::IsFalse(EarlyHdrReadback::TransferRate(24.,60.,true,p));
            for (double matched : {24.,24000./1001,50.,60000./1001,60.})
                Assert::IsTrue(EarlyHdrReadback::TransferRate(matched,matched,false,p));
        }

        TEST_METHOD(EarlyHdrWakesOnlyWithTimeRemainingInsideOneInputPeriod)
        {
            for(double hz : {23.976,24.0,25.0,29.97,50.0,59.94,60.0}) {
                const double period=1000.0/hz;
                const double wake=EarlyHdrReadback::WakeMs(hz,period*0.2);
                Assert::IsTrue(wake>0 && wake<period*0.5);
                Assert::IsTrue(EarlyHdrReadback::WakeMs(hz,period*0.7)==0);
                Assert::IsTrue(EarlyHdrReadback::WakeMs(hz,period*0.9)<0);
                Assert::IsTrue(EarlyHdrReadback::WakeMs(hz,period)<0);
            }
            Assert::IsTrue(EarlyHdrReadback::WakeMs(0,0)<0);
            Assert::IsTrue(EarlyHdrReadback::WakeMs(24,-1)<0);
            Assert::IsTrue(EarlyHdrReadback::WakeMs(24,std::numeric_limits<double>::quiet_NaN())<0);
        }

        TEST_METHOD(EarlyHdrWakeReturnsWithQueueLockAndSkipsAnUnavailableTimer)
        {
            using Wake=FrameQueueSignal::Wake;
            FrameQueueSignal disabled(false);
            std::mutex mutex;
            std::unique_lock<std::mutex> lock(mutex);
            Assert::IsTrue(disabled.WaitForHdr(lock,15,[]{return false;})==Wake::Unavailable);
            Assert::IsTrue(disabled.WaitForHdr(lock,15,[]{return true;})==Wake::Interrupted);
            Assert::IsTrue(disabled.WaitForHdr(lock,0,[]{return false;})==Wake::Deadline);
            for (double invalid : {-1.,51.,std::numeric_limits<double>::quiet_NaN()})
                Assert::IsTrue(disabled.WaitForHdr(lock,invalid,[]{return false;})==Wake::Unavailable);
            Assert::IsTrue(lock.owns_lock());
        }

        TEST_METHOD(EarlyHdrInputResetAndShutdownInterruptOnlyTheCurrentDeadline)
        {
            using Wake=FrameQueueSignal::Wake;
            FrameQueueSignal signal;
            std::mutex mutex;
            bool ready=false, stop=false;
            unsigned generation=1;
            std::unique_lock<std::mutex> lock(mutex);
            for (int cause=0;cause<3;++cause) {
                auto previous=generation;
                auto interrupted=[&]{ return stop || ready || previous!=generation; };
                std::thread notify([&] {
                    { std::lock_guard<std::mutex> guard(mutex); }
                    signal.notify_all(); // unrelated conversion completion
                    {
                        std::lock_guard<std::mutex> guard(mutex);
                        if (!cause) ready=true;
                        else if (cause==1) ++generation;
                        else stop=true;
                    }
                    signal.notify_all();
                });
                const auto result=signal.WaitForHdr(lock,45,interrupted);
                const bool owned=lock.owns_lock();
                if (owned) lock.unlock();
                notify.join();
                lock.lock();
                Assert::IsTrue(owned);
                if (result==Wake::Unavailable) return; // older Windows without high-resolution timers
                Assert::IsTrue(result==Wake::Interrupted);
                ready=stop=false;
                if (cause==1) {
                    Assert::IsTrue(signal.WaitForHdr(lock,2,interrupted)==Wake::Interrupted,
                        L"A stale generation must stay invalid after the reset");
                    previous=generation; // snapshot for the next queue head
                }
                Assert::IsTrue(signal.WaitForHdr(lock,2,interrupted)==Wake::Deadline,
                    L"The next current head must be able to arm a new deadline");
                Assert::IsTrue(lock.owns_lock());
            }
        }

        TEST_METHOD(EarlyHdrWindowIncludesFirstCompletionAfterReporting)
        {
            EarlyHdrReadback::Window window{};
            window.generation=2;
            window.staged=window.accepted=window.wakes=window.late=1;
            window.overshootMs=0.5;
            window.Restart(123);
            Assert::IsTrue(window.generation==2 && window.start==123);
            Assert::IsTrue(!window.staged && !window.accepted && !window.wakes &&
                           !window.late && window.overshootMs==0);
        }

        TEST_METHOD(EarlyHdrRejectsEveryProcessingBoundaryAndChangedOwner)
        {
            using C=EarlyHdrReadback::Context;
            const C key{1,2,3,4,5};
            Assert::IsTrue(key.Same(key));
            for (const C& changed : {C{9,2,3,4,5}, C{1,9,3,4,5}, C{1,2,9,4,5},
                                     C{1,2,3,9,5}, C{1,2,3,4,9}})
                Assert::IsFalse(key.Same(changed));
            auto pixels=std::make_shared<uint8_t>(0);
            const EarlyHdrReadback::Source original{1,2,pixels,pixels.get(),1};
            auto replaced=original;
            replaced.owner=std::make_shared<uint8_t>(0);
            Assert::IsFalse(original.Same(replaced));
            replaced=original; ++replaced.sequence;
            Assert::IsFalse(original.Same(replaced));
        }

        TEST_METHOD(EpsonDrawStallCanUseFreeSlotWithoutLosingSource40100)
        {
            // 2026-12-18 11:05:48. Queue at target before draw, two
            // arrivals in 82.793 ms. Previous code threw away 40100.
            const double period=1000.0/23.9764;
            const double stale=AlphaQueuePolicy::StaleBacklogAgeThresholdMs(23.9764,3);
            const double gaps[]={41.457,41.845,42.119,41.403,42.187,40.943,83.447};
            const double work[]={41.336,41.620,41.980,41.032,42.084,40.766,83.330};
            const double oldest[]={104.840,104.994,104.913,105.807,104.985,105.565,104.682};
            const auto eligible=[&](int fault) {
                AlphaRecoveryHistory h;
                for (unsigned i=0;i<7;++i) {
                    AlphaRecoveryHistory::Row r;
                    r.generation=2;r.epoch=3;r.serial=40088+i;r.source=r.selectedSource=40093+i;
                    r.gap=gaps[i];r.work=work[i];r.oldest=oldest[i];r.depth=3;
                    r.swap=0.08;r.credit=0.001;r.stages.render=i==6?76.643:38.0;
                    if (i==4) {
                        if(fault==1)r.repeat=true;
                        if(fault==2)r.bypass=true;
                        if(fault==3)r.gap=83.4;
                        if(fault==4)r.depth=4;
                        if(fault==5)r.slotTimeout=true;
                        if(fault==6)++r.source;
                        if(fault==7)r.selectedSource--;
                        if(fault==8)r.epoch++;
                        if(fault==9)r.work=60;
                        if(fault==10)r.credit=25;
                    }
                    if (i==6 && fault==11)r.stages.render=6;
                    if (i==6 && fault==12)r.oldest+=period;
                    h.Push(r,[](const AlphaRecoveryHistory::Row&){});
                }
                return h.CanDrainAfterDraw(fault==13?3:2,3,40094,fault==14?40101:40100,
                    fault==15?6:5,3,fault==16?6:8,fault==17?230:187.480,
                    stale,period,fault==18?84:82.793);
            };
            Assert::IsTrue(eligible(0));
            for(int i=1;i<=18;++i)Assert::IsFalse(eligible(i));
            DxgiFlipQueue disconnected;
            Assert::IsFalse(disconnected.ReserveReadySlot());
            struct Item { uint64_t seq; double at; bool cadenceRepeat=false; };
            std::deque<Item> q;
            for (unsigned i=0;i<5;++i) q.push_back({40100+i,-187.480+i*period});
            double now=0;
            auto age=[&](const Item& item){return now-item.at;};
            Assert::AreEqual<size_t>(1,AlphaQueuePolicy::RecoveryDropCount(q,3,82.793,23.9764,age));
            // Replay the logged two adjacent fast slots, then steady cadence.
            // No invented output image, backbuffer credit or duplicate source.
            uint64_t next=40105;
            for(unsigned i=0;i<240;++i) {
                while(q.size()<=3){now=(next-40100)*period-187.480;q.push_back({next++,now});}
                Assert::AreEqual<uint64_t>(40100+i,q.front().seq);
                q.pop_front();
                Assert::IsTrue(q.size()>=3 && q.size()<8);
                const double dt=i==0?19.516:i==1?9.135:period;
                now+=dt;
                while((next-40100)*period-187.480<=now) {
                    q.push_back({next,(next-40100)*period-187.480}); ++next;
                }
                Assert::AreEqual<size_t>(0,AlphaQueuePolicy::RecoveryDropCount(q,3,dt,23.9764,age));
            }
        }

        TEST_METHOD(SceneRepeatAllowsReadyPreviewOnlyForItsOwnContinuousSurplus)
        {
            const AlphaQueuePolicy::RepeatPreview trial{1,92916,10,11,4};
            auto p=trial;
            for (uint64_t n=92916;n<93216;++n)
                Assert::IsTrue(p.Accept(1,n,10,11,4,6,true));
            Assert::IsFalse(p.Accept(1,93216,10,11,4,5,true));
            Assert::IsFalse(p.Accept(1,93217,10,11,4,6,true));
            for (unsigned i=0;i<7;++i) {
                p=trial;
                Assert::IsFalse(p.Accept(i==0?2:1,i==1?92917:92916,i==2?12:10,
                    i==3?12:11,i==4?3:4,i==5?7:6,i!=6));
                Assert::IsFalse(p.Accept(1,92916,10,11,4,6,true));
            }
        }

        TEST_METHOD(DefaultPlaybackPreparationUsesWorkerAndSettlesToConfiguredReserve)
        {
            const auto p=PlaybackPreparation::Read([](const char*) { return '\0'; });
            Assert::IsTrue(p.asyncUpload && p.settleQueue && p.cropHandoff);
            const auto stock=AlphaQueuePolicy::StartupStock(4,4,3,8);
            Assert::AreEqual(size_t(7),stock);
            Assert::AreEqual(size_t(5),AlphaQueuePolicy::AdmissionDepth(4,8,3,p.settleQueue));
        }

        TEST_METHOD(RecoveryMarginCannotEnableMatchedOutputPolicies)
        {
            const double ntsc=60000.0/1001;
            Assert::IsTrue(AlphaQueuePolicy::MatchedFlipSlot(true,true,ntsc,60.0));
            Assert::IsFalse(PresentationConfig::MatchedSourceRate(ntsc,60.0));
            Assert::IsFalse(PresentationConfig::SameCaptureMode(ntsc,60.0,60.0));
        }

        TEST_METHOD(PlaybackPreparationOnlyReadsSupportedOptOuts)
        {
            for (unsigned flags=0; flags<8; ++flags) {
                const auto p=PlaybackPreparation::Read([flags](const char* name) {
                    if (!strcmp(name,"VP_ASYNC_PLANAR_UPLOAD")) return flags & 1 ? '0' : '1';
                    if (!strcmp(name,"VP_TRIAL_QUEUE_SETTLE")) return flags & 2 ? '0' : '1';
                    if (!strcmp(name,"VP_TRIAL_CROP_HANDOFF")) return flags & 4 ? '0' : '1';
                    Assert::Fail(L"Unexpected playback switch");
                    return char(0);
                });
                Assert::IsTrue(p.asyncUpload == !(flags & 1));
                Assert::IsTrue(p.settleQueue == !(flags & 3));
                Assert::IsTrue(p.cropHandoff == !(flags & 4));
            }
        }

        TEST_METHOD(PlanarDrawRetryIsSingleUseAndRequiresTheExactCurrentPayload)
        {
            using Stage=D3D11PlanarStage;
            const auto data=std::make_shared<std::array<uint8_t,256>>();
            const Stage::Source head{1,10,data,data->data(),data->size()};
            const Stage::Source next{1,11,data,data->data(),data->size()};
            unsigned offers=0;
            const auto offer=[&](const Stage::Source& src) { ++offers; return src.Same(next); };
            Stage::Retry retry{head,next};
            Assert::IsTrue(retry.Consume(head,offer));
            Assert::IsFalse(retry.Consume(head,offer));
            for (int i=0;i<7;++i) {
                auto current=head;
                Stage::Retry invalid{head,next};
                if (i==0) ++current.generation;
                if (i==1) ++current.sequence;
                if (i==2) current.owner=std::make_shared<int>(7);
                if (i==3) ++current.pixels;
                if (i==4) --current.bytes;
                if (i==5) ++invalid.next.generation;
                if (i==6) ++invalid.next.sequence;
                Assert::IsFalse(invalid.Consume(current,offer));
                Assert::IsFalse(invalid.Consume(head,offer));
            }
            Assert::IsTrue(offers==1);
        }

        TEST_METHOD(PlanarRetryStopsOnMissingOrRejectedInput)
        {
            using Stage=D3D11PlanarStage;
            Stage stage;
            const auto data=std::make_shared<std::array<uint8_t,64>>();
            const Stage::Source head{1,10,data,data->data(),data->size()};
            const Stage::Source next{1,11,data,data->data(),data->size()};
            Assert::IsTrue(stage.Advance({}, {},false));
            Assert::IsFalse(stage.Advance({}, {},true));
            Assert::IsTrue(stage.Advance(head, {},false));
            Assert::IsFalse(stage.Advance(head, {},true));
            Assert::IsFalse(stage.Advance(head,next,false)); // no live device
            Assert::IsTrue(stage.stats.missingHead==2 && stage.stats.missingNext==2);
            Assert::IsTrue(stage.stats.offered==0 && stage.stats.retries==2);
        }

        TEST_METHOD(PlanarWarmupTouchesSpareAndPreservesFirstPayloadAcrossRestart)
        {
            using Stage=D3D11PlanarStage;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
            Assert::IsTrue(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,
                nullptr,0,D3D11_SDK_VERSION,device.GetAddressOf(),nullptr,context.GetAddressOf())));
            Stage stage;
            for (int run=0; run<3; ++run) {
                const int h=run==0 ? 8 : 512;
                const int ch=run==0 ? h : h/2;
                const bool historyViews=run==1;
                Assert::IsTrue(stage.Start(device.Get(),510,h,ch,true,historyViews));
                for(int i=0;i<2;++i) {
                    D3D11_TEXTURE2D_DESC desc{};
                    stage.Plane(i)->GetDesc(&desc);
                    Assert::IsTrue((desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)!=0);
                    Assert::IsTrue(((desc.BindFlags & D3D11_BIND_UNORDERED_ACCESS)!=0)==
                        (historyViews && Stage::SupportsHistoryViews(device.Get())));
                }
                if (run==2) { stage.Stop(); continue; }
                const auto data=std::make_shared<std::vector<uint8_t>>(1020*(h+ch),0xab);
                const Stage::Source head{2,1,data,data->data(),data->size()};
                const Stage::Source next{2,2,data,data->data(),data->size()};
                Stage::Warmup report{};
                const auto deadline=GetTickCount64()+3000;
                const auto wait=[&]() {
                    while (!stage.WarmupResult(report)) {
                        Assert::IsTrue(GetTickCount64()<deadline); Sleep(1);
                    }
                    Assert::IsTrue(report.mapped==15 && (report.warmed|report.claimed)==15 &&
                        !(report.warmed&report.claimed) && (report.warmed&8));
                };
                if (!run) wait();
                Assert::IsFalse(stage.Advance(head,next,false));
                while (!stage.Issue(next)) { Assert::IsTrue(GetTickCount64()<deadline); Sleep(1); }
                wait();
                const auto job=stage.Describe(next);
                Assert::IsTrue(job.cost.pair==0 && job.cost.use==1 && job.cost.cpuMs>=0 &&
                    job.cost.warmed==bool(report.warmed&1));
                Assert::IsTrue(stage.TakeWarmup(report) && !stage.TakeWarmup(report));
                for (int plane=0; plane<2; ++plane) {
                    D3D11_TEXTURE2D_DESC desc{};
                    stage.Plane(plane)->GetDesc(&desc);
                    desc.Usage=D3D11_USAGE_STAGING; desc.BindFlags=0; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                    Microsoft::WRL::ComPtr<ID3D11Texture2D> read;
                    Assert::IsTrue(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,read.GetAddressOf())));
                    context->CopyResource(read.Get(),stage.Plane(plane));
                    D3D11_MAPPED_SUBRESOURCE bytes{};
                    Assert::IsTrue(SUCCEEDED(context->Map(read.Get(),0,D3D11_MAP_READ,0,&bytes)));
                    bool ok=true;
                    for (unsigned y=0; y<desc.Height; ++y)
                        ok &= std::memcmp(static_cast<const uint8_t*>(bytes.pData)+y*bytes.RowPitch,data->data(),1020)==0;
                    context->Unmap(read.Get(),0);
                    Assert::IsTrue(ok);
                }
                stage.Stop();
                Assert::IsFalse(stage.WarmupResult(report));
            }
        }

        TEST_METHOD(PlanarWorkerIssuesExactSourceAndHandsOffOnceWithOrderedTiming)
        {
            using Stage=D3D11PlanarStage;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            Assert::IsTrue(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,
                nullptr,0,D3D11_SDK_VERSION,device.GetAddressOf(),nullptr,nullptr)));
            Stage stage;
            Assert::IsTrue(stage.Start(device.Get(),16,8,8));
            const auto data=std::make_shared<std::array<uint8_t,512>>();
            const Stage::Source first{2,90,data,data->data(),data->size()};
            const Stage::Source head{2,91,data,data->data(),data->size()};
            const Stage::Source next{2,92,data,data->data(),data->size()};
            Assert::IsFalse(stage.Advance(first,head,false));
            Assert::IsFalse(stage.Advance(first,head,true));
            Assert::IsTrue(stage.stats.offered==1);
            const auto issue=[&](const Stage::Source& src) {
                const auto deadline=GetTickCount64()+2000;
                while (!stage.Issue(src)) {
                    Assert::IsTrue(GetTickCount64()<deadline);
                    Sleep(1); // test harness only
                }
                const auto t=stage.Describe(src);
                Assert::IsTrue(t.offer>0 && t.offer<=t.wake && t.wake<=t.ready && t.ready<=t.issue);
                return t.pass;
            };
            Assert::AreEqual("early",issue(head));
            Stage::Retry retry{head,next};
            stage.FinishHandoff(head,retry);
            stage.FinishHandoff(head,retry);
            Assert::IsTrue(stage.Resident(head) && !stage.Resident(next));
            Assert::IsTrue(stage.stats.lateAttempts==1 && stage.stats.lateOffers==1);
            // The next staging write cannot replace the resident GPU planes.
            const auto y=stage.Plane(0), uv=stage.Plane(1);
            Assert::IsTrue(stage.Matches(16,8,8) && !stage.Matches(16,8,4));
            for (int i=0;i<5;++i) {
                auto other=head;
                if (i==0) ++other.generation;
                if (i==1) ++other.sequence;
                if (i==2) other.owner=std::make_shared<int>(1);
                if (i==3) ++other.pixels;
                if (i==4) --other.bytes;
                Assert::IsFalse(stage.Resident(other));
            }
            Assert::IsTrue(stage.Resident(head) && stage.Plane(0)==y && stage.Plane(1)==uv);
            Assert::IsTrue(stage.stats.copied==1);
            Assert::AreEqual("draw",issue(next));
            Assert::IsFalse(stage.Resident(head));
            Assert::IsTrue(stage.stats.copied==2 && stage.stats.stale==0 && stage.stats.offered==2);
            stage.Stop();
            Assert::IsFalse(stage.Resident(next));
            Assert::IsTrue(stage.Describe(next).offer==0);
        }

        TEST_METHOD(PlanarDropUsesPreparedReplacementThenStagesTheFollowingSource)
        {
            using Stage=D3D11PlanarStage;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            Assert::IsTrue(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,
                nullptr,0,D3D11_SDK_VERSION,device.GetAddressOf(),nullptr,nullptr)));
            for (int chroma:{4,8}) {
                Stage stage;
                Assert::IsTrue(stage.Start(device.Get(),16,8,chroma));
                auto make=[&](uint64_t seq) {
                    auto data=std::make_shared<std::array<uint8_t,512>>();
                    data->fill(static_cast<uint8_t>(seq));
                    return Stage::Source{2,seq,data,data->data(),size_t(32*(8+chroma))};
                };
                const auto wait=[&](const Stage::Source& src) {
                    const auto deadline=GetTickCount64()+2000;
                    while (!stage.Ready(src)) {
                        Assert::IsTrue(GetTickCount64()<deadline);
                        Sleep(1); // only in the test
                    }
                };
                const auto prior=make(832), head=make(833), next=make(834), following=make(835);
                Assert::IsFalse(stage.Advance(prior,head,true));
                wait(head);
                Assert::IsFalse(stage.Ready(next));
                Assert::IsFalse(stage.AdvanceWhileWaiting(head,following));
                auto reset=next; ++reset.generation;
                Assert::IsFalse(stage.AdvanceWhileWaiting(head,reset));
                Assert::IsFalse(stage.AdvanceWhileWaiting(make(833),next));
                Assert::IsTrue(stage.Ready(head) && !stage.Resident(head));
                Assert::IsTrue(stage.AdvanceWhileWaiting(head,next));
                Assert::IsFalse(stage.AdvanceWhileWaiting(head,next));
                wait(next);
                Assert::IsFalse(stage.Advance(head,next,true));
                Assert::IsTrue(stage.Resident(head) && !stage.Resident(next));
                Assert::IsTrue(stage.Ready(next) && !stage.Ready(make(834)) && !stage.Ready(reset));
                // Retire 833. Reuse the same presentation credit for 834.
                Assert::IsFalse(stage.Advance(next,following,false));
                Assert::IsTrue(stage.Resident(next) && !stage.Ready(head));
                Assert::AreEqual("ahead",stage.Describe(next).pass);
                wait(following);
                Assert::IsTrue(stage.Issue(following));
                Assert::IsTrue(stage.stats.aheadOffers==1 && stage.stats.offered==3 &&
                    stage.stats.copied==3 && !stage.stats.stale);
                stage.Stop();
                Assert::IsFalse(stage.Ready(following));
            }
        }

        TEST_METHOD(SceneDropRetriesResidentHeadDuringExistingSlotWait)
        {
            using Stage=D3D11PlanarStage;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            Assert::IsTrue(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,
                nullptr,0,D3D11_SDK_VERSION,device.GetAddressOf(),nullptr,nullptr)));
            for (int chroma:{4,8}) {
                Stage stage;
                Assert::IsTrue(stage.Start(device.Get(),16,8,chroma,true) && stage.HasSpare());
                const auto make=[](uint64_t seq) {
                    auto data=std::make_shared<std::array<uint8_t,512>>();
                    data->fill(static_cast<uint8_t>(seq));
                    return Stage::Source{2,seq,data,data->data(),data->size()};
                };
                const auto wait=[&](const Stage::Source& src) {
                    const auto deadline=GetTickCount64()+2000;
                    while (!stage.Ready(src)) {
                        Assert::IsTrue(GetTickCount64()<deadline);
                        Sleep(1);
                    }
                };
                const auto head=make(87374), next=make(87375), after=make(87376);
                Assert::IsFalse(bool(stage.WatchPending()));
                stage.Advance(make(87373),head,false);
                auto slot=std::make_shared<DxgiFlipQueue::Signal>();
                slot->handle=CreateEventW(nullptr,FALSE,FALSE,nullptr);
                Assert::IsTrue(slot->handle!=nullptr);
                const auto completion=stage.WatchPending();
                Assert::IsTrue(bool(completion));
                Assert::IsTrue(DxgiFlipQueue::Wait(slot,2000,completion)==WAIT_OBJECT_0+1);
                Assert::IsTrue(stage.Ready(head) && DxgiFlipQueue::Wait(slot,0)==WAIT_TIMEOUT);
                // Already published, with both signals ready. DXGI wins.
                SetEvent(slot->handle);
                Assert::IsTrue(DxgiFlipQueue::Wait(slot,0,stage.WatchPending())==WAIT_OBJECT_0);
                // Same state as a busy pool after a successful head issue.
                Assert::IsTrue(stage.Issue(head));
                auto reset=next; ++reset.generation;
                Assert::IsFalse(stage.AdvanceWhileWaiting(head,reset));
                Assert::IsFalse(stage.AdvanceWhileWaiting(head,after));
                Assert::IsFalse(stage.AdvanceWhileWaiting(make(87374),next));
                Assert::IsTrue(stage.AdvanceWhileWaiting(head,next));
                Assert::IsFalse(stage.AdvanceWhileWaiting(head,next));
                wait(next);
                Assert::IsFalse(stage.AdvanceWhileWaiting(head,make(87375)));
                Assert::IsTrue(stage.Resident(head) && stage.Ready(next));
                Assert::IsTrue(stage.stats.residentRetries==1 && stage.stats.copied==1 &&
                    stage.stats.offered==2 && !stage.stats.stale);
                Assert::IsTrue(stage.PrepareCut(next,after));
                wait(after);
                Assert::IsFalse(stage.AdvanceWhileWaiting(head,next));
                Assert::IsTrue(stage.Issue(next) && stage.Issue(after));
                Assert::IsTrue(stage.stats.copied==3 && !stage.stats.stale);
                stage.Stop();
                Assert::IsFalse(stage.HasSpare());
                Assert::IsTrue(WaitForSingleObject(completion->handle,0)!=WAIT_FAILED);
                Assert::IsTrue(stage.Start(device.Get(),16,8,chroma) && !stage.HasSpare());
                Assert::IsFalse(bool(stage.WatchPending()));
            }
        }

        TEST_METHOD(EpsonCutPreparesSuccessorDuringDrawWithoutReplacingCurrentPixels)
        {
            using Stage=D3D11PlanarStage;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
            Assert::IsTrue(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,
                nullptr,0,D3D11_SDK_VERSION,device.GetAddressOf(),nullptr,context.GetAddressOf())));
            for (int chroma:{4,8}) {
                Stage stage;
                Assert::IsTrue(stage.Start(device.Get(),16,8,chroma));
                const auto make=[](uint64_t seq) {
                    auto data=std::make_shared<std::array<uint8_t,512>>();
                    data->fill(static_cast<uint8_t>(seq));
                    return Stage::Source{2,seq,data,data->data(),data->size()};
                };
                const auto wait=[&](const Stage::Source& src) {
                    const auto deadline=GetTickCount64()+2000;
                    while (!stage.Ready(src)) {
                        Assert::IsTrue(GetTickCount64()<deadline);
                        Sleep(1);
                    }
                };
                const auto check=[&](const Stage::Source& src) {
                    Assert::IsTrue(stage.Resident(src));
                    for (int plane=0;plane<2;++plane) {
                        D3D11_TEXTURE2D_DESC desc{};
                        stage.Plane(plane)->GetDesc(&desc);
                        desc.Usage=D3D11_USAGE_STAGING;
                        desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
                        desc.BindFlags=0;
                        Microsoft::WRL::ComPtr<ID3D11Texture2D> read;
                        Assert::IsTrue(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,read.GetAddressOf())));
                        context->CopyResource(read.Get(),stage.Plane(plane));
                        D3D11_MAPPED_SUBRESOURCE data{};
                        Assert::IsTrue(SUCCEEDED(context->Map(read.Get(),0,D3D11_MAP_READ,0,&data)));
                        for (unsigned row=0;row<desc.Height;++row)
                            Assert::IsTrue(!std::memcmp(static_cast<uint8_t*>(data.pData)+row*data.RowPitch,src.pixels,32));
                        context->Unmap(read.Get(),0);
                    }
                };
                const auto current=make(36335), head=make(36336), next=make(36337);
                stage.Advance(make(36334),current,false); wait(current);
                stage.Advance(current,head,false); wait(head);
                auto reset=next; ++reset.generation;
                Assert::IsFalse(stage.PrepareCut(head,reset));
                Assert::IsFalse(stage.PrepareCut(make(36336),next));
                Assert::IsFalse(stage.PrepareCut(head,make(36338)));
                Assert::IsTrue(stage.PrepareCut(head,next));
                Assert::IsFalse(stage.PrepareCut(head,next));
                wait(next);
                check(current);
                Assert::IsFalse(stage.Ready(make(36336)) || stage.Ready(reset));
                Assert::IsFalse(stage.Advance(head,next,false));
                check(head);
                Assert::IsTrue(stage.Ready(next) && stage.Issue(next));
                check(next);
                Assert::IsTrue(stage.stats.copied==3 && stage.stats.offered==3 && stage.stats.stale==0);
                const auto a=make(36338), b=make(36339);
                stage.Advance(next,a,false); wait(a);
                Assert::IsTrue(stage.PrepareCut(a,b));
                stage.Stop();
                Assert::IsFalse(stage.Ready(a) || stage.Ready(b));
            }
        }

        TEST_METHOD(PlanarDirectFallbackHandsOffOnlyItsOwnCompletedJob)
        {
            using Stage=D3D11PlanarStage;
            Microsoft::WRL::ComPtr<ID3D11Device> device;
            Assert::IsTrue(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,
                nullptr,0,D3D11_SDK_VERSION,device.GetAddressOf(),nullptr,nullptr)));
            Stage stage;
            Assert::IsTrue(stage.Start(device.Get(),16,8,8));
            const auto data=std::make_shared<std::array<uint8_t,512>>();
            const Stage::Source first{4,89,data,data->data(),data->size()};
            const Stage::Source head{4,90,data,data->data(),data->size()};
            const Stage::Source next{4,91,data,data->data(),data->size()};
            const Stage::Source after{4,92,data,data->data(),data->size()};
            const auto wait=[&](const Stage::Source& src) {
                const auto deadline=GetTickCount64()+2000;
                while (!stage.Ready(src)) {
                    Assert::IsTrue(GetTickCount64()<deadline);
                    Sleep(1);
                }
            };
            stage.Advance(first,head,false);
            wait(head);
            Stage::Retry wrong{head,after};
            stage.FinishFallback(head,wrong);
            Assert::IsTrue(stage.Ready(head) && !stage.Ready(next));
            Stage::Retry retry{head,next};
            stage.FinishFallback(next,retry);
            stage.FinishFallback(head,retry);
            wait(next);
            stage.FinishFallback(head,retry);
            Assert::IsTrue(stage.Ready(next) && !stage.Ready(head));
            Assert::IsTrue(stage.stats.fallbackOffers==1 && stage.stats.stale==1 && !stage.stats.copied);
            // A cancelled repeat exposes a real head at the same display slot.
            Assert::IsFalse(stage.Advance({}, {},true));
            Assert::IsFalse(stage.Advance(next,after,true));
            Assert::IsTrue(stage.Resident(next));
            Assert::AreEqual("fallback",stage.Describe(next).pass);
            wait(after);
            Assert::IsTrue(stage.Issue(after) && stage.stats.copied==2 && stage.stats.offered==3);
        }

        TEST_METHOD(PlanarMapSkipsBusyPairAndRotatesFromTheSuccessfulOne)
        {
            using Stage=D3D11PlanarStage;
            size_t cursor=Stage::PoolSize-1;
            size_t probes=0;
            HRESULT hr=Stage::MapAvailable(cursor,[&](size_t i) {
                ++probes;
                return i==0 ? S_OK : DXGI_ERROR_WAS_STILL_DRAWING;
            });
            Assert::IsTrue(hr==S_OK && cursor==1 && probes==2);
            hr=Stage::MapAvailable(cursor,[&](size_t i) {
                ++probes;
                return i==1 ? S_OK : E_FAIL;
            });
            Assert::IsTrue(hr==S_OK && cursor==2 && probes==3);
        }

        TEST_METHOD(PlanarMapAllBusyHasOneBoundedPassAndCanRecoverAfterCredit)
        {
            using Stage=D3D11PlanarStage;
            size_t cursor=1;
            unsigned visited=0;
            auto hr=Stage::MapAvailable(cursor,[&](size_t index) {
                const unsigned bit=1u<<index;
                Assert::IsTrue((visited&bit)==0);
                visited|=bit;
                return DXGI_ERROR_WAS_STILL_DRAWING;
            });
            Assert::IsTrue(hr==DXGI_ERROR_WAS_STILL_DRAWING && cursor==1);
            Assert::IsTrue(visited==(1u<<Stage::PoolSize)-1);
            hr=Stage::MapAvailable(cursor,[](size_t i) {
                return i==1 ? S_OK : E_FAIL;
            });
            Assert::IsTrue(hr==S_OK && cursor==2);
        }

        TEST_METHOD(SceneUploadUsesSpareOnlyAfterThreeBusyPairs)
        {
            using Stage=D3D11PlanarStage;
            size_t cursor=1, probes=0;
            const auto busy=[&](size_t i) {
                ++probes;
                return i==Stage::PoolSize ? S_OK : DXGI_ERROR_WAS_STILL_DRAWING;
            };
            Assert::IsTrue(Stage::MapAvailable(cursor,busy)==DXGI_ERROR_WAS_STILL_DRAWING && probes==3);
            probes=0;
            Assert::IsTrue(Stage::MapAvailable(cursor,busy,true)==S_OK && probes==4 && cursor==1);
            probes=0;
            auto hr=Stage::MapAvailable(cursor,[&](size_t) { ++probes; return E_FAIL; },true);
            Assert::IsTrue(hr==E_FAIL && probes==1 && cursor==1);
            hr=Stage::MapAvailable(cursor,[&](size_t) { ++probes; return S_OK; },true);
            Assert::IsTrue(hr==S_OK && probes==2 && cursor==2);
        }

        TEST_METHOD(PlanarMapStopsImmediatelyOnDeviceFailure)
        {
            size_t cursor=0, probes=0;
            auto hr=D3D11PlanarStage::MapAvailable(cursor,[&](size_t) {
                ++probes;
                return probes==1 ? DXGI_ERROR_WAS_STILL_DRAWING : DXGI_ERROR_DEVICE_REMOVED;
            });
            Assert::IsTrue(hr==DXGI_ERROR_DEVICE_REMOVED && probes==2 && cursor==0);
        }

		TEST_METHOD(ConversionTimingWindowReportsWorkerCostAndExpiresOldFrames)
		{
			AlphaConversionTimingWindow timing;
			double latest = 0.0;
			double average = 0.0;
			double peak = 0.0;
			Assert::IsFalse(timing.Snapshot(1000, latest, average, peak));
			timing.Record(1000, 2000.0);
			timing.Record(2000, 4000.0);
			Assert::IsTrue(timing.Snapshot(2000, latest, average, peak));
			Assert::AreEqual(4000.0, latest);
			Assert::AreEqual(3000.0, average);
			Assert::AreEqual(4000.0, peak);
			Assert::IsTrue(timing.Snapshot(11001, latest, average, peak));
			Assert::AreEqual(4000.0, average);
			Assert::IsFalse(timing.Snapshot(12001, latest, average, peak));
			timing.Record(12001, 3000.0);
			timing.Reset();
			Assert::IsFalse(timing.Snapshot(12001, latest, average, peak));
		}

		TEST_METHOD(FootballRecoveryDropsExactlyTheExpiredHead)
		{
			// December 10, 21:23:18. These are the seven submissions available
			// to the recovery decision. Later submissions cannot authorize a keep.
			struct Sample { double gap, credit, work, swap, oldest; };
			const Sample samples[] = {
				{15.852,5.947,9.812,0.146,72.704}, {17.951,6.701,11.055,0.109,70.485},
				{17.964,5.495,12.322,0.120,70.484}, {14.293,4.154,9.934,0.080,72.440},
				{16.473,6.609,9.724,0.092,70.389}, {18.406,6.761,11.520,0.113,70.335},
				{18.875,5.075,30.124,16.600,70.502}
			};
			AlphaRecoveryHistory history;
			uint64_t serial = 240174, source = 240185;
			for (const auto& s : samples) {
				AlphaRecoveryHistory::Row row{};
				row.generation=2; row.epoch=3; row.serial=serial++; row.source=source++;
				row.depth=5; row.gap=s.gap; row.credit=s.credit; row.work=s.work;
				row.swap=s.swap; row.oldest=s.oldest;
				history.Push(row, [](const auto&) {});
			}
			const double period = 16.683, hz = 1000.0/period, cycle = 29.541;
			const double threshold = AlphaQueuePolicy::StaleBacklogAgeThresholdMs(hz,4);
			Assert::AreEqual(100.0,threshold,0.001);
			struct Frame { bool cadenceRepeat = false; double age = 0; };
			std::deque<Frame> queue(6);
			queue[0].age=100.046; queue[1].age=83.338;
			Assert::AreEqual<size_t>(1,AlphaQueuePolicy::RecoveryDropCount(queue,4,cycle,hz,
				[](const Frame& f) { return f.age; }));
			Assert::IsFalse(history.CanKeepReadyHead(2,3,240180,240192,6,4,8,100.046,period,cycle));
			Assert::IsFalse(history.KeepAfterRepeat(2,3,240180,240192,6,4,8,100.046,threshold,period,cycle));
			Assert::IsFalse(history.CanKeepAfterCoveredGap(2,3,240180,240192,6,4,8,100.046,threshold,period,cycle));
		}

		TEST_METHOD(PreviewReportsPhysicalAvailabilityBeyondConfiguredBudget)
		{
			struct Frame { bool cadenceRepeat = false; };
			const std::deque<Frame> queue(8);
			const auto window = AlphaQueuePolicy::SelectActivePicturePreview(queue, 3, 8);
			Assert::AreEqual<size_t>(7, window.availableFutureFrames);
			Assert::AreEqual<size_t>(3, window.effectiveFutureFrames);
			Assert::AreEqual<size_t>(4, window.indices.size());
			for (size_t index = 0; index < window.indices.size(); ++index)
				Assert::AreEqual(index, window.indices[index]);
		}

		TEST_METHOD(PreviewShortQueuesUseOnlyExistingSourceFrames)
		{
			struct Frame { bool cadenceRepeat = false; };
			for (size_t count = 0; count <= 3; ++count)
			{
				const std::deque<Frame> queue(count);
				const auto window = AlphaQueuePolicy::SelectActivePicturePreview(queue, 5, 8);
				const size_t available = count > 0 ? count - 1 : 0;
				Assert::AreEqual(available, window.availableFutureFrames);
				Assert::AreEqual(available, window.effectiveFutureFrames);
				Assert::AreEqual(count, window.indices.size());
				Assert::IsTrue(AlphaQueuePolicy::CanDequeue(count, 1, false) == (count > 0));
			}
		}

		TEST_METHOD(PreviewRepeatsDoNotCountAsAvailableEvidence)
		{
			struct Frame { bool cadenceRepeat = false; };
			const std::deque<Frame> queue = {{false}, {true}, {false}, {true}, {false}, {true}};
			const auto window = AlphaQueuePolicy::SelectActivePicturePreview(queue, 5, 8);
			Assert::AreEqual<size_t>(2, window.availableFutureFrames);
			Assert::AreEqual<size_t>(2, window.effectiveFutureFrames);
			Assert::AreEqual<size_t>(3, window.indices.size());
			Assert::AreEqual<size_t>(0, window.indices[0]);
			Assert::AreEqual<size_t>(2, window.indices[1]);
			Assert::AreEqual<size_t>(4, window.indices[2]);
		}

		TEST_METHOD(PreviewDisabledOrRepeatedCurrentDoesNotScheduleWork)
		{
			struct Frame { bool cadenceRepeat = false; };
			for (bool repeatedCurrent : {false, true})
			{
				std::deque<Frame> queue(4);
				queue.front().cadenceRepeat = repeatedCurrent;
				const auto window = AlphaQueuePolicy::SelectActivePicturePreview(queue,
					repeatedCurrent ? 5 : 0, 8);
				Assert::AreEqual<size_t>(3, window.availableFutureFrames);
				Assert::AreEqual<size_t>(0, window.effectiveFutureFrames);
				Assert::IsTrue(window.indices.empty());
			}
		}

        TEST_METHOD(ReconstructionUsesOnlyBufferedRealSourcesWithoutArLookahead)
        {
            struct Frame { bool cadenceRepeat; size_t source; };
            std::deque<Frame> queue;
            std::vector<size_t> seen;
            const auto visit = [&](const Frame& f) { seen.push_back(f.source); };
            AlphaQueuePolicy::VisitReconstructionWindow(queue,0,visit);
            Assert::IsTrue(seen.empty());
            queue.push_back({false,100});
            AlphaQueuePolicy::VisitReconstructionWindow(queue,0,visit);
            Assert::IsTrue(seen == std::vector<size_t>{100});
            seen.clear();
            queue.insert(queue.end(),{{true,100},{false,101},{true,101},{false,102},{false,103},{false,104}});
            AlphaQueuePolicy::VisitReconstructionWindow(queue,0,visit);
            Assert::IsTrue((seen == std::vector<size_t>{100,101,102,103}));
            Assert::IsTrue(AlphaQueuePolicy::SelectActivePicturePreview(queue,0,8).indices.empty());
            Assert::IsTrue(queue.size()==7 && queue.front().source==100 && queue.back().source==104);
            seen.clear();
            queue.front().cadenceRepeat=true;
            AlphaQueuePolicy::VisitReconstructionWindow(queue,0,visit);
            Assert::IsTrue(seen.empty());
        }

        TEST_METHOD(EnabledArPreviewAlwaysRemainsTheOnlySubtitleWindow)
        {
            struct Frame { bool cadenceRepeat; size_t source; };
            std::deque<Frame> queue;
            for (size_t i=0;i<15;++i) {
                queue.push_back({i%3==1,100+i});
                for (size_t depth=1;depth<=8;++depth) {
                    const auto ar=AlphaQueuePolicy::SelectActivePicturePreview(queue,depth,8);
                    size_t separate=0;
                    AlphaQueuePolicy::VisitReconstructionWindow(queue,depth,[&](const Frame&){++separate;});
                    Assert::IsTrue(separate==0);
                    std::vector<size_t> expected;
                    for (size_t j=0;j<queue.size() && expected.size()<=depth;++j)
                        if (!queue[j].cadenceRepeat) expected.push_back(j);
                    Assert::IsTrue(ar.indices==expected);
                }
            }
        }

		TEST_METHOD(PreviewClampsWorkWithoutHidingLargerPhysicalQueue)
		{
			struct Frame { bool cadenceRepeat = false; };
			const std::deque<Frame> queue(32);
			for (size_t requested : {size_t{1}, size_t{2}, size_t{3}, size_t{5}, size_t{8}, size_t{99}})
			{
				const auto window = AlphaQueuePolicy::SelectActivePicturePreview(queue, requested, 8);
				const size_t effective = (std::min)(requested, size_t{8});
				Assert::AreEqual<size_t>(31, window.availableFutureFrames);
				Assert::AreEqual(effective, window.effectiveFutureFrames);
				Assert::AreEqual(effective + 1, window.indices.size());
			}
		}

		TEST_METHOD(PreviewSelectionDoesNotConsumeOrMutateQueue)
		{
			struct Frame { bool cadenceRepeat = false; size_t identity = 0; };
			const std::deque<Frame> queue = {{false, 100}, {true, 100}, {false, 101}, {false, 102}};
			for (int pass = 0; pass < 2; ++pass)
			{
				const auto window = AlphaQueuePolicy::SelectActivePicturePreview(queue, 2, 8);
				Assert::AreEqual<size_t>(4, queue.size());
				Assert::AreEqual<size_t>(100, queue.front().identity);
				Assert::AreEqual<size_t>(102, queue.back().identity);
				Assert::AreEqual<size_t>(3, window.indices.size());
			}
		}

		TEST_METHOD(PreparationIncludesOutwardTailBeyondConfiguredTwoFrameHorizon)
		{
			struct Frame { bool cadenceRepeat = false; };
			const std::deque<Frame> queue(8);
			const auto indices = AlphaQueuePolicy::SelectActivePicturePreparation(queue, 2, 8, 3);
			Assert::IsTrue((indices == std::vector<size_t>{0, 1, 2, 3}));
			const auto admission = AlphaQueuePolicy::SelectActivePicturePreview(queue, 2, 8);
			Assert::AreEqual<size_t>(2, admission.effectiveFutureFrames);
			Assert::IsTrue((admission.indices == std::vector<size_t>{0, 1, 2}));
			Assert::AreEqual<size_t>(8, queue.size());
		}

		TEST_METHOD(PreparationWithDisabledArHorizonStillSelectsIndependentFutureSources)
		{
			struct Frame { bool cadenceRepeat = false; };
			const std::deque<Frame> queue(5);
			const auto indices = AlphaQueuePolicy::SelectActivePicturePreparation(queue, 0, 8, 3);
			Assert::IsTrue((indices == std::vector<size_t>{1, 2, 3}));
			Assert::IsTrue(AlphaQueuePolicy::SelectActivePicturePreview(queue, 0, 8).indices.empty());
		}

		TEST_METHOD(PreparationWithRepeatedHeadUsesOnlyNonrepeatFutureEntries)
		{
			struct Frame { bool cadenceRepeat = false; };
			const std::deque<Frame> queue = {{true}, {false}, {true}, {false}, {false}, {false}};
			const auto indices = AlphaQueuePolicy::SelectActivePicturePreparation(queue, 5, 8, 3);
			Assert::IsTrue((indices == std::vector<size_t>{1, 3, 4}));
			Assert::IsTrue(AlphaQueuePolicy::SelectActivePicturePreview(queue, 5, 8).indices.empty());
		}

		TEST_METHOD(PreparationDeduplicatesOverlappingPreviewAndOutwardWindows)
		{
			struct Frame { bool cadenceRepeat = false; };
			const std::deque<Frame> queue(8);
			const auto indices = AlphaQueuePolicy::SelectActivePicturePreparation(queue, 5, 8, 3);
			Assert::IsTrue((indices == std::vector<size_t>{0, 1, 2, 3, 4, 5}));
			Assert::AreEqual<size_t>(6, indices.size());
		}

		TEST_METHOD(PreparationShortQueuesNeverInventMissingFutureFrames)
		{
			struct Frame { bool cadenceRepeat = false; };
			const std::deque<Frame> empty;
			Assert::IsTrue(AlphaQueuePolicy::SelectActivePicturePreparation(empty, 2, 8, 3).empty());
			const std::deque<Frame> currentOnly(1);
			Assert::IsTrue((AlphaQueuePolicy::SelectActivePicturePreparation(currentOnly, 2, 8, 3) ==
				std::vector<size_t>{0}));
			Assert::IsTrue(AlphaQueuePolicy::SelectActivePicturePreparation(currentOnly, 0, 8, 3).empty());
			const std::deque<Frame> shortQueue = {{false}, {true}, {false}};
			Assert::IsTrue((AlphaQueuePolicy::SelectActivePicturePreparation(shortQueue, 2, 8, 3) ==
				std::vector<size_t>{0, 2}));
		}

		TEST_METHOD(PreparationWithoutOutwardRequirementKeepsPreviewClamping)
		{
			struct Frame { bool cadenceRepeat = false; };
			const std::deque<Frame> queue(12);
			Assert::IsTrue((AlphaQueuePolicy::SelectActivePicturePreparation(queue, 99, 2, 0) ==
				std::vector<size_t>{0, 1, 2}));
			Assert::IsTrue(AlphaQueuePolicy::SelectActivePicturePreparation(queue, 0, 8, 0).empty());
		}

		TEST_METHOD(PreparationCountsFutureSourcesRatherThanRepeatQueuePositions)
		{
			struct Frame { bool cadenceRepeat = false; };
			const std::deque<Frame> queue = {{false}, {true}, {false}, {true}, {false}, {false}};
			const auto indices = AlphaQueuePolicy::SelectActivePicturePreparation(queue, 1, 8, 3);
			Assert::IsTrue((indices == std::vector<size_t>{0, 2, 4, 5}));
			const auto admission = AlphaQueuePolicy::SelectActivePicturePreview(queue, 1, 8);
			Assert::IsTrue((admission.indices == std::vector<size_t>{0, 2}));
			Assert::AreEqual<size_t>(1, admission.effectiveFutureFrames);
		}

		TEST_METHOD(OmittedOverrideUsesSafeAlphaDefault)
		{
			Assert::AreEqual<size_t>(4,
				AlphaQueuePolicy::ResolveDesiredDepth(0));
		}

		TEST_METHOD(OverrideWinsOverRememberedValue)
		{
			Assert::AreEqual<size_t>(6,
				AlphaQueuePolicy::ResolveDesiredDepth(6, 12));
		}

		TEST_METHOD(HardCapacityMatchesConfiguredQueueLimit)
		{
			Assert::AreEqual<size_t>(1, AlphaQueuePolicy::HardCapacity(1));
			Assert::AreEqual<size_t>(4, AlphaQueuePolicy::HardCapacity(4));
			Assert::AreEqual<size_t>(32, AlphaQueuePolicy::HardCapacity(32));
			Assert::AreEqual<size_t>(std::numeric_limits<size_t>::max(),
				AlphaQueuePolicy::HardCapacity(
					std::numeric_limits<size_t>::max()));
		}

		TEST_METHOD(SteadyTargetDoesNotChangeConfiguredCapacity)
		{
			const size_t capacity = AlphaQueuePolicy::HardCapacity(32);
			Assert::AreEqual<size_t>(32, capacity);
			Assert::AreEqual<size_t>(2,
				AlphaQueuePolicy::ClampDesiredDepthToCapacity(2, capacity));
			Assert::AreEqual<size_t>(32,
				AlphaQueuePolicy::ClampDesiredDepthToCapacity(64, capacity));
		}

		TEST_METHOD(HealthyBandStraddlesDesiredDepth)
		{
			Assert::AreEqual<size_t>(0,
				AlphaQueuePolicy::HealthyLowWater(1));
			Assert::AreEqual<size_t>(3,
				AlphaQueuePolicy::HealthyLowWater(4));
			Assert::AreEqual<size_t>(4,
				AlphaQueuePolicy::HealthyHighWater(4));
		}

		TEST_METHOD(StartupPrefillWaitsForDesiredDepth)
		{
			Assert::IsFalse(AlphaQueuePolicy::CanDequeue(3, 4, true));
			Assert::IsTrue(AlphaQueuePolicy::CanDequeue(4, 4, true));
		}

		TEST_METHOD(SteadyStateRetainsLowWaterReserve)
		{
			Assert::IsFalse(AlphaQueuePolicy::CanDequeue(3, 4, false));
			Assert::IsTrue(AlphaQueuePolicy::CanDequeue(4, 4, false));
			Assert::IsTrue(AlphaQueuePolicy::CanDequeue(1, 1, false));
		}

		TEST_METHOD(CapturePacingUsesHardwareTimeAcrossProgressiveRates)
		{
			for (double rate : {24000.0/1001,24.0,25.0,30000.0/1001,30.0,48.0,50.0,
				60000.0/1001,60.0,72.0,90.0,100.0,120000.0/1001,120.0,144.0,240.0}) {
				Assert::IsTrue(AlphaQueuePolicy::CaptureFlipSource(true,rate));
				Assert::IsTrue(AlphaQueuePolicy::MatchedFlipSlot(true,true,rate,rate*1.0002));
				Assert::IsFalse(AlphaQueuePolicy::MatchedFlipSlot(true,true,rate,rate*2));
				CaptureDeliveryClock clock;
				const int64_t origin = 123456789000LL;
				for (int n : {0,1,2,9,100,10000,350000}) {
					const int64_t pts = std::llround(n*1.0e6/rate);
					const auto due = clock.DeadlineNs(1,1,pts,1000000,
						origin+pts*1000+(n%3)*1000000,rate,4,false);
					Assert::AreEqual<int64_t>(origin+pts*1000+std::llround(4.0e9/rate),due);
				}
			}
			Assert::IsFalse(AlphaQueuePolicy::CaptureFlipSource(false,25));
			Assert::IsFalse(AlphaQueuePolicy::CaptureFlipSource(true,0));
			Assert::IsFalse(AlphaQueuePolicy::CaptureFlipSource(true,std::numeric_limits<double>::infinity()));
			Assert::IsFalse(AlphaQueuePolicy::MatchedFlipSlot(true,true,60,50));
		}

		TEST_METHOD(FlipAdmissionRequiresMatchedProgressiveOutput)
		{
			using AlphaQueuePolicy::MatchedFlipSlot;
			Assert::IsTrue(MatchedFlipSlot(true,true,59.94,59.941));
			Assert::IsTrue(MatchedFlipSlot(true,true,60,60));
			Assert::IsFalse(MatchedFlipSlot(false,true,60,60));
			Assert::IsFalse(MatchedFlipSlot(true,false,60,60));
			Assert::IsFalse(MatchedFlipSlot(true,true,23.976,59.94));
			Assert::IsFalse(MatchedFlipSlot(true,true,60,120));
			Assert::IsFalse(MatchedFlipSlot(true,true,60,0));
			Assert::IsFalse(MatchedFlipSlot(true,true,60,std::numeric_limits<double>::quiet_NaN()));
		}

		TEST_METHOD(MatchedFlipCreditRetainsRunawayGuardWithoutStats)
		{
			using AlphaQueuePolicy::HardwarePacesFlip;
			const double period = 1.0e9 / 59.94;
			Assert::IsTrue(HardwarePacesFlip(true,false,59.94,59.94,period-1));
			Assert::IsFalse(HardwarePacesFlip(true,false,59.94,59.94,period));
			Assert::IsFalse(HardwarePacesFlip(false,false,59.94,59.94,1));
			Assert::IsFalse(HardwarePacesFlip(true,true,59.94,59.94,1));
			Assert::IsFalse(HardwarePacesFlip(true,false,59.94,120,1));
			Assert::IsFalse(HardwarePacesFlip(true,false,24,59.94,1));
		}

		TEST_METHOD(FlipSlotConsumesReadyReserveButNeverSkipsConversionOrStartup)
		{
			using AlphaQueuePolicy::CanDequeuePrepared;
			for (size_t depth=0; depth<=9; ++depth)
			{
				Assert::IsTrue(CanDequeuePrepared(depth,9,true,true,true,false,true)==(depth==9));
				Assert::IsTrue(CanDequeuePrepared(depth,9,false,true,true,false,true)==(depth>0));
				Assert::IsTrue(CanDequeuePrepared(depth,9,false,true,true,false,false)==(depth==9));
				Assert::IsFalse(CanDequeuePrepared(depth,9,false,true,false,false,true));
				Assert::IsTrue(CanDequeuePrepared(depth,9,false,false,false,false,true)==(depth>0));
			}
			// Failures must reach the existing explicit discard path.
			Assert::IsTrue(CanDequeuePrepared(1,9,false,true,false,true,true));
		}

		TEST_METHOD(FasterCompositorCannotDrainTheProjectorReserveOverFourHours)
		{
			CaptureDeliveryClock clock;
			const double capture = 59.94107, compositor = 59.95062;
			constexpr int64_t origin = 118374656000000LL;
			const auto prime = origin + std::llround(7.0e9/capture);
			int64_t last = prime;
			for (int n=0; n<static_cast<int>(capture * 14400); ++n) {
				const int64_t pts = std::llround(n*1.0e6/capture);
				const int64_t callback = origin + pts*1000 + (n%5)*250000;
				const int64_t credit = prime + std::llround((std::max)(0,n-3)*1.0e9/compositor);
				const auto due = clock.DeadlineNs(1,1,pts,1000000,callback,capture,4,false);
				if (std::abs(due-origin-std::llround((n+4)*1.0e9/capture))>501)
					Assert::Fail(L"Capture timestamp drifted");
				last = (std::max)((std::max)(last,credit),due);
				if (n<4 && last-prime>501) Assert::Fail(L"Initial prime was throttled");
				const int reserve = 8 + static_cast<int>((last-prime)*capture/1.0e9) - n - 1;
				if (n>=4 && (reserve<3 || reserve>5)) Assert::Fail(L"Reserve escaped the phase margin");
			}
		}

		TEST_METHOD(CaptureDeadlinesFollowHardwareAndResetAtBoundaries)
		{
			CaptureDeliveryClock clock;
			Assert::AreEqual<int64_t>(1000000000,clock.DeadlineNs(1,1,10,1000000,1000000000,60,0,false));
			Assert::AreEqual<int64_t>(1016667000,clock.DeadlineNs(1,1,16677,1000000,1020000000,60,0,false));
			Assert::AreEqual<int64_t>(1030000000,clock.DeadlineNs(2,1,33343,1000000,1030000000,60,0,false));
			Assert::AreEqual<int64_t>(1050000000,clock.DeadlineNs(2,2,50010,1000000,1050000000,60,0,false));
			Assert::AreEqual<int64_t>(1070000000,clock.DeadlineNs(2,2,66677,1000000,1070000000,60,0,true));
			Assert::AreEqual<int64_t>(0,clock.DeadlineNs(2,2,66677,0,1070000000,60,0,false));
		}

        TEST_METHOD(AdmissionSettlementAndRecoveryRespectTheSameHardwareCapacity)
        {
            using namespace AlphaQueuePolicy;
            for (size_t reserve=1;reserve<=10;++reserve)
            for (size_t slots=0;slots<=8;++slots)
            for (size_t capacity=1;capacity<=16;++capacity) {
                const bool fits = reserve>=2 && slots>=2 && reserve+slots<=capacity;
                Assert::IsTrue(CanMaintainReserve(reserve,slots,capacity)==fits);
                Assert::AreEqual(reserve+size_t(fits),AdmissionDepth(reserve,capacity,slots,true));
                ReserveSettlement settlement;
                settlement.Begin(reserve,slots,capacity);
                Assert::IsTrue(bool(settlement.remaining)==fits);
                Assert::AreEqual<size_t>(fits ? 1 : 2,RecoveryWithReserve(2,reserve+2,reserve,capacity,slots));
                Assert::IsTrue(FreshStartEligible(reserve,reserve,slots,capacity,reserve,60,true)==
                    (fits && slots==3));
            }
            Assert::IsFalse(CanMaintainReserve((std::numeric_limits<size_t>::max)(),3,8));
        }

        TEST_METHOD(PreviewRestoreSettlesOnceOnlyAfterPersistentExcessAtNormalCadence)
        {
            for (double hz : {23.976,24.0,25.0,29.97,30.0,50.0,59.94,60.0,120.0}) {
                const auto period = 1000.0 / hz;
                AlphaQueuePolicy::ReserveSettlement s;
                s.BeginPreviewRestore(4,8);
                for (double cycle : {0.1,2.0,1.0,1.0,1.0,2.0})
                    Assert::AreEqual<size_t>(0,s.ObservePreview(4,5,6,period*cycle,period));
                for (int i=0;i<3;++i)
                    Assert::AreEqual<size_t>(0,s.ObservePreview(4,5,6,period,period));
                Assert::AreEqual<size_t>(2,s.ObservePreview(4,5,6,period,period));
                for (int i=0;i<30;++i)
                    Assert::AreEqual<size_t>(0,s.ObservePreview(4,5,6,period,period));
                s.BeginPreviewRestore(4,8);
                for (int i=0;i<4;++i)
                    Assert::AreEqual<size_t>(0,s.ObservePreview(4,3,4,period,period));
                Assert::AreEqual<unsigned>(0,s.remaining);
                s.BeginPreviewRestore(4,8);
                for (int i=0;i<24;++i)
                    Assert::AreEqual<size_t>(0,s.ObservePreview(4,5,5,period,period));
                Assert::AreEqual<unsigned>(0,s.remaining);
                s.BeginPreviewRestore(4,8);
                Assert::AreEqual<size_t>(0,s.ObservePreview(5,6,7,period,period));
                Assert::AreEqual<unsigned>(0,s.remaining);
                s.BeginPreviewRestore(4,4);
                Assert::AreEqual<unsigned>(0,s.remaining);
                s.BeginPreviewRestore(1,8);
                Assert::AreEqual<unsigned>(0,s.remaining);
                s.Begin(4,3,8);
                Assert::IsFalse(s.previewRestore);
            }
        }

        TEST_METHOD(MatchedDirectAutoBypassAccountsForTimeoutWithoutCaptureSettlement)
        {
            using Credit = DxgiFlipQueue::LateCredit;
            // Epson startup, source 9: 20.638 ms wait, 20.590 ms work.
            // The late signal is already available when source 10 arrives.
            for (double hz : {24000.0/1001, 24.0, 25.0, 30000.0/1001, 50.0, 60000.0/1001, 60.0}) {
                Credit c;
                const bool direct = Credit::DirectSubmission(hz, hz * 1.00002, false, false);
                Assert::IsTrue(direct);
                c.Submitted(direct, true, S_OK);
                Assert::IsFalse(c.Consume(WAIT_TIMEOUT));
                Assert::IsTrue(c.Consume(WAIT_OBJECT_0));
                Assert::IsFalse(c.Consume(WAIT_OBJECT_0));
                c.Submitted(direct, false, S_OK);
                Assert::IsFalse(c.owed || c.recovering);
                Assert::IsFalse(Credit::DirectSubmission(hz,hz,true,false));
                Assert::IsFalse(Credit::DirectSubmission(hz,hz,false,true));
                Assert::IsFalse(Credit::DirectSubmission(hz,0,false,false));
                Assert::IsFalse(Credit::DirectSubmission(0,hz,false,false));
            }
            Assert::IsFalse(Credit::DirectSubmission(23.976,24.0,false,false));
            Assert::IsFalse(Credit::DirectSubmission(59.94,60.0,false,false));
        }

        TEST_METHOD(Native60LateCreditRequiresAnActualMatchedProgressiveSingleOutput)
        {
            using Credit = DxgiFlipQueue::LateCredit;
            MotionConfig::Settings motion;
            motion.filmFi = motion.filmFiSports = true;
            motion.filmFiSportsFps = 60;
            const auto eligible = [&](double source, double display) {
                return Credit::Native60Submission(source, display, motion, true, true, 1, false);
            };
            for (const char* mode : {"standard", "native_ultra", "native_five",
                                    "native_adaptive", "native_five_adaptive"}) {
                motion.filmFiSportsMode = mode;
                Assert::IsTrue(eligible(60000.0/1001, 59.951));
                Assert::IsTrue(eligible(60.0, 60.0));
            }
            for (double hz : {0.0, 24.0, 30.0, 50.0, 120.0})
                Assert::IsFalse(eligible(hz, hz));
            Assert::IsFalse(eligible(0, 60)); // repeat, failed draw or interlaced input
            Assert::IsFalse(eligible(60, 0));
            Assert::IsFalse(eligible(59.94, 60));
            Assert::IsFalse(eligible(60, 59.94));
            Assert::IsFalse(Credit::Native60Submission(60, 60, motion, false, true, 1, false));
            Assert::IsFalse(Credit::Native60Submission(60, 60, motion, true, false, 1, false));
            Assert::IsFalse(Credit::Native60Submission(60, 60, motion, true, true, 0, false));
            Assert::IsFalse(Credit::Native60Submission(60, 60, motion, true, true, 2, false));
            Assert::IsFalse(Credit::Native60Submission(60, 60, motion, true, true, 1, true));
            motion.filmFi = false;
            Assert::IsFalse(eligible(60, 60));
            motion.filmFi = true;
            motion.filmFiSports = false;
            Assert::IsFalse(eligible(60, 60));
            motion.filmFiSports = true;
            for (int fps : {20, 30}) {
                motion.filmFiSportsFps = fps;
                Assert::IsFalse(eligible(60, 60));
            }
        }

        TEST_METHOD(Native60ReconcilesOneSuccessfulTimeoutWithoutChainingFallbacks)
        {
            using Credit = DxgiFlipQueue::LateCredit;
            MotionConfig::Settings motion;
            motion.filmFi = motion.filmFiSports = true;
            motion.filmFiSportsFps = 60;
            const bool native = Credit::Native60Submission(59.94, 59.94, motion, true, true, 1, false);
            Assert::IsTrue(native);
            Assert::IsFalse(Credit::DirectSubmission(59.94, 59.94, true, false));
            Credit credit;
            credit.Submitted(native, false, S_OK);
            Assert::IsFalse(credit.Consume(WAIT_OBJECT_0));
            for (HRESULT failed : {HRESULT(DXGI_STATUS_OCCLUDED), HRESULT(DXGI_ERROR_DEVICE_REMOVED)}) {
                credit.Submitted(native, true, failed);
                Assert::IsFalse(credit.Consume(WAIT_OBJECT_0));
            }
            credit.Submitted(native, true, S_OK);
            Assert::IsFalse(credit.Consume(WAIT_TIMEOUT));
            Assert::IsFalse(credit.Consume(WAIT_OBJECT_0 + 1)); // upload notification
            Assert::IsTrue(credit.Consume(WAIT_OBJECT_0));
            Assert::IsFalse(credit.Consume(WAIT_OBJECT_0));
            // No new slot by the original watchdog deadline. The fallback
            // used during recovery cannot start another repayment cycle.
            credit.Submitted(native, true, S_OK);
            Assert::IsFalse(credit.owed || credit.recovering);
            Assert::IsFalse(credit.Consume(WAIT_OBJECT_0));
            credit.Submitted(native, false, S_OK);
            credit.Submitted(native, true, S_OK);
            Assert::IsTrue(credit.Consume(WAIT_OBJECT_0));
            credit.Submitted(native, false, S_OK);
            Assert::IsFalse(credit.owed || credit.recovering);
        }

        TEST_METHOD(Native60DoubleTimeoutOnlyRetiresAnImmediateSignalOnce)
        {
            using Credit = DxgiFlipQueue::LateCredit;
            // 3080 trace, submissions 11926 and 11927: 30.201 and 22.785 ms
            // watchdogs, with a ready signal (0.002 ms) on the following wait.
            for (auto probe : {DWORD(WAIT_OBJECT_0), DWORD(WAIT_TIMEOUT), DWORD(WAIT_FAILED)}) {
                Credit c;
                c.Submitted(true, true, S_OK, true);
                Assert::IsTrue(c.Consume(WAIT_OBJECT_0));
                c.Submitted(true, true, S_OK, true);
                Assert::IsTrue(c.immediateOnly && !c.owed && !c.recovering);
                Assert::IsFalse(c.Consume(WAIT_OBJECT_0));
                Assert::IsTrue(c.ProbeResult(probe) == (probe == WAIT_OBJECT_0));
                Assert::IsFalse(c.ProbeResult(WAIT_OBJECT_0));
                Assert::IsFalse(c.immediateOnly || c.owed);
                c.Submitted(true, probe == WAIT_OBJECT_0, S_OK, true);
                Assert::IsFalse(c.immediateOnly || c.owed || c.recovering);
            }
        }

        TEST_METHOD(Native60DoubleTimeoutCannotCrossModesFailuresOrNormalPresents)
        {
            using Credit = DxgiFlipQueue::LateCredit;
            for (bool first : {false,true}) for (bool second : {false,true})
            for (auto hr : {HRESULT(S_OK), HRESULT(DXGI_STATUS_OCCLUDED), HRESULT(DXGI_ERROR_DEVICE_REMOVED)})
            for (bool timeout : {false,true}) {
                Credit c;
                c.Submitted(true, true, S_OK, first);
                Assert::IsTrue(c.Consume(WAIT_OBJECT_0));
                c.Submitted(true, timeout, hr, second);
                Assert::IsTrue(c.immediateOnly == (first && second && timeout && hr == S_OK));
                c = {};
                Assert::IsFalse(c.ProbeResult(WAIT_OBJECT_0));
            }
        }

        TEST_METHOD(LateSlotSettlementRequiresMatchedOutputAndPersistentSurplus)
        {
            using Credit = DxgiFlipQueue::LateCredit;
            for (double hz : {23.976,29.97,59.94})
                Assert::IsFalse(Credit::Eligible(hz,std::round(hz)));
            Assert::IsFalse(Credit::Eligible(0,0));
            for (double hz : {10.0,23.976,24.0,25.0,29.97,30.0,48.0,50.0,59.94,60.0,100.0,120.0,240.0}) {
                Credit credit;
                credit.Submitted(Credit::Eligible(hz,hz),true,S_OK);
                AlphaQueuePolicy::ReserveSettlement reserve;
                Assert::IsTrue(credit.Consume(WAIT_OBJECT_0));
                reserve.Begin(4,3,8);
                Assert::IsFalse(credit.Consume(WAIT_OBJECT_0));
                for (int i=0;i<3;++i) Assert::AreEqual<size_t>(0,reserve.Observe(4,5,5,true));
                Assert::AreEqual<size_t>(1,reserve.Observe(4,5,5,true));
                Assert::AreEqual<unsigned>(0,reserve.remaining);
            }
        }

        TEST_METHOD(OrdinarySlowRefreshDoesNotChainTimeoutRecoveriesOrDropAHealthySource)
        {
            for (double hz : {23.976,24.0,25.0,29.97,30.0,48.0,50.0,59.94,60.0}) {
                DxgiFlipQueue::LateCredit credit;
                const bool matched=credit.Eligible(hz,hz);
                credit.Submitted(matched,true,S_OK);
                Assert::IsTrue(credit.Consume(WAIT_OBJECT_0));
                // A second watchdog fallback instead of the next slot
                // must restore conventional admission, even if successful.
                credit.Submitted(matched,true,S_OK);
                Assert::IsFalse(credit.Consume(WAIT_OBJECT_0));
                credit.Submitted(matched,false,S_OK);
                Assert::IsFalse(credit.Consume(WAIT_OBJECT_0));
                credit.Submitted(matched,true,S_OK);
                Assert::IsTrue(credit.Consume(WAIT_OBJECT_0));
                AlphaQueuePolicy::ReserveSettlement reserve;
                reserve.Begin(4,3,8);
                for (int i=0;i<24;++i) Assert::AreEqual<size_t>(0,reserve.Observe(4,4,5,true));
                Assert::AreEqual<unsigned>(0,reserve.remaining);
            }
        }

        TEST_METHOD(TimeoutAccountsOnlyOneSuccessfulUncreditedSubmission)
        {
            DxgiFlipQueue::LateCredit credit;
            for (bool trial : {false,true}) for (bool timeout : {false,true})
                for (HRESULT result : {HRESULT(S_OK), HRESULT(DXGI_STATUS_OCCLUDED), HRESULT(E_FAIL)}) {
                    credit.Submitted(trial,timeout,result);
                    Assert::IsFalse(credit.Consume(WAIT_TIMEOUT));
                    Assert::IsFalse(credit.Consume(WAIT_FAILED));
                    Assert::IsTrue(credit.Consume(WAIT_OBJECT_0)==(trial && timeout && result==S_OK));
                    Assert::IsFalse(credit.Consume(WAIT_OBJECT_0));
                }
            credit={};
            credit.Submitted(true,true,S_OK);
            credit.Submitted(true,true,S_OK);
            Assert::IsTrue(credit.Consume(WAIT_OBJECT_0));
            Assert::IsFalse(credit.Consume(WAIT_OBJECT_0));
            credit.Submitted(true,true,S_OK);
            credit={};
            Assert::IsFalse(credit.Consume(WAIT_OBJECT_0));
        }

        TEST_METHOD(MatchedSourceAdmissionLeavesConfiguredFutureReserve)
        {
            using namespace AlphaQueuePolicy;
            Assert::AreEqual<size_t>(4,AdmissionDepth(4,8,3,false));
            Assert::AreEqual<size_t>(1,AdmissionDepth(1,8,3,true));
            Assert::AreEqual<size_t>(4,AdmissionDepth(4,6,3,true));
            Assert::AreEqual<size_t>(4,AdmissionDepth(4,8,1,true));
            for (size_t slots : {2u,3u,4u}) {
                const size_t threshold = AdmissionDepth(4,8,slots,true);
                Assert::AreEqual<size_t>(5,threshold);
                for (int epoch=0;epoch<5;++epoch) {
                    size_t depth=StartupStock(4,4,slots,8);
                    for (int burst=0; burst<8; ++burst)
                        if (CanDequeuePrepared(depth,threshold,false,true,true,false)) --depth;
                    Assert::AreEqual<size_t>(4,depth);
                    for (int n=0; n<1000; ++n) {
                        Assert::IsFalse(CanDequeuePrepared(depth,threshold,false,true,true,false));
                        ++depth;
                        Assert::IsTrue(CanDequeuePrepared(depth,threshold,false,true,true,false));
                        --depth;
                    }
                }
            }
        }

        TEST_METHOD(FreshStartPreservesLookaheadAndExplicitQueuePolicies)
        {
            using AlphaQueuePolicy::FreshStartEligible;
            Assert::IsTrue(FreshStartEligible(4,4,3,8,4,60000.0/1001,true));
            Assert::IsTrue(FreshStartEligible(4,4,3,7,4,60,true));
            for (auto rate : {23.976,24.0,50.0,120.0})
                Assert::IsFalse(FreshStartEligible(4,4,3,8,4,rate,true));
            Assert::IsFalse(FreshStartEligible(4,4,3,8,4,60,false));
            Assert::IsFalse(FreshStartEligible(4,5,3,8,4,60,true));
            Assert::IsFalse(FreshStartEligible(4,4,2,8,4,60,true));
            Assert::IsFalse(FreshStartEligible(4,4,3,8,5,60,true));
            Assert::IsFalse(FreshStartEligible(4,4,3,6,4,60,true));
        }

        TEST_METHOD(ReprimeChangesOnlyFirstReleaseAndPreservesSteadyReserve)
        {
            using namespace AlphaQueuePolicy;
            for (size_t reserve=2;reserve<=8;++reserve) {
                const size_t cap=reserve+3;
                for (bool reuse : {false,true}) {
                    const auto start=FreshStartStock(reserve,reuse);
                    Assert::IsTrue(start<=StartupStock(reserve,reserve,3,cap));
                    Assert::AreEqual(reserve+(reuse?3u:2u),start);
                    Assert::IsFalse(CanDequeue(start-1,start,true,true));
                    Assert::IsTrue(CanDequeue(start,start,true,false));
                    Assert::AreEqual(reserve+1,AdmissionDepth(reserve,cap,3,true));
                }
            }
        }

        TEST_METHOD(StartupRetiresOnlyAProvenStalePrefixBeforeFirstPreview)
        {
            struct Sample {
                struct { uint64_t sourceFormatGeneration=3; } activePictureIdentity;
                struct { bool gap=false; bool IsSourceDiscontinuity() const { return gap; } } frame;
                uint64_t generation=4, sourceSequence=0;
                bool cadenceRepeat=false, conversionFailed=false, converted=true;
                int64_t callbackQpc=0;
            };
            std::deque<Sample> q;
            const auto retire=[&](int64_t now) {
                return AlphaQueuePolicy::StaleStartupPrefix(q,6,4,60,now,6000,true);
            };
            for (int n=1;n<=8;++n) {
                q.emplace_back();
                q.back().sourceSequence=n;
                q.back().callbackQpc=n*100;
                Assert::AreEqual(size_t(n>6?n-6:0),retire(n*100+1));
            }
            Assert::AreEqual(size_t(0),retire(901));
            Assert::AreEqual(size_t(0),retire(799));
            const auto original=q;
            auto reject=[&]() { Assert::AreEqual(size_t(0),retire(801)); q=original; };
            q[2].converted=false; reject();
            q[1].sourceSequence++; reject();
            q[1].conversionFailed=true; reject();
            q[2].frame.gap=true; reject();
            q[4].activePictureIdentity.sourceFormatGeneration++; reject();
            q[6].generation++; reject();
            q[7].cadenceRepeat=true; reject();
            q[3].callbackQpc=399-60; reject();
            for (int i=0;i<8;++i) q[i].callbackQpc=200+i*85;
            Assert::AreEqual(size_t(0),retire(801));
        }

        TEST_METHOD(LateSignalObservationPreservesProvenReserveUnlessExcessIsPending)
        {
            AlphaQueuePolicy::ReserveSettlement s;
            s.Begin(4,3,10);
            Assert::IsFalse(s.BlocksObservedReserve(4));
            Assert::IsTrue(s.BlocksObservedReserve(3));
            Assert::IsTrue(s.Observe(4,5,5,true)==0);
            Assert::IsTrue(s.BlocksObservedReserve(4));
            Assert::IsTrue(s.Observe(4,4,5,true)==0);
            Assert::IsFalse(s.BlocksObservedReserve(4));
            s.BeginPreviewRestore(4,10);
            Assert::IsTrue(s.BlocksObservedReserve(s.target));
        }

        TEST_METHOD(ReserveSettlementOnlyActsOnPersistentExcessOnce)
        {
            using namespace AlphaQueuePolicy;
            ReserveSettlement s;
            for (size_t after : {3u,4u,5u,6u}) {
                s.Begin(4,3,8);
                for (unsigned i=0; i<3; ++i)
                    Assert::AreEqual<size_t>(0,s.Observe(4,after,after+1,true));
                Assert::AreEqual<size_t>(after>4 ? after-4 : 0,s.Observe(4,after,after,true));
                for (int i=0; i<120; ++i)
                    Assert::AreEqual<size_t>(0,s.Observe(4,6,6,true));
            }
        }

        TEST_METHOD(ReserveSettlementExpiresOnWobbleAndResetsOnNewTarget)
        {
            using namespace AlphaQueuePolicy;
            ReserveSettlement s;
            s.Begin(4,3,8);
            for (int i=0; i<90; ++i)
                Assert::AreEqual<size_t>(0,s.Observe(4,i<24 && i%3==1 ? 4 : 5,5,true));
            Assert::AreEqual<unsigned>(0,s.remaining);
            s.Begin(4,3,8);
            for (int i=0; i<4; ++i)
                Assert::AreEqual<size_t>(0,s.Observe(4,5,5,i!=2));
            Assert::AreEqual<size_t>(0,s.Observe(3,5,5,true));
            Assert::AreEqual<unsigned>(0,s.remaining);
            s.Begin(4,3,8);
            for (size_t depth : {6u,5u,6u})
                Assert::AreEqual<size_t>(0,s.Observe(4,depth,depth,true));
            Assert::AreEqual<size_t>(1,s.Observe(4,6,6,true));
            s.Begin(4,3,6);
            Assert::AreEqual<unsigned>(0,s.remaining);
            s.Begin(1,3,8);
            Assert::AreEqual<unsigned>(0,s.remaining);
        }

        TEST_METHOD(ReserveRecoveryProtectsOneSourceDuringDxgiRefill)
        {
            using namespace AlphaQueuePolicy;
            // Recorded post-stall sizes and original stale-age / stall decisions.
            Assert::AreEqual<size_t>(1,RecoveryWithReserve(2,8,4,8,3));
            Assert::AreEqual<size_t>(1,RecoveryWithReserve(2,6,4,8,3));
            Assert::AreEqual<size_t>(1,RecoveryWithReserve(1,5,4,8,3));
            Assert::AreEqual<size_t>(0,RecoveryWithReserve(0,5,4,8,3));
            Assert::AreEqual<size_t>(2,RecoveryWithReserve(2,6,4,6,3));
            Assert::AreEqual<size_t>(2,RecoveryWithReserve(2,6,4,8,1));
            for (size_t n=1;n<=16;++n) for (size_t retire=0;retire<=n;++retire) {
                const auto keep=RecoveryWithReserve(retire,n,4,16,3);
                Assert::IsTrue(keep<=retire && retire-keep<=1 && (!retire || keep));
            }
        }

		TEST_METHOD(StartupStocksBothStagesOnceWithinHardCapacity)
		{
			using namespace AlphaQueuePolicy;
			Assert::AreEqual<size_t>(8, StartupStock(4,4,4,8));
			Assert::AreEqual<size_t>(8, StartupStock(4,2,4,16));
			Assert::AreEqual<size_t>(10, StartupStock(4,6,4,16));
			Assert::AreEqual<size_t>(4, StartupStock(4,4,4,4));
			Assert::AreEqual<size_t>(4, StartupStock(4,6,0,16));
			Assert::AreEqual<size_t>(1, StartupStock(4,4,4,1));
			for (size_t depth=1; depth<=8; ++depth) {
				const auto stock = StartupStock(4,4,depth,16);
				Assert::IsFalse(CanDequeuePrepared(stock-1,stock,true,true,true,false,true));
				Assert::IsFalse(CanDequeuePrepared(stock,stock,true,true,false,false,true));
				Assert::IsTrue(CanDequeuePrepared(stock,stock,true,true,true,false,true));
				for (size_t left=stock-1;left>=4;--left) {
					const auto keep = TransferTarget(4,left,16);
					Assert::IsFalse(ShouldRecoverBacklog(left,keep,1000.0,5.0,59.94));
				}
				Assert::IsTrue(ShouldRecoverBacklog(7,TransferTarget(4,0,16),120.0,5.0,59.94));
				Assert::IsTrue(CanDequeuePrepared(1,4,false,true,true,false,true));
			}
		}

		TEST_METHOD(FourHoursWithMatchedClocksAndBurstyCallbacksPreserveSourceOrder)
		{
			using namespace AlphaQueuePolicy;
			// Deterministic FIFO model. DXGI retires one frame per display
			// tick. Inject a delayed pair of HDMI callbacks and a delayed
			// renderer independently, then let each stage spend its reserve.
			for (int ppm : {-2, 0, 2}) {
				const size_t stock = StartupStock(4,4,4,8);
				std::deque<uint64_t> input, flips;
				uint64_t captured=0, shown=0;
				for (size_t n=0;n<stock;++n) input.push_back(++captured);
				int phase=0;
				for (int tick=0; tick<=864000; ++tick) {
					if (tick) {
						if (flips.empty() || flips.front()!=++shown) Assert::Fail(L"Display underflow or reordered source");
						flips.pop_front();
						int arrivals = tick%6300==50 ? 0 : tick%6300==51 ? 2 : 1;
						phase+=ppm;
						if (phase>=1000000) { ++arrivals; phase-=1000000; }
						if (phase<=-1000000) { --arrivals; phase+=1000000; }
						while (arrivals-->0) input.push_back(++captured);
					}
					if (input.size()>8) Assert::Fail(L"Input capacity exceeded");
					if (tick%997==20) continue;
					while (flips.size()<4 && CanDequeuePrepared(input.size(),tick?4:stock,
						!tick && flips.empty(),true,true,false,true)) {
						flips.push_back(input.front());
						input.pop_front();
					}
					if (!tick) Assert::AreEqual<size_t>(4,input.size());
				}
				Assert::AreEqual<uint64_t>(864000,shown);
				Assert::AreEqual<uint64_t>(captured,shown+input.size()+flips.size());
			}
		}

		TEST_METHOD(IndependentFlipSlotsCoverBurstyCaptureAndResetWithoutSourceReuse)
		{
			using AlphaQueuePolicy::CanDequeuePrepared;
			for (size_t capacity : {1u, 2u, 3u, 8u})
			{
				std::deque<int> input, output;
				int captured=0, shown=0;
				for (int i=0;i<9;++i) input.push_back(++captured);
				bool startup=true;
				for (int tick=0;tick<1200;++tick)
				{
					if (tick) {
						Assert::IsFalse(output.empty());
						Assert::AreEqual(++shown,output.front());
						output.pop_front();
						// A delayed callback followed by a pair leaves the mean rate intact.
						const int count=tick%20==4?0:tick%20==5?2:1;
						for (int i=0;i<count;++i) input.push_back(++captured);
					}
					while (output.size()<capacity &&
						CanDequeuePrepared(input.size(),9,startup,true,true,false,true)) {
						output.push_back(input.front()); input.pop_front(); startup=false;
					}
					Assert::IsTrue(output.size()<=capacity);
					Assert::AreEqual(9u-(tick%20==4?1u:0u),static_cast<unsigned>(input.size()+output.size()));
				}
				Assert::IsFalse(CanDequeuePrepared(input.size(),9,true,true,true,false,true));
			}
		}

		TEST_METHOD(SettledAdvanceUsesPreparedHeadAndSuccessorWithAnUnconvertedArrival)
		{
			using namespace AlphaQueuePolicy;
			for (size_t reserve : {3u, 4u, 6u, 9u}) {
				for (size_t queued : {reserve, reserve+1}) {
					const auto window = ConversionPreparationDepth(queued, reserve, true);
					Assert::IsTrue(SettledAdvanceReady(queued, reserve,
						[](size_t) { return true; }, [=](size_t n) { return n < window; }));
					for (size_t missing=0; missing<queued; ++missing) {
						Assert::IsTrue(SettledAdvanceReady(queued, reserve,
							[](size_t) { return true; }, [=](size_t n) { return n!=missing; }) == (missing>=3));
						Assert::IsFalse(SettledAdvanceReady(queued, reserve,
							[=](size_t n) { return n!=missing; }, [](size_t) { return true; }));
					}
				}
			}
			const auto valid=[](size_t) { return true; };
			Assert::IsFalse(SettledAdvanceReady(2,2,valid,valid));
			Assert::IsFalse(SettledAdvanceReady(5,6,valid,valid));
			Assert::IsFalse(SettledAdvanceReady(8,6,valid,valid));
		}

		TEST_METHOD(PlanarConversionPreparesTheNextHandoffOnlyFromAvailableFrames)
		{
			using namespace AlphaQueuePolicy;
			for (size_t depth : {0u, 1u, 2u, 3u, 4u, 9u}) {
				const auto target = NormalizeDesiredDepth(depth);
				for (size_t queued = 0; queued <= 12; ++queued) {
					const auto ordinary = (std::min)(queued, target);
					Assert::AreEqual(ordinary, ConversionPreparationDepth(queued, depth, false));
					const auto prepared = ConversionPreparationDepth(queued, depth, true);
					Assert::IsTrue(prepared <= queued && prepared >= ordinary);
					if (queued >= 3) Assert::IsTrue(prepared - 1 >= 2);
					if (target >= 3) Assert::AreEqual(ordinary, prepared);
					else Assert::IsTrue(prepared <= 3);
				}
			}
		}

		TEST_METHOD(ConversionWorkerPreparesOnlyThePresentationWindow)
		{
			Assert::AreEqual<size_t>(0,
				AlphaQueuePolicy::ConversionPreparationDepth(0, 9));
			Assert::AreEqual<size_t>(5,
				AlphaQueuePolicy::ConversionPreparationDepth(5, 9));
			Assert::AreEqual<size_t>(9,
				AlphaQueuePolicy::ConversionPreparationDepth(32, 9));
		}

		TEST_METHOD(DeliveryWaitsForPreparedHeadWithoutChangingReserve)
		{
			Assert::IsFalse(AlphaQueuePolicy::CanDequeuePrepared(
				9, 9, false, true, false, false));
			Assert::IsTrue(AlphaQueuePolicy::CanDequeuePrepared(
				9, 9, false, true, true, false));
			Assert::IsTrue(AlphaQueuePolicy::CanDequeuePrepared(
				9, 9, false, true, false, true));
			Assert::IsTrue(AlphaQueuePolicy::CanDequeuePrepared(
				9, 9, false, false, false, false));
			Assert::IsFalse(AlphaQueuePolicy::CanDequeuePrepared(
				8, 9, false, true, true, false));
		}

		TEST_METHOD(RenderStallThresholdScalesWithFramePeriod)
		{
			Assert::AreEqual(50.0,
				AlphaQueuePolicy::RenderStallThresholdMs(59.94), 0.01);
			Assert::AreEqual(83.42,
				AlphaQueuePolicy::RenderStallThresholdMs(23.976), 0.01);
		}

		TEST_METHOD(AgeRecoveryRechecksEachHeadAtThe092836Incident)
		{
			struct Item { double age; bool cadenceRepeat = false; };
			// Logged endpoints, intermediate ages reconstructed at regular cadence.
			std::deque<Item> q{{100.428},{83.745},{67.062},{50.588},{33.7},{17.0},{0.3}};
			auto age = [](const Item& item){ return item.age; };
			auto retire = [&] { return AlphaQueuePolicy::RecoveryDropCount(q,4,7.390,59.941137,age); };
			Assert::AreEqual<size_t>(1,retire());
			q[0].age = 99.999;
			Assert::AreEqual<size_t>(0,retire());
			q[0].age = 100.0;
			Assert::AreEqual<size_t>(1,retire());
			q[0].age = 118;
			q[1].age = 101;
			Assert::AreEqual<size_t>(2,retire());
			q[1].cadenceRepeat = true;
			Assert::AreEqual<size_t>(1,retire());
			q[0].cadenceRepeat = true;
			Assert::AreEqual<size_t>(0,retire());
			Assert::AreEqual<size_t>(3,AlphaQueuePolicy::RecoveryDropCount(q,4,50.0,59.941137,age));
			Assert::AreEqual<size_t>(0,AlphaQueuePolicy::RecoveryDropCount(q,7,500.0,59.941137,age));
		}

		TEST_METHOD(AgeRecoveryRespectsRateAndStartupReserve)
		{
			using namespace AlphaQueuePolicy;
			struct Item { double age; bool cadenceRepeat = false; };
			for (double hz : {23.976,24.0,25.0,29.97,30.0,50.0,59.94,60.0,120.0,144.0}) {
				const auto limit = StaleBacklogAgeThresholdMs(hz,4);
				std::deque<Item> q{{limit+0.1},{limit-0.1},{10},{9},{8},{7},{6}};
				auto age = [](const Item& item){return item.age;};
				Assert::AreEqual<size_t>(1,RecoveryDropCount(q,4,5,hz,age));
				Assert::AreEqual<size_t>(0,RecoveryDropCount(q,TransferTarget(4,7,8),1000,hz,age));
				Assert::AreEqual<size_t>(3,RecoveryDropCount(q,4,RenderStallThresholdMs(hz),hz,age));
				for (auto& item:q) item.age=limit;
				Assert::AreEqual<size_t>(3,RecoveryDropCount(q,4,5,hz,age));
			}
		}

        TEST_METHOD(CoveredSlotTimeoutKeeps75882AndCatchesUpWithoutWaiting)
        {
            // 16:03:39. Seven known observations only; the following four
            // submission times are used solely to test the counterfactual.
            using namespace AlphaQueuePolicy;
            const double p=16.683;
            const double gaps[]={16.884,16.859,16.925,15.918,17.203,17.217,41.935};
            const double ages[]={68.348,68.536,68.440,68.393,68.331,68.331,95.193};
            AlphaRecoveryHistory h;
            AlphaRecoveryHistory::Row r{};
            r.generation=1; r.epoch=3; r.stats=true;
            auto emit=[](const AlphaRecoveryHistory::Row&){};
            for (unsigned i=0;i<7;++i) {
                r.serial=r.source=75875+i; r.gap=gaps[i]; r.oldest=ages[i];
                r.depth=i==6?6:5; r.displayed=75871+i+(i==6);
                r.sync=r.refresh=3341758+i+(i==6);
                r.slotTimeout=r.bypass=i==6; r.credit=i==6?20.544:10.0; r.swap=0.133;
                h.Push(r,emit);
            }
            struct Item { uint64_t source; double arrival; bool cadenceRepeat=false; };
            std::deque<Item> q;
            for (unsigned i=0;i<6;++i) q.push_back({75882+i,-100.091+i*p});
            double now=0;
            auto age=[&](const Item& item){return now-item.arrival;};
            const double hz=1000.0/p;
            Assert::AreEqual<size_t>(1,RecoveryDropCount(q,4,4.896,hz,age));
            Assert::IsFalse(h.CanKeepReadyHead(1,3,75881,75882,6,4,8,100.091,p,4.896));
            Assert::IsTrue(h.CanKeepAfterCoveredGap(1,3,r.serial,q.front().source,q.size(),4,8,
                age(q.front()),StaleBacklogAgeThresholdMs(hz,4),p,4.896));
            // A sixth period elapsed just before the sample. Model the next
            // arrival immediately and then at the source rate, never delaying a dequeue.
            unsigned arrived=0;
            const double dt[]={4.928,8.782,9.761,16.976};
            for (unsigned i=0;i<4;++i) {
                now+=dt[i];
                while (arrived*p<=now) {
                    q.push_back({75888+arrived,arrived*p}); ++arrived;
                    Assert::IsTrue(q.size()<8);
                }
                Assert::AreEqual<uint64_t>(75882+i,q.front().source);
                q.pop_front();
                Assert::AreEqual<size_t>(0,RecoveryDropCount(q,4,5.0,hz,age));
            }
            Assert::AreEqual<size_t>(5,q.size());
            Assert::AreEqual(40.447,now,0.001);
            Assert::AreEqual(73.806,age(q.front()),0.005);
            ++r.serial; ++r.source; r.displayed+=2; r.refresh+=2; r.sync+=2;
            h.Push(r,emit);
            Assert::IsFalse(h.CanKeepAfterCoveredGap(1,3,r.serial,r.source+1,6,4,8,100.091,100,p,4.896));
        }

        TEST_METHOD(CoveredSlotTimeoutRejectsUnsafeRecovery)
        {
            for (double hz:{23.976,24.0,25.0,29.97,30.0,50.0,59.94,60.0,120.0,144.0}) {
                const double p=1000.0/hz;
                const double limit=AlphaQueuePolicy::StaleBacklogAgeThresholdMs(hz,4);
                for (int fault=0;fault<20;++fault) {
                    AlphaRecoveryHistory h;
                    for(unsigned i=0;i<7;++i){
                        AlphaRecoveryHistory::Row r{};
                        r.generation=1; r.epoch=3; r.stats=true; r.serial=r.source=100+i;
                        r.displayed=r.sync=r.refresh=80+i+(i==6);
                        r.credit=1.2*p; r.swap=0.1; r.depth=i==6?6:5;
                        r.oldest=i==6?limit-0.25*p:4*p;
                        r.gap=i==6?2.5*p:p; r.bypass=r.slotTimeout=i==6;
                        if(i==6) {
                            if(fault==1) r.stats=false;
                            if(fault==2) --r.displayed;
                            if(fault==3) ++r.sync;
                            if(fault==4) r.slotTimeout=false;
                            if(fault==5) r.gap=3.1*p;
                            if(fault==6) r.disjoint=true;
                            if(fault==7) r.swap=2*p;
                            if(fault==8) r.repeat=true;
                            if(fault==18) r.credit=0.25*p; // long gap outside slot wait
                            if(fault==19) r.credit=3*p; // impossible wait duration
                        }
                        if(fault==9 && i==3) r.bypass=true;
                        if(fault==10 && i==5) r.oldest=4.5*p;
                        if(fault==11 && i==2) r.source++;
                        h.Push(r,[](const AlphaRecoveryHistory::Row&){});
                    }
                    const bool keep=h.CanKeepAfterCoveredGap(fault==12?2:1,fault==13?4:3,
                        106,fault==14?108:107,6,4,fault==15?7:8,
                        limit+(fault==16?0.5:0.005)*p,limit,p,fault==17?3*p:0.3*p);
                    const bool localProgress=fault==0 || fault==1 || fault==2 || fault==3 || fault==6;
                    Assert::AreEqual(localProgress && limit+0.005*p<=6.125*p,keep);
                }
            }
        }

        TEST_METHOD(OneVerifiedRepeatProtects383876OnlyOnceAtTheAgeBoundary)
        {
            const double period=16.683;
            const double gaps[]={15.618,17.963,16.067,18.280,10.912,16.644,21.582};
            const double ages[]={87.135,86.857,87.146,78.805,-1,78.573,95.380};
            for(int fault=0;fault<=11;++fault) {
                AlphaRecoveryHistory h;
                for(unsigned i=0;i<7;++i) {
                    AlphaRecoveryHistory::Row r{};
                    r.generation=1; r.epoch=4; r.serial=383870+i;
                    r.source=r.serial-(i>=4 ? 1 : 0); r.repeat=i==4;
                    r.depth=r.repeat ? 0 : i==6 ? 6 : 5;
                    r.gap=gaps[i]; r.oldest=ages[i]; r.stats=true;
                    r.displayed=383867+i; r.refresh=4925678+i;
                    if(i==3) {
                        if(fault==1) r.stats=false;
                        if(fault==2) r.disjoint=true;
                        if(fault==3) ++r.refresh;
                        if(fault==4) r.repeat=true;
                        if(fault==5) r.slotTimeout=true;
                        if(fault==6) ++r.source;
                        if(fault==11) r.swap=period;
                    }
                    h.Push(r,[](const AlphaRecoveryHistory::Row&){});
                }
                const auto attempt=[&] {
                    return h.KeepAfterRepeat(1,fault==7 ? 5 : 4,383876,383876,7,4,
                        fault==8 ? 7 : 8,fault==9 ? 103.0 : 100.403,100,period,
                        fault==10 ? 50.0 : 5.021);
                };
                // Missing, disjoint, and doubled flip statistics are diagnostic only.
                Assert::AreEqual(fault<=3,attempt());
                Assert::IsFalse(attempt());
            }
        }

        TEST_METHOD(OnlyVerifiedQueueEligibilityCanExplainAnExceededSlotBudget)
        {
            AlphaRecoveryHistory::Stages s{};
            const double period=1000.0/59.941;
            Assert::IsFalse(s.WithinBudgetWithoutQueueWait(17.1,period));
            s.previewWait=11.419; s.eligibility=11.411; s.resume=0.007;
            Assert::AreEqual(5.689,s.WithoutQueueWait(17.1),0.00001);
            Assert::AreEqual(22.769,s.WithoutQueueWait(34.180),0.00001);
            Assert::AreEqual(10.0,s.WithoutQueueWait(10.0),0.00001);
            Assert::IsTrue(s.WithinBudgetWithoutQueueWait(17.1,period));
            Assert::IsFalse(s.WithinBudgetWithoutQueueWait(34.180,period));
            Assert::IsFalse(s.WithinBudgetWithoutQueueWait(15.0,period));
            s.eligibility=0; s.resume=11.411;
            Assert::IsFalse(s.WithinBudgetWithoutQueueWait(17.1,period));
            s.eligibility=12.0;
            Assert::IsFalse(s.WithinBudgetWithoutQueueWait(17.1,period));
        }

        TEST_METHOD(SubmitGapHistoryDoesNotRequireSoftwarePacing)
        {
            const double period = 1000.0 / 59.941;
            using History = AlphaRecoveryHistory;
            Assert::IsTrue(History::TraceSubmitGap(31.079, period, false, true, false, false));
            Assert::IsFalse(History::TraceSubmitGap(1.5 * period, period, false, true, false, false));
            Assert::IsFalse(History::TraceSubmitGap(41.71, period, false, false, false, false));
            Assert::IsFalse(History::TraceSubmitGap(33.37, period, false, true, true, false));
            Assert::IsFalse(History::TraceSubmitGap(33.37, period, false, true, false, true));
            Assert::IsFalse(History::TraceSubmitGap(33.37, 0.0, true, true, false, false));
            Assert::IsTrue(History::TraceSubmitGap(33.37, period, true, false, false, true));
        }

        TEST_METHOD(IncidentStagesSurviveLateGpuTimingAndQueueRecovery)
        {
            AlphaRecoveryHistory history;
            AlphaRecoveryHistory::Row row{};
            row.generation=1; row.epoch=3; row.serial=14575; row.source=14575;
            row.selectedSource=14575; row.qpcHz=10000000;
            row.gap=55.707; row.credit=21.014; row.work=34.484;
            row.stages.render=0.417; row.stages.previewWait=0.001;
            row.stages.transferFallback=true;
            row.submitQpc=4327892851258;
            row.readyQpc=row.submitQpc-343680;
            row.swapEndQpc=row.submitQpc+1160;
            size_t emitted=0;
            auto check=[&](const AlphaRecoveryHistory::Row& saved) {
                ++emitted;
                Assert::IsTrue(saved.serial==14575 && saved.selectedSource==14575);
                Assert::AreEqual("stale_age",saved.reason);
                Assert::AreEqual(0.417,saved.stages.render,0.00001);
                Assert::IsTrue(saved.stages.transferFallback && !saved.stages.transferHit);
                Assert::AreEqual(-1.0,saved.stages.preparation,0.00001);
                Assert::AreEqual(3.591,saved.gpu,0.00001);
                Assert::AreEqual(saved.work,
                    (saved.swapEndQpc-saved.readyQpc)*1000.0/saved.qpcHz,0.00001);
            };
            history.Push(row,check);
            Assert::IsTrue(history.Mark(1,14575,3000,"slot_bypass",false));
            Assert::IsTrue(history.Mark(1,14575,3000,"stale_age",true));
            history.Resolve(1,14575,14575,3.591,0.825);
            history.Resolve(2,14575,14575,99,99);
            Assert::IsTrue(emitted==0);
            history.Flush(check);
            history.Flush(check);
            Assert::IsTrue(emitted==1);
        }

        TEST_METHOD(MatchedRecoveryDoesNotDependOnCaptureWinningTheQueueLock)
        {
            // Dec 12, 13:46:43. Source 48242 was ready, with six older
            // intervals of steady progress. Replay both capture orderings.
            const double gaps[] = {17.013,16.459,17.830,15.535,16.882,16.001,18.700};
            const double ages[] = {93.062,93.055,93.420,93.103,93.065,93.140,93.263};
            const double period = 1000.0 / 59.941054;
            const double threshold = AlphaQueuePolicy::StaleBacklogAgeThresholdMs(59.941054,4);
            AlphaRecoveryHistory history;
            AlphaRecoveryHistory::Row row{};
            row.generation=1; row.epoch=3; row.depth=6;
            for (size_t i=0; i<7; ++i) {
                row.serial=row.source=48235+i;
                row.oldest=ages[i]; row.gap=gaps[i];
                history.Push(row, [](const auto&) {});
            }
            auto keep = [&](size_t depth, double age, double cycle, double matchedThreshold) {
                return history.CanKeepReadyHead(1,3,row.serial,row.source+1,depth,4,8,
                    age,period,cycle,matchedThreshold);
            };
            Assert::IsTrue(keep(6,100.048,6.783,threshold));
            Assert::IsTrue(keep(7,100.048,6.783,threshold));
            Assert::IsFalse(keep(6,100.048,6.783,0));
            Assert::IsFalse(keep(6,100.048,period,threshold));
            Assert::IsFalse(keep(6,103.0,6.783,threshold));
            Assert::IsFalse(keep(8,100.048,6.783,threshold));
            Assert::IsFalse(history.CanKeepReadyHead(1,3,48241,48242,6,4,7,100.048,period,6.783,threshold));
            Assert::IsFalse(history.CanKeepReadyHead(1,4,48241,48242,6,4,8,100.048,period,6.783,threshold));

            // The next head must earn its own keep. A slow or growing FIFO
            // must still drain even when the age is close to the boundary.
            ++row.serial; ++row.source;
            row.oldest=99.4; row.gap=period;
            history.Push(row, [](const auto&) {});
            Assert::IsFalse(keep(6,100.2,6.0,threshold));
        }

        TEST_METHOD(MatchedRecoveryStillTrimsTheRecordedSlowPresent)
        {
            // Dec 12, 13:52:18. A 19.294 ms Present left source 68313 stale.
            const double gaps[] = {16.980,17.183,16.165,17.318,16.799,16.118,22.773};
            const double ages[] = {76.707,77.052,76.684,76.757,76.654,76.776,82.098};
            AlphaRecoveryHistory history;
            for (size_t i=0; i<7; ++i) {
                AlphaRecoveryHistory::Row row{};
                row.generation=1; row.epoch=3; row.depth=5;
                row.serial=68305+i; row.source=68306+i;
                row.oldest=ages[i]; row.gap=gaps[i];
                history.Push(row, [](const auto&) {});
            }
            Assert::IsFalse(history.CanKeepReadyHead(1,3,68311,68313,7,4,8,107.617,16.683,25.516,100));
        }

        TEST_METHOD(ReadyHeadSurvivesLiveTv134430WithoutDelayingSubmissions)
        {
            using namespace AlphaQueuePolicy;
            const double period = 1000.0 / 59.941124;
            const double gaps[] = {16.187,17.300,16.542,16.522,16.891,15.958,17.075};
            const double ages[] = {82.758,83.395,82.380,82.646,82.894,82.101,83.027};
            const size_t depths[] = {5,6,5,5,6,5,5};
            AlphaRecoveryHistory history;
            auto emit = [](const AlphaRecoveryHistory::Row&){};
            AlphaRecoveryHistory::Row row{};
            row.generation=1; row.epoch=3; row.stats=true;
            for (size_t i=0; i<7; ++i) {
                row.serial=243886+i; row.source=244293+i; row.depth=depths[i];
                row.oldest=ages[i]; row.gap=gaps[i];
                row.displayed=243880+static_cast<uint32_t>(i);
                row.refresh=2841332+static_cast<uint32_t>(i);
                history.Push(row,emit);
            }
            struct Item { double age; bool cadenceRepeat=false; };
            std::deque<Item> queue{{100.106},{83.282},{66.6},{50},{33},{16},{0}};
            auto age=[](const Item& item){return item.age;};
            Assert::AreEqual<size_t>(1,RecoveryDropCount(queue,4,17.076,59.941124,age));
            auto keep=[&](size_t depth,double oldest,double cycle) {
                return history.CanKeepReadyHead(1,3,row.serial,row.source+1,depth,4,8,oldest,period,cycle);
            };
            Assert::IsTrue(keep(7,100.106,17.076));
            Assert::IsFalse(keep(8,100.106,17.076));
            Assert::IsFalse(keep(7,110,17.076));
            Assert::IsFalse(keep(7,100.106,105.400));
            Assert::IsFalse(history.CanKeepReadyHead(1,4,row.serial,244300,7,4,8,100.106,period,17.076));
            queue.push_back({0});
            Assert::AreEqual<size_t>(4,RecoveryDropCount(queue,4,105.400,59.941124,age));
            // Counterfactual steady continuation, one arrival and dequeue each period.
            for (size_t i=0; i<600; ++i) {
                ++row.source; ++row.serial; ++row.displayed; ++row.refresh;
                row.depth=6; row.oldest=5*period; row.gap=period;
                history.Push(row,emit);
                Assert::IsTrue(keep(7,6*period,period));
            }
            ++row.source; ++row.serial; ++row.displayed; row.refresh+=2;
            history.Push(row,emit);
            Assert::IsTrue(keep(7,6*period,period));
            ++row.source; ++row.serial; row.slotTimeout=true;
            history.Push(row,emit);
            Assert::IsFalse(keep(7,6*period,period));
        }

        TEST_METHOD(ReadyHeadNeedsStableProgressAtEveryRate)
        {
            for (double hz : {23.976,24.0,25.0,29.97,30.0,50.0,59.94,60.0,120.0,144.0,240.0}) {
                const double p=1000.0/hz;
                for (int fault=0; fault<8; ++fault) {
                    AlphaRecoveryHistory h;
                    for (int i=0;i<7;++i) {
                        AlphaRecoveryHistory::Row r{};
                        r.serial=10+i; r.source=100+i; r.generation=1; r.epoch=4;
                        r.depth=5; r.oldest=5*p; r.gap=p;
                        if (fault==1 && i==3) r.repeat=true;
                        if (fault==2 && i==2) r.bypass=true;
                        if (fault==3 && i==4) r.disjoint=true;
                        if (fault==4 && i==5) r.gap=2*p;
                        if (fault==5 && i==0) r.oldest=4*p;
                        if (fault==6 && i==1) r.source--;
                        if (fault==7) r.gap*=1.08;
                        h.Push(r,[](const AlphaRecoveryHistory::Row&){});
                    }
                    Assert::AreEqual(fault==0 || fault==3,h.CanKeepReadyHead(1,4,16,107,7,4,8,6*p,p,p));
                }
            }
        }

		TEST_METHOD(RecoveryHistoryEmitsBoundedContextAndOnlyMatchingGpuResults)
		{
			AlphaRecoveryHistory history;
			std::vector<AlphaRecoveryHistory::Row> log;
			auto emit = [&](const auto& row){log.push_back(row);};
			for (uint64_t n=1; n<=40; ++n) {
				AlphaRecoveryHistory::Row r{};
				r.generation=7; r.epoch=3; r.serial=n; r.source=n+50;
				history.Push(r,emit);
				if (n==18) {
					Assert::IsTrue(history.Mark(7,n,100,"gap",false));
					Assert::IsTrue(history.Mark(7,n,100,"stale_age",true));
				}
				if (n==19) Assert::IsFalse(history.Mark(7,n,120,"stale_age",true));
				if (n==22) {
					history.Resolve(7,68,18,2.5,1.5);
					history.Resolve(6,69,19,8,8);
					history.Resolve(7,90,20,8,8);
					history.Resolve(7,71,5,8,8);
				}
			}
			history.Flush(emit);
			Assert::AreEqual<size_t>(11,log.size());
			for (size_t i=0;i<log.size();++i) {
				Assert::AreEqual<uint64_t>(12+i,log[i].serial);
				Assert::AreEqual<uint64_t>(18,log[i].trigger);
				Assert::IsTrue(std::string(log[i].reason)=="stale_age");
				Assert::AreEqual(i==6?2.5:-1.0,log[i].gpu,0.001);
			}
		}

		TEST_METHOD(RecoveryHistoryIsolatesGenerationOutputAndSubmissionGaps)
		{
			AlphaRecoveryHistory history;
			std::vector<AlphaRecoveryHistory::Row> log;
			auto emit = [&](const auto& row){log.push_back(row);};
			AlphaRecoveryHistory::Row r{};
			r.generation=1; r.epoch=1; r.serial=1;
			for (int i=0; i<3; ++i) {
				history.Push(r,emit);
				Assert::IsTrue(history.Mark(r.generation,r.serial,0,"gap",false));
				++r.serial;
				if (i==0) ++r.generation;
				if (i==1) ++r.epoch;
				if (i==2) ++r.serial;
			}
			history.Push(r,emit);
			Assert::IsFalse(history.Mark(1,r.serial,3000,"old",true));
			history.Flush(emit);
			Assert::AreEqual<size_t>(3,log.size());
			for (const auto& entry:log) Assert::AreEqual(entry.serial,entry.trigger);
		}

		TEST_METHOD(BacklogRecoveryRequiresExcessDepthAndBoundedStaleness)
		{
			Assert::IsFalse(AlphaQueuePolicy::ShouldRecoverBacklog(
				2, 2, 500.0, 500.0, 59.94));
			Assert::IsFalse(AlphaQueuePolicy::ShouldRecoverBacklog(
				3, 2, 80.0, 40.0, 59.94));
			Assert::IsTrue(AlphaQueuePolicy::ShouldRecoverBacklog(
				3, 2, 80.0, 60.0, 59.94));
			Assert::IsTrue(AlphaQueuePolicy::ShouldRecoverBacklog(
				8, 2, 140.0, 20.0, 23.976));
		}

        TEST_METHOD(MotionOutputGroupingDoesNotRetireHealthyReserve)
        {
            const double sourceHz = 24000.0 / 1001.0;
            const double sourcePeriod = 1000.0 / sourceHz;
            const double displayPeriod = 1000.0 / (60000.0 / 1001.0);
            // Long/short display groups alternate. The long group can have a
            // transient sixth source; the next short group consumes the excess.
            for (int cycle = 0; cycle < 60; ++cycle) {
                const bool longGroup = (cycle % 2) == 0;
                Assert::IsFalse(AlphaQueuePolicy::ShouldRecoverBacklog(
                    longGroup ? 6 : 5, 5,
                    (longGroup ? 5.1 : 4.9) * sourcePeriod,
                    (longGroup ? 3 : 2) * displayPeriod, sourceHz));
            }
        }

        TEST_METHOD(ReserveAwareRecoveryStillBoundsSustainedAgeAndRealStalls)
        {
            const double hz = 24000.0 / 1001.0;
            const double limit = AlphaQueuePolicy::StaleBacklogAgeThresholdMs(hz, 5);
            Assert::AreEqual(250.25, limit, 0.001);
            Assert::IsFalse(AlphaQueuePolicy::ShouldRecoverBacklog(6, 5, limit-0.01, 50.05, hz));
            Assert::IsTrue(AlphaQueuePolicy::ShouldRecoverBacklog(6, 5, limit, 50.05, hz));
            Assert::IsTrue(AlphaQueuePolicy::ShouldRecoverBacklog(6, 5, 210.0,
                AlphaQueuePolicy::RenderStallThresholdMs(hz), hz));
            Assert::IsFalse(AlphaQueuePolicy::ShouldRecoverBacklog(5, 5, 1000.0, 1000.0, hz));
        }

        TEST_METHOD(StartupUsesMoviePeriodBeforeFirstCaptureMeasurement)
        {
            using namespace AlphaQueuePolicy;
            struct Entry { bool cadenceRepeat=false; };
            const std::deque<Entry> queue(5);
            const auto age=[](const Entry&){ return 173.713; };
            const double film=24000.0/1001.0;
            const double rate=BacklogSourceRate(0,film,true);
            Assert::AreEqual(208.542,StaleBacklogAgeThresholdMs(rate,4),0.001);
            // Epson cold start, source 3. A 60 Hz fallback discarded source 4.
            Assert::AreEqual<size_t>(0,RecoveryDropCount(queue,4,16.980,rate,age));
            Assert::AreEqual<size_t>(1,RecoveryDropCount(queue,4,16.980,60.0,age));
            Assert::AreEqual<size_t>(1,RecoveryDropCount(queue,4,90.0,rate,age));
            Assert::AreEqual<size_t>(1,RecoveryDropCount(queue,4,16.980,rate,
                [](const Entry&){return 209.0;}));
            Assert::AreEqual(23.9764,BacklogSourceRate(23.9764,film,true),0.00001);
            Assert::AreEqual(0.0,BacklogSourceRate(0,film,false),0.00001);
            Assert::AreEqual(0.0,BacklogSourceRate(0,0,true),0.00001);
        }

        TEST_METHOD(StaleAgeAccountsForReserveAtAllSourceRates)
        {
            Assert::AreEqual(125.125, AlphaQueuePolicy::StaleBacklogAgeThresholdMs(24000.0/1001.0, 2), 0.001);
            Assert::AreEqual(100.0, AlphaQueuePolicy::StaleBacklogAgeThresholdMs(60.0, 5), 0.001);
            Assert::AreEqual(180.0, AlphaQueuePolicy::StaleBacklogAgeThresholdMs(50.0, 8), 0.001);
            Assert::AreEqual(150.0, AlphaQueuePolicy::StaleBacklogAgeThresholdMs(0.0, 8), 0.001);
            Assert::AreEqual(100.0, AlphaQueuePolicy::StaleBacklogAgeThresholdMs(60.0, 0), 0.001);
            Assert::AreEqual<size_t>(6, AlphaQueuePolicy::HardCapacity(6));
            Assert::AreEqual<size_t>(5, AlphaQueuePolicy::ResolveDesiredDepth(5));
        }

		TEST_METHOD(ConfigValueRequiresPositiveDecimalInteger)
		{
			size_t value = 0;
			Assert::IsTrue(
				AlphaQueuePolicy::TryParsePositiveSize("4", value));
			Assert::AreEqual<size_t>(4, value);
			Assert::IsFalse(
				AlphaQueuePolicy::TryParsePositiveSize("0", value));
			Assert::IsFalse(
				AlphaQueuePolicy::TryParsePositiveSize("-4", value));
			Assert::IsFalse(
				AlphaQueuePolicy::TryParsePositiveSize("4x", value));
		}
	};
}
