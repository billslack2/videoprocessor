#include "pch.h"
#include "CppUnitTest.h"
#include <DisplayWindowGeometry.h>
#include <FullscreenFlipRecovery.h>
#include <FullscreenShellRegistration.h>
using namespace Microsoft::VisualStudio::CppUnitTestFramework;
namespace Tests
{
    TEST_CLASS(DisplayWindowGeometryTests)
    {
    public:
        TEST_METHOD(ShellFullscreenMarksOnlyVpFullscreenAndClearsTheSameHostOnce)
        {
            FullscreenShellRegistration registration;
            const auto host = reinterpret_cast<HWND>(UINT_PTR(1));
            int calls = 0;
            const auto mark = [&](HWND hwnd, bool enable) {
                Assert::IsTrue(hwnd == host);
                Assert::IsTrue(enable == (calls == 0));
                ++calls;
                return S_OK;
            };
            registration.Attach(nullptr, false, false, mark);
            registration.Attach(host, true, false, mark);
            registration.Attach(host, false, true, mark);
            registration.Attach(host, true, true, mark);
            registration.Detach(mark);
            Assert::AreEqual(0, calls);
            registration.Attach(host, false, false, mark);
            registration.Attach(host, false, false, mark);
            Assert::AreEqual(1, calls);
            registration.Detach(mark);
            registration.Detach(mark);
            Assert::AreEqual(2, calls);
        }

        TEST_METHOD(ShellFailureDoesNotLeaveAStaleRegistration)
        {
            FullscreenShellRegistration registration;
            const auto host = reinterpret_cast<HWND>(UINT_PTR(1));
            int calls = 0;
            const auto fail = [&](HWND, bool) { ++calls; return E_FAIL; };
            registration.Attach(host, false, false, fail);
            registration.Detach(fail);
            Assert::AreEqual(1, calls);
            registration.Attach(host, false, false, [](HWND, bool) { return S_OK; });
            registration.Detach(fail);
            registration.Detach(fail);
            Assert::AreEqual(2, calls);
        }

        TEST_METHOD(RetractedShellEdgeRequiresOnlyAThinStripAndNoPointer)
        {
            const RECT output{2560,0,6400,2160};
            const POINT away{1300,400};
            using Recovery=FullscreenFlipRecovery;
            Assert::IsTrue(Recovery::RetractedEdge(output,{2560,2158,6400,2198},away));
            Assert::IsTrue(Recovery::RetractedEdge(output,{2560,-38,6400,2},away));
            Assert::IsTrue(Recovery::RetractedEdge(output,{2522,0,2562,2160},away));
            Assert::IsTrue(Recovery::RetractedEdge(output,{6398,0,6438,2160},away));
            Assert::IsFalse(Recovery::RetractedEdge(output,{2560,2158,6400,2198},{3000,2159}));
            Assert::IsFalse(Recovery::RetractedEdge(output,{2560,2120,6400,2160},away));
            Assert::IsFalse(Recovery::RetractedEdge(output,{2560,2140,6400,2180},away));
            Assert::IsFalse(Recovery::RetractedEdge(output,{2560,2158,3200,2198},away));
            Assert::IsFalse(Recovery::RetractedEdge(output,{0,1438,2560,1478},away));
        }

        TEST_METHOD(EarlyWatchFollowsSelectedOutputAcrossPrimaryAndSecondaryLayouts)
        {
            using Watch = FullscreenEdgeWatch;
            Assert::IsTrue(Watch::Eligible(true, true, L"EPSON PJ", L"Epson PJ", true));
            Assert::IsFalse(Watch::Eligible(true, true, L"EPSON PJ", L"LG", true));
            Assert::IsFalse(Watch::Eligible(true, true, L"", L"", true));
            Assert::IsFalse(Watch::Eligible(true, true, L"EPSON PJ", nullptr, true));
            Assert::IsFalse(Watch::Eligible(false, true, L"EPSON PJ", L"EPSON PJ", true));
            Assert::IsFalse(Watch::Eligible(true, false, L"EPSON PJ", L"EPSON PJ", true));
            Assert::IsFalse(Watch::Eligible(true, true, L"EPSON PJ", L"EPSON PJ", false));
            Assert::IsTrue(Watch::TaskbarClass(L"Shell_TrayWnd"));
            Assert::IsTrue(Watch::TaskbarClass(L"Shell_SecondaryTrayWnd"));
            Assert::IsFalse(Watch::TaskbarClass(L"Shell_TrayWnd_Overlay"));
            for (long left : {0L, 2560L, -3840L}) {
                const RECT monitor{left, 0, left+3840, 2160};
                const RECT retracted{left, 2158, left+3840, 2198};
                const POINT away{left+500, 500};
                Assert::IsTrue(FullscreenFlipRecovery::RetractedEdge(monitor, retracted, away));
                Assert::IsFalse(FullscreenFlipRecovery::RetractedEdge(monitor, retracted, {left+500,2159}));
                Assert::IsFalse(FullscreenFlipRecovery::RetractedEdge(monitor,
                    {left, 2120, left+3840, 2160}, away));
            }
        }

        TEST_METHOD(EarlyWatchRequiresAdvancingCaptureEvenWithNoDisplayObserver)
        {
            FullscreenEdgeWatch::Progress progress;
            Assert::IsFalse(progress.Advanced(111));
            Assert::IsTrue(progress.Advanced(112));
            Assert::IsFalse(progress.Advanced(112));
            Assert::IsFalse(progress.Advanced(112));
            Assert::IsFalse(progress.Advanced(1));
            Assert::IsTrue(progress.Advanced(2));
            Assert::IsFalse(progress.Advanced(0));
            Assert::IsFalse(progress.Advanced(140));
            Assert::IsTrue(progress.Advanced(141));
        }

        TEST_METHOD(EarlyWatchCoalescesOnlyCurrentDesktopReorders)
        {
            FullscreenEdgeWatch::ReorderNotice pending;
            auto hook = reinterpret_cast<HWINEVENTHOOK>(UINT_PTR(5));
            auto stale = reinterpret_cast<HWINEVENTHOOK>(UINT_PTR(6));
            auto desk = reinterpret_cast<HWND>(UINT_PTR(7));
            auto other = reinterpret_cast<HWND>(UINT_PTR(8));
            Assert::IsFalse(pending.Queue(nullptr, hook, desk, desk, OBJID_CLIENT, 0));
            Assert::IsFalse(pending.Queue(hook, stale, desk, desk, OBJID_CLIENT, 0));
            Assert::IsFalse(pending.Queue(hook, hook, desk, other, OBJID_CLIENT, 0));
            Assert::IsFalse(pending.Queue(hook, hook, desk, desk, OBJID_WINDOW, 0));
            Assert::IsFalse(pending.Queue(hook, hook, desk, desk, OBJID_CLIENT, 1));
            Assert::IsTrue(pending.Queue(hook, hook, desk, desk, OBJID_CLIENT, 0));
            Assert::IsFalse(pending.Consume(stale));
            Assert::IsFalse(pending.Queue(hook, hook, desk, desk, OBJID_CLIENT, 0));
            Assert::IsTrue(pending.Consume(hook));
            Assert::IsFalse(pending.Consume(hook));
            Assert::IsTrue(pending.Queue(hook, hook, desk, desk, OBJID_CLIENT, 0));
            pending = {};
            Assert::IsFalse(pending.Consume(hook));
        }

        TEST_METHOD(EarlyWatchRearmsOnSeparateRiseWithinFiveSeconds)
        {
            const auto host=reinterpret_cast<HWND>(UINT_PTR(1));
            const auto tray=reinterpret_cast<HWND>(UINT_PTR(2));
            const auto output=reinterpret_cast<HMONITOR>(UINT_PTR(3));
            FullscreenEdgeWatch watch;
            auto above=[](HWND)->HWND{return nullptr;};
            auto below=[&](HWND){return host;};
            watch.Arm(host,output,tray,0);
            Assert::IsTrue(watch.Inspect(host,1,above));
            watch.Attempted(1);
            Assert::IsFalse(watch.Inspect(host,20,below));
            Assert::IsFalse(watch.Inspect(host,30,above)); // storm bound
            for(unsigned t=1000;t<=4000;t+=1000) {
                watch.Arm(host,output,tray,t);
                Assert::IsFalse(watch.Inspect(host,t,below));
            }
            Assert::IsTrue(watch.Inspect(host,4010,above)); // 11:05:44 then 11:05:48
            watch.Attempted(4010);
            Assert::IsFalse(watch.Inspect(host,5020,above)); // same obstruction
        }

        TEST_METHOD(EarlyWatchListensOnlyToDesktopAndRelevantShellTrays)
        {
            using Notice=FullscreenEdgeWatch::ReorderNotice;
            const auto desk=reinterpret_cast<HWND>(UINT_PTR(1));
            const auto primary=reinterpret_cast<HWND>(UINT_PTR(2));
            const auto tray=reinterpret_cast<HWND>(UINT_PTR(3));
            const auto other=reinterpret_cast<HWND>(UINT_PTR(4));
            for(auto event:{EVENT_OBJECT_SHOW,EVENT_OBJECT_HIDE,EVENT_OBJECT_LOCATIONCHANGE}) {
                Assert::IsTrue(Notice::Relevant(event,primary,OBJID_WINDOW,0,desk,primary,tray));
                Assert::IsTrue(Notice::Relevant(event,tray,OBJID_WINDOW,0,desk,primary,tray));
                Assert::IsFalse(Notice::Relevant(event,other,OBJID_WINDOW,0,desk,primary,tray));
                Assert::IsFalse(Notice::Relevant(event,tray,OBJID_WINDOW,1,desk,primary,tray));
            }
            Assert::IsFalse(Notice::Relevant(EVENT_OBJECT_FOCUS,primary,OBJID_WINDOW,0,desk,primary,tray));
        }

        TEST_METHOD(EarlyWatchInspectsOnlyARaisedTrayAndExpiresOnStalePlayback)
        {
            FullscreenEdgeWatch watch;
            const auto host = reinterpret_cast<HWND>(UINT_PTR(1));
            const auto bar = reinterpret_cast<HWND>(UINT_PTR(2));
            const auto other = reinterpret_cast<HWND>(UINT_PTR(3));
            const auto output = reinterpret_cast<HMONITOR>(UINT_PTR(4));
            int calls = 0;
            bool above = false;
            auto previous = [&](HWND w) -> HWND {
                ++calls;
                if (w == bar) return other;
                return above ? nullptr : host;
            };
            Assert::IsFalse(watch.Inspect(host, 0, previous));
            watch.Arm(host, output, bar, 10);
            Assert::IsFalse(watch.Inspect(other, 11, previous));
            Assert::AreEqual(0, calls);
            Assert::IsFalse(watch.Inspect(host, 12, previous));
            above = true;
            Assert::IsTrue(watch.Inspect(host, 27, previous));
            Assert::IsFalse(watch.Inspect(host, 42, previous));
            Assert::IsTrue(watch.Inspect(host, 300, previous));
            watch.Attempted(300);
            for (uint64_t tick = 1000; tick <= 5000; tick += 1000) {
                watch.Arm(host, output, bar, tick);
                Assert::IsFalse(watch.Inspect(host, tick, previous));
            }
            Assert::IsTrue(watch.Inspect(host, 5300, previous));
            Assert::IsFalse(watch.Inspect(host, 6600, previous));
            watch.Arm(host, output, other, 6700);
            Assert::IsTrue(watch.Inspect(host, 6701, previous));
            watch = {};
            Assert::IsFalse(watch.Inspect(host, 6702, previous));
            calls = 0;
            watch.Arm(host, output, bar, 7000);
            Assert::IsFalse(watch.Inspect(host, 7001, [&](HWND) { ++calls; return other; }));
            Assert::AreEqual(128, calls);
            // Actual desktop geometry: 45 windows above VP, tray below
            // by two places. An unrelated window moving above VP is benign.
            calls = 0;
            const auto below = reinterpret_cast<HWND>(UINT_PTR(48));
            const auto vp = reinterpret_cast<HWND>(UINT_PTR(46));
            auto down = [&](HWND w) {
                ++calls;
                return reinterpret_cast<HWND>(reinterpret_cast<UINT_PTR>(w) - 1);
            };
            watch.Arm(vp, output, below, 8000);
            Assert::IsFalse(watch.Inspect(vp, 8001, down));
            Assert::AreEqual(2, calls);
            // Tray rose to the top with 45 intervening handles.
            watch.Arm(reinterpret_cast<HWND>(UINT_PTR(47)), output, host, 8100);
            Assert::IsTrue(watch.Inspect(reinterpret_cast<HWND>(UINT_PTR(47)), 8101, down));
            Assert::AreEqual(3, calls);
        }

        TEST_METHOD(WindowsManagedDisablesFlipRecoveryAndForgetsPendingAttempts)
        {
            FullscreenFlipRecovery r;
            using A=FullscreenFlipRecovery::Action;
            ObservedVideoDelayV1 s{};
            s.chain=s.monitor=1;
            s.counts.fresh=true;
            s.mode=4;
            s.screen=1;
            Assert::IsTrue(r.Preferred());
            Assert::IsTrue(r.Observe(&s,1000)==A::None);
            ++s.screen;
            Assert::IsTrue(r.Observe(&s,2001)==A::Inspect);
            r.Attempted(2001);
            r.SetPreferred(false);
            for (int n=3; n<20; ++n) {
                ++s.screen;
                Assert::IsTrue(r.Observe(&s,n*1000)==A::None);
            }
            r.SetPreferred(true);
            ++s.screen;
            Assert::IsTrue(r.Observe(&s,20000)==A::None);
            ++s.screen;
            Assert::IsTrue(r.Observe(&s,21001)==A::Inspect);
        }

        TEST_METHOD(ComposedFlipNeedsFreshDistinctSamplesAndObservedRecovery)
        {
            FullscreenFlipRecovery r;
            using A=FullscreenFlipRecovery::Action;
            ObservedVideoDelayV1 s{};
            s.chain=s.monitor=1;
            s.counts.fresh=true;
            s.mode=4;
            s.screen=1;
            Assert::IsTrue(r.Observe(&s,1000)==A::None);
            Assert::IsTrue(r.Observe(&s,2000)==A::None);
            ++s.screen;
            Assert::IsTrue(r.Observe(&s,2001)==A::Inspect);
            r.Attempted(2001);
            ++s.screen;
            Assert::IsTrue(r.Observe(&s,3000)==A::None);
            ++s.screen;
            s.mode=3;
            Assert::IsTrue(r.Observe(&s,4000)==A::Restored);
            ++s.screen;
            Assert::IsTrue(r.Observe(&s,5000)==A::None);
            s.mode=4;
            ++s.screen;
            Assert::IsTrue(r.Observe(&s,6000)==A::None);
            ++s.screen;
            ++s.chain;
            Assert::IsTrue(r.Observe(&s,8000)==A::None);
            ++s.screen;
            s.counts.fresh=false;
            Assert::IsTrue(r.Observe(&s,9000)==A::None);
            Assert::IsTrue(r.Observe(nullptr,10000)==A::None);
        }
        TEST_METHOD(RepeatedCompositionCannotFightShellIndefinitely)
        {
            FullscreenFlipRecovery r;
            using A=FullscreenFlipRecovery::Action;
            ObservedVideoDelayV1 s{};
            s.chain=s.monitor=1;
            s.counts.fresh=true;
            s.mode=4;
            int attempts=0, unconfirmed=0;
            for(int i=1;i<=60;++i) {
                s.screen=i;
                if (i%10==0) r.Observe(nullptr,i*1000-1);
                const auto a=r.Observe(&s,i*1000);
                if (a==A::Inspect) { r.Attempted(i*1000); ++attempts; }
                if (a==A::Unconfirmed) ++unconfirmed;
            }
            Assert::AreEqual(2,attempts);
            Assert::AreEqual(2,unconfirmed);
        }
        TEST_METHOD(DisabledScopePreservesThreadContext)
        {
            const auto before=GetThreadDpiAwarenessContext();
            { DisplayWindowGeometry::PhysicalCoordinates scope(false);
              Assert::IsTrue(AreDpiAwarenessContextsEqual(before,GetThreadDpiAwarenessContext())!=FALSE); }
            Assert::IsTrue(AreDpiAwarenessContextsEqual(before,GetThreadDpiAwarenessContext())!=FALSE);
        }
        TEST_METHOD(NestedPhysicalScopesRestoreOriginalThreadContext)
        {
            const auto before=GetThreadDpiAwarenessContext();
            { DisplayWindowGeometry::PhysicalCoordinates outer;
              const auto physical=GetThreadDpiAwarenessContext();
              Assert::IsTrue(GetAwarenessFromDpiAwarenessContext(physical)==DPI_AWARENESS_PER_MONITOR_AWARE);
              { DisplayWindowGeometry::PhysicalCoordinates inner; }
              Assert::IsTrue(AreDpiAwarenessContextsEqual(physical,GetThreadDpiAwarenessContext())!=FALSE); }
            Assert::IsTrue(AreDpiAwarenessContextsEqual(before,GetThreadDpiAwarenessContext())!=FALSE);
        }
        TEST_METHOD(ClientRectReadsPhysicalPopupWithoutLeakingContext)
        {
            struct Window { HWND value=nullptr; ~Window() { if(value) DestroyWindow(value); } } window;
            { DisplayWindowGeometry::PhysicalCoordinates scope;
              window.value=CreateWindowExW(0,L"STATIC",L"Geometry regression",WS_POPUP,0,0,960,540,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr); }
            Assert::IsTrue(window.value!=nullptr);
            const auto before=GetThreadDpiAwarenessContext();
            RECT client{};
            Assert::IsTrue(DisplayWindowGeometry::ClientRect(window.value,&client)!=FALSE);
            Assert::AreEqual(LONG(960),client.right-client.left);
            Assert::AreEqual(LONG(540),client.bottom-client.top);
            Assert::IsTrue(AreDpiAwarenessContextsEqual(before,GetThreadDpiAwarenessContext())!=FALSE);
        }
    };
}
