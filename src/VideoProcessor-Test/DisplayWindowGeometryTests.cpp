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
