#include "pch.h"
#include "CppUnitTest.h"
#include "../VideoProcessor-GUI/StatsOverlayWindow.h"
#include <algorithm>
#include <HdrOsdFormatting.h>
#include <vprenderer/StatsOverlayFrames.h>
#include <thread>
#include <numeric>
#include <memory>
#include <vprenderer/DisplayQueueWait.h>
#include <vprenderer/PassiveDisplayStatistics.h>
#include <vprenderer/DisplayIncidentHistory.h>
#include <vprenderer/PhaseForecast.h>

using namespace Microsoft::VisualStudio::CppUnitTestFramework;
namespace Tests
{
TEST_CLASS(StatsOverlayLayoutTests)
{
    struct Graphics
    {
        HDC dc = CreateCompatibleDC(nullptr);
        HFONT font = CreateFontW(StatsOverlayLayout::LineHeight, 0, 0, 0, FW_NORMAL,
            FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
        HGDIOBJ old = nullptr;
        Graphics() { if (dc && font) old = SelectObject(dc, font); }
        ~Graphics() { if (old) SelectObject(dc, old); if (font) DeleteObject(font); if (dc) DeleteDC(dc); }
    };
    static StatsData Example(bool alpha)
    {
        StatsData stats; stats.isAlphaRenderer = alpha; stats.rendererName = L"Alpha";
        stats.resolution = L"4096 x 2160"; stats.aspectRatio = L"2.350"; stats.aspectName = L"Scope";
        stats.refreshRate = 23.976; stats.displayRefreshRate = 59.940;
        stats.eotf = L"PQ (wire SDR)"; stats.colorspace = L"BT.2020 (wire Rec.709)";
        stats.dtmProfile = L"Cinema"; stats.hdr10 = L"CLL 10000 / FALL 10000 | M 0.005-10000";
        stats.measuredHdr = L"peak 10000 / avg 10000 | L1 10000 / 10000";
        stats.method = L"Rational-Rational"; stats.videoConversion = L"V210 -> P010";
        stats.pixelFormat = L"V210"; stats.viewport = L"cinema (2.35:1)"; stats.surfaceMode = L"Fullscreen";
        stats.outputMode = L"Target SDR Rec.709 | Req A/A/A/A -> Flip/F/sRGB/709"
            L" | SIGNAL: native | SWAPCHAIN: R10G10B10A2 | PRESENTER: D3D11"
            L" | CONTRACT: SDR Full | DISPLAY: HDR off | GAMMA: 2.2 | STATUS: Active"
            L" | WIRE: 3840x2160 | DRAWN: 3840x2160 | DESKTOP: 1920x1080";
        stats.displayLut = L"Active: calibration.cube (65^3)";
        stats.activeShaderRule = L"Default"; stats.activeShaders = { L"Sharpen", L"Deband" };
        return stats;
    }
    static const StatsOverlayLayout::Row& Find(const std::vector<StatsOverlayLayout::Row>& rows, const wchar_t* label)
    {
        const auto at = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.label == label; });
        Assert::IsTrue(at != rows.end()); return *at;
    }
    static void VerifyNative(const StatsData& stats)
    {
        Graphics graphics; Assert::IsTrue(graphics.dc && graphics.font);
        const auto rows = StatsOverlayLayout::Arrange(graphics.dc, StatsOverlayWindow::BuildStatsRows(stats));
        const int expected = StatsOverlayLayout::Padding * 2 + static_cast<int>(rows.size()) *
            StatsOverlayLayout::LineHeight + std::accumulate(rows.begin(), rows.end(), 0,
                [](int sum, const auto& row) { return sum + row.gapBefore; });
        StatsOverlayWindow overlay; overlay.UpdateStats(stats);
        std::vector<uint8_t> pixels; int width = 0, height = 0, stride = 0;
        Assert::IsTrue(overlay.RenderBgra(pixels, width, height, stride));
        Assert::AreEqual(StatsOverlayLayout::Width, width); Assert::AreEqual(expected, height);
        Assert::AreEqual(width * 4, stride); Assert::AreEqual(size_t(stride) * height, pixels.size());
        // Every real row draws ink inside its slot; no row is allocated solely
        // because an optional detail marker was present without a value.
        int y = StatsOverlayLayout::Padding;
        for (const auto& row : rows)
        {
            y += row.gapBefore;
            bool hasInk = false;
            for (int scan = y; scan < y + StatsOverlayLayout::LineHeight; ++scan)
                for (int x = StatsOverlayLayout::Padding; x < width - StatsOverlayLayout::Padding; ++x)
                {
                    const size_t offset = size_t(scan) * stride + x * 4;
                    hasInk |= pixels[offset] != 43 || pixels[offset + 1] != 43 || pixels[offset + 2] != 43;
                }
            Assert::IsTrue(hasInk, L"Native row was blank or clipped vertically");
            y += StatsOverlayLayout::LineHeight;
        }
        Assert::AreEqual(height - StatsOverlayLayout::Padding, y);
        // Both outer margins and all final padding remain background, even
        // with arbitrarily long user names and high-valued diagnostics.
        for (int scan = 0; scan < height; ++scan)
            for (int x = width - StatsOverlayLayout::Padding; x < width; ++x)
                Assert::AreEqual(uint8_t(43), pixels[size_t(scan) * stride + x * 4]);
        for (int scan = y; scan < height; ++scan)
            for (int x = 0; x < width; ++x)
                Assert::AreEqual(uint8_t(43), pixels[size_t(scan) * stride + x * 4]);
    }
public:
    TEST_METHOD(DtmProfileUsesLabelOrReadableIdentifier)
    {
        Assert::IsTrue(StatsData::ProfileText("\xE2\x98\x85 24p TV") == L"\u2605 24p TV");
        Assert::IsTrue(StatsData::DtmDisplayName(L"standard_scope", L"") == L"Standard Scope");
        Assert::IsTrue(StatsData::DtmDisplayName(L"bright_cinema_scope", L" ") == L"Bright Cinema Scope");
        Assert::IsTrue(StatsData::DtmDisplayName(L"test__1", L"") == L"Test_1");
        Assert::IsTrue(StatsData::DtmDisplayName(L"standard_scope", L"HDR_2.35") == L"HDR_2.35");
    }

    TEST_METHOD(EpsonSurfaceShowsClockAcquisitionAndActualDesktopToSignalPath)
    {
        auto stats = Example(true);
        stats.surfaceMode = L"Fullscreen / EPSON PJ";
        stats.resolution = L"3840 x 2160";
        stats.cadenceIntervalEstimate = L"Repeat interval >48h";
        for (const bool scaled : {false, true})
        {
            stats.outputMode = scaled ? L"RGB | WIRE: 3840x2160 | DESKTOP: 2560x1440" :
                L"RGB | WIRE: 3840x2160";
            const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
            Assert::AreEqual(L"Fullscreen / EPSON PJ", Find(rows,L"Surface:").value.c_str());
            Assert::AreEqual(L"3840 x 2160 -> 3840x2160", Find(rows,L"Resolution:").value.c_str());
            Assert::AreEqual(L"Measuring", Find(rows,L"Clock drift:").value.c_str());
            Assert::IsTrue(scaled == std::any_of(rows.begin(), rows.end(), [](const auto& r) {
                return r.value == L"[GPU-scaled from 2560x1440]";
            }));
            VerifyNative(stats);
        }
    }
    TEST_METHOD(StatsFramesKeepLatestPaddedBitmapAndClearWithoutReplaying)
    {
        StatsOverlayFrames queue;
        StatsOverlayFrames::Frame current;
        std::vector<uint8_t> pixels(24,17);
        Assert::IsFalse(queue.TakeLatest(current));
        Assert::IsTrue(queue.Publish(pixels.data(),24,2,2,12));
        pixels[0]=9;
        Assert::IsTrue(queue.TakeLatest(current));
        Assert::IsTrue(current.pixels.size()==24 && current.pixels[0]==17 && current.stride==12);
        const auto* previous=current.pixels.data();
        Assert::IsFalse(queue.Publish(pixels.data(),23,2,2,12));
        Assert::IsFalse(queue.Publish(pixels.data(),24,3,2,8));
        Assert::IsFalse(queue.TakeLatest(current));
        Assert::IsTrue(queue.Publish(pixels.data(),24,2,2,12));
        pixels[0]=25;
        Assert::IsTrue(queue.Publish(pixels.data(),24,3,1,12));
        Assert::IsTrue(current.pixels.data()==previous && current.pixels[0]==17);
        Assert::IsTrue(queue.TakeLatest(current));
        Assert::IsTrue(current.serial==3 && current.width==3 && current.height==1 && current.pixels[0]==25);
        Assert::IsTrue(queue.Visible());
        Assert::IsTrue(queue.Publish(pixels.data(),24,2,2,12));
        Assert::IsTrue(queue.Publish(nullptr,0,0,0,0));
        Assert::IsFalse(queue.Visible());
        Assert::IsTrue(queue.TakeLatest(current));
        Assert::IsTrue(current.serial==5 && current.pixels.empty() && !current.width && !current.height);
        Assert::IsFalse(queue.TakeLatest(current));
    }

    TEST_METHOD(StatsFramesPublishWhileRendererOwnsThePreviousBitmap)
    {
        StatsOverlayFrames queue;
        StatsOverlayFrames::Frame current;
        std::atomic<bool> done{false};
        std::thread producer([&] {
            std::vector<uint8_t> pixels(4096);
            for (unsigned i=1;i<=2000;++i) {
                std::fill(pixels.begin(),pixels.end(),static_cast<uint8_t>(i));
                queue.Publish(pixels.data(),pixels.size(),32,32,128);
            }
            done.store(true);
        });
        bool valid=true;
        uint64_t last=0;
        do {
            if (queue.TakeLatest(current)) {
                valid=valid && current.serial>last && current.pixels.size()==4096 &&
                    std::all_of(current.pixels.begin(),current.pixels.end(),
                        [&](uint8_t v){return v==static_cast<uint8_t>(current.serial);});
                last=current.serial;
            }
        } while (!done.load());
        producer.join();
        queue.TakeLatest(current);
        Assert::IsTrue(valid && current.serial==2000 && current.pixels[0]==static_cast<uint8_t>(2000));
    }

    TEST_METHOD(BothBackendsDeriveNativeHeightFromExactRowsAndConditionalSections)
    {
        for (const bool alpha : {false, true})
        {
            auto stats = Example(alpha); VerifyNative(stats);
            stats.measuredRefreshRate = 23.9761; stats.hasPPMCorrection = true; stats.ppmCorrection = 7;
            stats.hasConversionData = true; stats.currentConversionTimeUs = 1300.0;
            stats.avgConversionTime10s = 1200.0; stats.maxConversionTime10s = 1800.0;
            stats.outputSweep = L"HDR 1000 nits"; stats.renderLoadKnown = true;
            stats.renderLoadGpuValid = true; stats.renderLoadFramePeriodMs = 16.68;
            stats.renderLoadFramePeriodFromRenderCadence = true;
            VerifyNative(stats);
        }
    }
    TEST_METHOD(PlaybackStatsRequireFiveSecondsOfLiveVideoAfterStartupAndResync)
    {
        using Phase = OsdPlaybackSession::Phase;
        OsdPlaybackSession session;
        Assert::IsFalse(session.Update(100, false, false, 0));
        Assert::IsFalse(session.Update(9000, true, false, 1));
        Assert::IsTrue(session.CurrentPhase() == Phase::WaitingForVideo);
        Assert::IsFalse(session.Update(10000, true, true, 1));
        Assert::IsTrue(session.CurrentPhase() == Phase::WarmingUp);
        Assert::IsFalse(session.Update(14999, true, true, 1));
        Assert::IsTrue(session.Update(15000, true, true, 1));
        Assert::IsTrue(session.CurrentPhase() == Phase::Counting);
        Assert::AreEqual(uint64_t(0), session.ElapsedSeconds(15000));
        // A renderer hiccup with continuous capture must remain part of the session.
        Assert::IsFalse(session.Update(18000, true, false, 1));
        Assert::AreEqual(uint64_t(3), session.ElapsedSeconds(18000));
        Assert::IsFalse(session.Update(18100, true, true, 1));
        Assert::AreEqual(uint64_t(3), session.ElapsedSeconds(18100));
        // Loss and relock between UI ticks, with identical input format.
        Assert::IsFalse(session.Update(20000, true, true, 2));
        Assert::IsTrue(session.CurrentPhase() == Phase::WarmingUp);
        // Losing the signal during warm-up starts the entire wait again.
        Assert::IsFalse(session.Update(24500, false, false, 2));
        Assert::IsTrue(session.CurrentPhase() == Phase::WaitingForVideo);
        Assert::IsFalse(session.Update(31000, true, true, 3));
        Assert::IsFalse(session.Update(35999, true, true, 3));
        Assert::IsTrue(session.Update(36000, true, true, 3));
        session.Restart();
        Assert::IsFalse(session.Update(40000, true, true, 3));
        Assert::IsTrue(session.CurrentPhase() == Phase::WarmingUp);
    }

    TEST_METHOD(ManualResetRestartsElapsedWithoutObserverOrWarmupReset)
    {
        OsdPlaybackSession session;
        Assert::IsFalse(session.Update(1000,true,true,1));
        session.ResetElapsed(5999);
        Assert::IsTrue(session.Update(6000,true,true,1));
        Assert::AreEqual(uint64_t(900),session.ElapsedSeconds(906250));
        for(uint64_t tick : {906250ULL,908775ULL}) {
            Assert::IsFalse(session.Update(tick,true,true,1));
            session.ResetElapsed(tick);
            Assert::IsTrue(session.CurrentPhase()==OsdPlaybackSession::Phase::Counting);
            Assert::AreEqual(uint64_t(0),session.ElapsedSeconds(tick+999));
            Assert::IsFalse(session.Update(tick+1000,true,true,1));
            Assert::AreEqual(uint64_t(1),session.ElapsedSeconds(tick+1000));
        }
        Assert::IsFalse(session.Update(910000,true,true,2));
        Assert::IsTrue(session.CurrentPhase()==OsdPlaybackSession::Phase::WarmingUp);
        Assert::IsTrue(session.Update(915000,true,true,2));
    }

    TEST_METHOD(OutputBaselineZerosOnlyOutcomesAndPreservesClockObservation)
    {
        OsdOutputBaseline baseline;
        auto raw=Example(true);
        raw.rendererCapturedFrames=54000; raw.capturedDroppedFrames=7;
        raw.queueDroppedFrames=5; raw.repeatPresents=4;
        raw.sceneDetectCorrectionDrops=2; raw.sceneDetectCorrectionRepeats=3;
        raw.overflowDrops=2; raw.recoveryDrops=3; raw.longSubmissions=9;
        raw.sceneDetectDetected=51; raw.playbackSeconds=900;
        raw.headroom.frameSamples=300;
        auto& d=raw.displayCounters;
        d.cutoff=123; d.displayed=53990; d.intervals=53988; d.gaps=1;
        d.discarded=2; d.held=1; d.repeated=4; d.dxgiHeld=2;
        d.hasPlannedRepeats=true; d.plannedRepeats=3; d.fresh=true;
        auto shown=raw;
        baseline.Apply(shown,shown.displayCounters,true);
        auto zero=shown.OutputFrames();
        Assert::IsTrue(!zero.dropped && !zero.repeated && !shown.overflowDrops && !shown.recoveryDrops);
        Assert::IsTrue(shown.playbackSeconds==900 && shown.rendererCapturedFrames==54000 &&
            shown.capturedDroppedFrames==7 && shown.longSubmissions==9 && shown.sceneDetectDetected==51 &&
            shown.headroom.frameSamples==300 && shown.displayCounters.cutoff==123 &&
            shown.displayCounters.gaps==1 && shown.displayCounters.intervals==53988);
        raw.queueDroppedFrames+=2; ++raw.sceneDetectCorrectionDrops;
        ++d.discarded; ++d.held; ++d.repeated; ++d.plannedRepeats;
        shown=raw;
        baseline.Apply(shown,shown.displayCounters,false);
        const auto split=shown.OutputByCause();
        Assert::IsTrue(split.plannedDrops==1 && split.unplannedDrops==2 &&
            split.plannedRepeats==1 && split.unplannedRepeats==1);
        shown=raw;
        baseline.Apply(shown,shown.displayCounters,true);
        Assert::IsTrue(!shown.OutputFrames().dropped && !shown.OutputFrames().repeated);
        raw.queueDroppedFrames=1; raw.repeatPresents=0; d={}; d.cutoff=456; d.dxgiHeld=1;
        baseline.Apply(raw,d,false);
        Assert::IsTrue(raw.OutputFrames().dropped==1 && raw.OutputFrames().repeated==1);
    }

    TEST_METHOD(PlaybackWarmupStartsAtFinalRevealAfterDelayedOutputReset)
    {
        OsdPlaybackSession session;
        Assert::IsFalse(session.Update(1000,true,true,4,true));
        Assert::IsFalse(session.Update(7000,true,true,4,true));
        Assert::IsFalse(session.Update(8000,true,true,4,false));
        Assert::IsTrue(session.Update(13000,true,true,4,false));
        Assert::IsFalse(session.Update(14000,true,true,4,true));
        Assert::AreEqual(uint64_t(1),session.ElapsedSeconds(14000));
        session.Restart();
        Assert::IsFalse(session.Update(15000,true,true,4,true));
        Assert::IsFalse(session.Update(17000,true,true,4,false));
        Assert::IsFalse(session.Update(21999,true,true,4,false));
        Assert::IsTrue(session.Update(22000,true,true,4,false));
    }

    TEST_METHOD(PlaybackStatsHiddenAtWarmupBoundaryExcludeOnlyEarlierEvents)
    {
        OsdPlaybackSession session;
        OsdCounters baseline;
        auto raw = Example(true);
        raw.capturedDroppedFrames = 3;
        Assert::IsFalse(session.Update(1000, true, true, 1));
        raw.queueDroppedFrames = 8;
        Assert::IsTrue(session.Update(6000, true, true, 1));
        baseline = raw;
        raw.queueDroppedFrames += 2;
        Assert::IsFalse(session.Update(16000, true, true, 1));
        auto shown = raw;
        shown.Subtract(baseline);
        Assert::AreEqual(uint64_t(2), shown.queueDroppedFrames);
        Assert::AreEqual(uint64_t(0), shown.capturedDroppedFrames);
        Assert::AreEqual(uint64_t(10), session.ElapsedSeconds(16000));
        Assert::AreEqual(uint64_t(10), raw.queueDroppedFrames);
    }

    TEST_METHOD(DetectedRowRequiresAnEnabledSceneMode)
    {
        for (bool alpha : {false, true})
        {
            auto stats = Example(alpha);
            stats.sceneDetectDetected = 19;
            for (const auto* mode : {L"", L"Off", L"off", L"On", L"Correction"})
            {
                stats.sceneDetectMode = mode;
                auto rows = StatsOverlayWindow::BuildStatsRows(stats);
                auto it = std::find_if(rows.begin(), rows.end(), [alpha](const auto& r) { return r.label == (alpha ? L"Scene detection:" : L"- Detected:"); });
                const bool show = stats.sceneDetectMode == L"On" || stats.sceneDetectMode == L"Correction";
                Assert::AreEqual(show, it != rows.end());
                if (show) Assert::IsTrue(alpha ? it->value.find(L"19 detected") == 0 : it->value == L"19");
                VerifyNative(stats);
            }
        }
    }
    TEST_METHOD(WarmupKeepsBothOverlaysVisibleAndMasksOnlySessionCounters)
    {
        for (bool alpha : {false, true})
        {
            auto stats = Example(alpha);
            stats.queueDroppedFrames = 7;
            stats.rendererCapturedFrames = 345;
            stats.sceneDetectMode = L"Correction";
            stats.sceneDetectDetected = 18;
            stats.playbackSeconds = 120;
            stats.hasPlaybackCounters = stats.flipActive = alpha;
            stats.enhancedLogging = true;
            stats.captureDeliverySupported = true;
            stats.captureDelivery.windowSeconds = 1;
            stats.captureDelivery.deliveredFps = stats.captureDelivery.expectedFps = 24;
            stats.hasConversionData = true;
            stats.scheduledLatencyKnown = stats.presentationTargetTimingKnown = true;
            stats.scheduledLatencyMs = stats.captureToPresentationTargetMs = 75;
            stats.cadenceIntervalEstimate = L"Drop every 45m";
            const auto counting = StatsOverlayWindow::BuildStatsRows(stats);
            for (auto phase : {OsdPlaybackSession::Phase::WaitingForVideo,
                               OsdPlaybackSession::Phase::WarmingUp})
            {
                stats.playbackPhase = phase;
                const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
                const auto status = phase == OsdPlaybackSession::Phase::WaitingForVideo
                    ? L"Waiting for video" : L"Warming up";
                Assert::AreEqual(counting.size(), rows.size());
                size_t masked = 0;
                for (size_t i = 0; i < rows.size(); ++i)
                {
                    const auto& label = rows[i].label;
                    Assert::IsTrue(label == counting[i].label);
                    Assert::AreEqual(counting[i].gapBefore, rows[i].gapBefore);
                    const bool counter = label == L"Stats elapsed:" || label == L"Input frames:" ||
                        label == L"Output frames:" || label == L"Drop detail:" || label == L"Submit gaps:" ||
                        label == L"Planned:" || label == L"Unplanned:" || label == L"- Detected:" ||
                        label == L"Scene detection:";
                    if (label == L"Cadence:") {
                        Assert::IsTrue(rows[i].value == L"3:2 expected   Measuring...");
                        Assert::IsTrue(counting[i].value == L"3:2 expected   Extra refreshes N/A");
                        continue;
                    }
                    if (label == L"Frame (5s):") {
                        Assert::IsTrue(rows[i].value == L"warming...");
                        continue;
                    }
                    Assert::AreEqual(counter ? status : counting[i].value.c_str(), rows[i].value.c_str());
                    if (counter) ++masked;
                }
                Assert::AreEqual(size_t(alpha ? 7 : 5), masked);
                VerifyNative(stats);
            }
        }
    }

    TEST_METHOD(AspectRefreshPreservesPlaybackStats)
    {
        auto shown = Example(true);
        shown.queueDroppedFrames = 2;
        shown.playbackSeconds = 12;
        StatsOverlayWindow overlay;
        overlay.UpdateStats(shown);
        overlay.UpdateAspectRatio(L"1.778", L"16:9");
        shown.aspectRatio = L"1.778";
        shown.aspectName = L"16:9";
        StatsOverlayWindow expected;
        expected.UpdateStats(shown);
        std::vector<uint8_t> actualPixels, expectedPixels;
        int width = 0, height = 0, stride = 0;
        Assert::IsTrue(overlay.RenderBgra(actualPixels, width, height, stride));
        Assert::IsTrue(expected.RenderBgra(expectedPixels, width, height, stride));
        Assert::IsTrue(actualPixels == expectedPixels);
    }

    using Intent = PassiveDisplayStatistics::OutputIntent;
    using Meter = PassiveDisplayStatistics::Meter;
    static Intent Frame(int64_t start)
    {
        return {123, 45, 1, 2, 3, start, start + 5, 59.95, false, true, 0, 0};
    }
    static PassiveDisplayProtocol::Message Present(int64_t start, int64_t screen)
    {
        PassiveDisplayProtocol::Message e{};
        e.threadId = 45; e.address = 123; e.start = start + 2; e.screen = screen;
        e.mode = 5; e.disposition = screen ? 1 : 2;
        return e;
    }

    using Predictor=PassiveDisplayStatistics::PhaseForecast;
    using Kind=Predictor::Kind;
    struct PhaseRun {
        Predictor predictor;
        DisplayCountersV2 counts{};
        uint64_t source=100;
        int64_t screen=2000000, capture=1850000;
        int delta=-3; // 50 Hz output, input period 20.003 ms
        Predictor::Report Push(int advance=1,int cycles=1,bool planned=false,
            int lag=200000,int fault=0) {
            auto prior=source;
            source+=advance;
            screen+=cycles*20000;
            capture+=advance*(20000-delta);
            auto i=Frame(screen-40000);
            i.source=source; i.hz=50; i.trackSources=true;
            i.capture=capture; i.repeat=advance==0;
            i.plannedRepeat=planned && i.repeat;
            i.timing.plannedDrop=planned && advance==2 ? prior+1 : 0;
            i.timing.referenceMs=150;
            i.clock={1,i.start-50,1000000,i.start-50,i.start-50};
            auto e=Present(i.start,screen);
            e.mode=3; e.packetEnd=i.start+1000;
            auto delay=PassiveDisplayStatistics::MeasureDelay(i,screen,1000000,3);
            if(fault==1) ++counts.gaps;
            if(fault==2) ++i.outputEpoch;
            if(fault==3) e.disposition=2;
            if(fault==4) ++counts.cutoff;
            if(fault==5) i.timing.referenceMs+=1;
            if(fault==6) e.mode=5;
            if(fault==7) i.trackSources=false;
            if(fault==8) delay={};
            if(fault==9) prior=0;
            if(fault==10) {
                delay.uncertainPhase=true;
                delay.totalMs+=delta>0 ? 1.5 : -1.5;
            }
            return predictor.Observe(i,e,1000000,counts,cycles,prior,delay,screen+lag);
        }
        Predictor::Report Start() {
            for(int n=0;n<1050;++n) {
                const auto r=Push();
                if (r.kind!=Kind::None) return r;
            }
            return {};
        }
    };

    TEST_METHOD(DisplacedScreenTickCannotEstablishForecastCrossing)
    {
        for (int sign : {-1,1}) {
            PhaseRun run;
            run.delta=sign*3;
            const auto f=run.Start();
            Assert::IsTrue(f.id && f.entry>run.screen);
            while (run.screen<f.entry-2000000) run.Push();
            Assert::IsTrue(run.Push(1,1,false,200000,10).kind==Kind::None);
            run.Push();
            const auto result=run.Push(sign>0 ? 2 : 0,1,true);
            Assert::IsTrue(result.id==f.id && result.kind==Kind::Outcome && !result.entered);
        }
    }

    TEST_METHOD(PhaseWindowPublicationRequiresTheExactFreshMatchedScreenAndCutoff)
    {
        for(int sign : {-1,1}) {
            PhaseRun run;
            run.delta=sign*3;
            const auto f=run.Start();
            Assert::IsTrue(f.entry>f.half && f.entry<f.gate);
            while(run.screen<f.entry+100000) run.Push();
            PassiveDisplayStatistics::DisplayDelay d{};
            d.screen=run.screen; d.source=run.source; d.chain=123;
            d.generation=1; d.epoch=2; d.mode=3;
            d.progress.tracked=d.progress.paired=true;
            auto c=run.counts;
            c.fresh=true;
            const auto w=run.predictor.Window(d,c,1000000);
            Assert::IsTrue(w.id==f.id && w.screen==run.screen && w.entry==f.entry &&
                std::abs(w.projectedFrames-sign*0.526)<0.001);
            ++c.gaps;
            Assert::IsTrue(!run.predictor.Window(d,c,1000000).id);
            --c.gaps;
            ++c.cutoff;
            Assert::IsTrue(!run.predictor.Window(d,c,1000000).id);
            --c.cutoff;
            ++d.screen;
            Assert::IsTrue(!run.predictor.Window(d,c,1000000).id);
            --d.screen;
            const auto r=run.Push(1,2);
            Assert::IsTrue(r.entered>=f.entry && r.entered-f.entry<20001);
            Assert::IsTrue(!run.predictor.Window(d,c,1000000).id);
        }
    }

    TEST_METHOD(PhaseForecastPinsBothDirectionsAndScoresTheFirstActualStep)
    {
        for(int sign : {-1,1}) {
            PhaseRun run;
            run.delta=sign*3;
            auto f=run.Start();
            Assert::IsTrue(f.kind==Kind::Forecast && f.direction==sign &&
                f.issued>f.id && f.half>f.issued && f.gate>f.half);
            Assert::IsTrue(std::abs(f.slope-sign*0.15)<0.0001 &&
                std::abs(f.half-68666667)<100 && std::abs(f.gate-88666667)<100);
            while(run.screen<90000000) Assert::IsTrue(run.Push().kind==Kind::None);
            auto result=run.Push(sign+1,1,true);
            Assert::IsTrue(result.kind==Kind::Outcome && result.planned &&
                result.id==f.id && result.observed==sign && result.gate==f.gate &&
                result.crossed>=result.gate && result.crossed-result.gate<20001);
            auto another=run.Push(1,2);
            Assert::IsTrue(another.kind==Kind::Outcome && !another.id && !another.planned);
        }
    }
    TEST_METHOD(PhaseForecastCountsHoldsWrongDirectionsCompoundAndExpiredPredictions)
    {
        for(int n=0;n<4;++n) {
            PhaseRun run;
            auto f=run.Start();
            Assert::IsTrue(f.kind==Kind::Forecast);
            if(n==3) {
                Predictor::Report r;
                while(run.screen<=f.gate+60000000) r=run.Push();
                Assert::IsTrue(r.kind==Kind::Expired && r.id==f.id);
                continue;
            }
            for(int k=0;k<50;++k) run.Push();
            auto r=n==0 ? run.Push(1,2) : n==1 ? run.Push(2) : run.Push(3,2);
            Assert::IsTrue(r.kind==Kind::Outcome && r.id==f.id && !r.planned &&
                r.observed==(n==0 ? -1 : n==1 ? 1 : 0));
        }
    }
    TEST_METHOD(PhaseForecastRejectsCoverageLossClockChangesAndRetrospectiveMatches)
    {
        for(int fault=0;fault<=9;++fault) {
            PhaseRun run;
            const auto f=run.Start();
            const auto r=fault ? run.Push(1,1,false,200000,fault) : run.Push(1,2);
            Assert::IsTrue(r.kind==Kind::Cancel && r.id && r.id==f.id);
            Assert::IsTrue(!run.Push(1,2).id);
        }
        PhaseRun equal;
        equal.delta=0;
        Assert::IsTrue(equal.Start().kind==Kind::None);
        PhaseRun delayed;
        for(int n=0;n<1200;++n)
            Assert::IsTrue(delayed.Push(1,1,false,2000000).kind==Kind::None);
    }

    using History=PassiveDisplayStatistics::DisplayIncidentHistory;
    struct CapturedIncident final : History::Sink {
        History::Incident trigger{};
        std::array<History::Frame,11> window{};
        int rows=0, reports=0;
        void Write(const History::Incident& event,const History::Frame& row,int relative) noexcept override {
            if (relative>=-6 && relative<=4) window[relative+6]=row;
            if (!relative) { trigger=event; ++reports; }
            ++rows;
        }
    };

    TEST_METHOD(DisplayIncidentDelayedBatchPreservesActualFramesAndIgnoresPlannedSteps)
    {
        CapturedIncident captured;
        History history(captured);
        Meter m;
        m.Listen(&history);
        int64_t at=1000000;
        uint64_t source=100;
        std::vector<PassiveDisplayProtocol::Message> events;
        for(int n=0;n<160;++n) {
            at+=n==126 ? 33366 : 16683;
            auto i=Frame(at-40000);
            i.trackSources=true; i.hz=59.941;
            i.repeat=i.plannedRepeat=n==33;
            if (!i.repeat) ++source;
            if (n==52) i.timing.plannedDrop=source++;
            i.source=source;
            i.timing.depth=6; i.timing.presentId=n+1;
            i.timing.referenceMs=149.133;
            i.clock={1,i.start-20,1000000,i.start-20,i.start-20}; i.capture=at-148000;
            auto e=Present(i.start,at);
            e.mode=3; e.packetEnd=i.end+1000;
            Assert::IsTrue(m.SubmitIntent(i));
            events.push_back(e);
        }
        m.Drain(1000000);
        // More than two seconds of delayed, out-of-order ETW evidence.
        for(auto it=events.rbegin();it!=events.rend();++it) m.ObserveEvent(*it);
        m.Drain(1000000);
        Assert::IsTrue(captured.rows==11 && captured.reports==1);
        const auto& incident=captured.trigger;
        Assert::IsTrue(incident.source==227 && incident.priorSource==226 &&
            incident.held==1 && !incident.skipped && !incident.reused && !incident.discarded);
        for(int n=0;n<11;++n) {
            const auto& f=captured.window[n];
            Assert::IsTrue(f.intent.source==221+n && f.intent.timing.presentId==121+n &&
                f.intent.timing.depth==6 && f.intent.timing.referenceMs==149.133 &&
                f.packet==f.intent.end+1000 && f.mode==3 && f.priorMode==3);
        }
        Assert::IsTrue(captured.window[6].cycles==2 && captured.window[6].totalMs>0);
        const auto totals=m.Snapshot();
        Assert::IsTrue(totals.held==1 && totals.repeated==1 && totals.plannedRepeats==1 && !totals.gaps);
    }

    TEST_METHOD(DisplayIncidentSeparatesGapsDiscardsUnexpectedReuseAndThrottle)
    {
        for (int fault=0;fault<5;++fault) {
            CapturedIncident out;
            History history(out);
            Meter m;
            m.Listen(&history);
            int64_t at=1000000;
            auto push=[&](uint64_t source, bool repeat=false, bool discard=false, unsigned mode=3) {
                at+=16683;
                auto i=Frame(at-40000);
                i.hz=59.941; i.trackSources=true; i.source=source; i.repeat=repeat;
                auto e=Present(i.start,discard ? 0 : at);
                e.mode=mode;
                m.SubmitIntent(i); m.ObserveEvent(e); m.Drain(1000000);
            };
            push(10); push(11);
            if (fault==0) { m.ReportGap(); push(15); Assert::IsTrue(!out.rows); continue; }
            if (fault==1) { push(13); Assert::IsTrue(out.trigger.skipped==1); }
            if (fault==2) { push(11,true); Assert::IsTrue(out.trigger.reused); }
            if (fault==3) { push(12,false,true); Assert::IsTrue(out.trigger.discarded); }
            if (fault==4) { push(14,false,false,4); Assert::IsTrue(!out.rows); continue; }
            push(14,false,true);
            Assert::IsTrue(out.reports==1);
            m.ReportGap();
            at+=6000000;
            push(50); push(52);
            Assert::IsTrue(out.reports==2 && out.trigger.suppressed==1 &&
                out.trigger.gaps==1 && out.trigger.priorSource==50);
        }
    }

    TEST_METHOD(ScanoutProgressPreservesCombinedEventsAndRejectsObserverGaps)
    {
        Meter m;
        int64_t at=1000000;
        auto push=[&](uint64_t src,int refresh,bool repeat=false) {
            at+=16683*refresh;
            auto i=Frame(at-40000);
            i.hz=59.941; i.trackSources=true; i.source=src;
            i.clock={1,i.start-20,1000000,i.start-20,i.start-20};
            i.capture=at-148000;
            i.repeat=i.plannedRepeat=repeat;
            auto e=Present(i.start,at); e.mode=3;
            m.SubmitIntent(i); m.ObserveEvent(e); m.Drain(1000000);
        };
        push(10,1); push(11,1); push(13,1); push(14,1);
        auto p=m.LatestDelay().progress;
        Assert::IsTrue(p.serial==1 && p.skipped==1 && p.Matches(-1,12));
        push(14,1,true); push(15,1);
        p=m.LatestDelay().progress;
        Assert::IsTrue(p.serial==2 && p.reused==1 && p.Matches(1,14));
        push(17,2);
        p=m.LatestDelay().progress;
        Assert::IsTrue(p.serial==3 && p.held==1 && p.skipped==2 && !p.Matches(-1,16));
        m.ReportGap(); push(22,1); push(23,1);
        p=m.LatestDelay().progress;
        Assert::IsTrue(p.serial==3 && p.skipped==2);
    }

    TEST_METHOD(IndependentFlipHoldUsesOnlyMatchingVSyncDpcs)
    {
        for (int fault=0;fault<8;++fault) {
            CapturedIncident captured;
            History history(captured);
            PassiveDisplayProtocol::VSyncHistory dpcs;
            auto record=[&](uint64_t at, uint32_t frame, uint64_t scan) {
                return dpcs.Record(at,11,0,7,frame,scan,false);
            };
            auto i=Frame(960000);
            i.screenSourceId=0; i.source=10; i.hz=60;
            auto e=Present(i.start,1000000);
            e.mode=3; e.screenSourceId=0; e.dpc=record(e.screen,80,100);
            history.Matched(i,e,1000000,{},0,0,{});
            // Other adapter, target, source and MPO on the same refresh.
            dpcs.Record(1016667,12,0,7,81,100,false);
            dpcs.Record(1016667,11,0,8,81,100,false);
            dpcs.Record(1016667,11,1,7,81,100,false);
            dpcs.Record(1016667,11,0,UINT32_MAX,81,0,true);
            if (fault!=1) record(1016667,81,fault==2 ? 200 : 100);
            if (fault==3) record(1015000,81,100); // reordered
            i.start+=16667; i.source=11;
            e=Present(i.start,1033333); e.mode=3; e.screenSourceId=0;
            e.dpc=record(e.screen,82,300);
            if (fault==4) e.dpc={}; // old helper or HSync
            if (fault==5) e.screenSourceId=1;
            if (fault==6) e.mode=4;
            history.Matched(i,e,1000000,{},2,fault==7 ? 0 : 10,{});
            const auto& result=captured.trigger;
            Assert::IsTrue(result.held==1);
            Assert::IsTrue(result.interveningDpcs==(fault>=3 ? -1 : fault==1 ? 0 : 1));
            Assert::IsTrue(result.dpcFrameDelta==(fault>=3 ? -1 : 2));
            Assert::IsTrue(result.intermediateScan==(fault==0 ? 1u : fault==2 ? 2u : 0u));
        }
    }

    TEST_METHOD(VSyncProtocolPreservesOlderMessagesAndRejectsInvalidProvenance)
    {
        using namespace PassiveDisplayProtocol;
        Message e{};
        const std::string prefix="EVENT5 4 45 0x7b 1192 1700 1 3 0x00 1205 1010 1100 ";
        Assert::IsTrue(Parse((prefix+"0 2 4 12 1 1500").c_str(),e));
        Assert::IsTrue(e.screenSourceId==0 && e.dpc.stream==2 && e.dpc.ordinal==4 &&
            e.dpc.frame==12 && e.dpc.priorScan==1 && e.dpc.prior==1500);
        Assert::IsTrue(Parse((prefix+"4294967295 0 0 0 0 0").c_str(),e));
        for (const auto* bad : {"0 2 4 12 1","0 2 4 12 1 1700","0 0 4 12 1 1500",
            "0 2 4 12 3 1500","4294967295 2 4 12 1 1500","0 2 0 12 1 1500"})
            Assert::IsFalse(Parse((prefix+bad).c_str(),e));
        Assert::IsTrue(Parse("EVENT4 4 45 0x7b 1192 1700 1 3 0x00 1205 1010 1100 0",e));
        Assert::IsTrue(!e.dpc.stream && e.screenSourceId==0);
    }

    TEST_METHOD(ScreenClockProtocolDistinguishesZeroFromUnavailable)
    {
        using namespace PassiveDisplayProtocol;
        Message e{};
        Assert::IsTrue(Parse("EVENT4 4 45 0x7b 1192 1700 1 3 0x00 1205 1010 1100 0",e));
        Assert::IsTrue(e.screenSourceId==0 && e.waitEnd==1100 && e.screen==1700);
        Assert::IsTrue(Parse("EVENT3 4 45 0x7b 1192 1700 1 3 0x00 1205 1010 1100",e));
        Assert::IsTrue(e.screenSourceId==UINT32_MAX);
        for (const auto* bad : {"", "-1","4294967296","0 trailing"}) {
            const std::string line=std::string("EVENT4 4 45 0x7b 1192 1700 1 3 0x00 1205 1010 1100 ")+bad;
            Assert::IsFalse(Parse(line.c_str(),e));
        }
    }

    struct ClockRun
    {
        Meter meter;
        int64_t at=1000000;
        uint64_t source=0, epoch=1;
        void Step(int64_t interval, uint32_t eventId=1, uint32_t target=1, bool shared=true, double hz=24000.0/1001)
        {
            at+=interval;
            const auto t=at-105000;
            auto i=Frame(t);
            i.source=++source; i.hz=hz; i.outputEpoch=epoch; i.settledReserve=3;
            i.screenSourceId=target; i.requireSource=shared;
            i.clock={1,t-20,1000000,t-20,t-20}; i.capture=t-143608;
            i.callback=t-137878; i.dequeue=t-12334; i.slotWorkMs=10;
            auto e=Present(t,at);
            e.mode=3; e.screenSourceId=eventId; e.packetEnd=t+25;
            Assert::IsTrue(meter.SubmitIntent(i));
            meter.ObserveEvent(e);
            meter.Drain(1000000);
        }
    };

    struct DirectRun {
        Meter meter;
        int64_t at=1000000, submit=900000;
        uint64_t source=0;
        DirectRun() {
            meter.RequestReset(1);
            for (int n=0; n<8; ++n) Step(16681);
        }
        void Step(int64_t us, int change=0) {
            at+=us; submit+=16681;
            auto i=Frame(submit);
            i.source=++source;
            i.screenSourceId=2; i.requireSource=i.trackSources=true;
            i.clock={1,submit-20,1000000,submit-20,submit-20}; i.capture=submit-50000;
            auto e=Present(submit,at);
            e.mode=3; e.screenSourceId=2;
            switch (change) {
            case 1: e.screenSourceId=1; break;
            case 2: ++i.source; break;
            case 3: i.repeat=i.plannedRepeat=true; --i.source; break;
            case 4: e.disposition=2; e.screen=0; break;
            case 5: ++i.outputEpoch; break;
            case 6: ++i.viewport; break;
            case 7: e.mode=4; break;
            case 8: i.hz=60.5; break;
            case 9: e.flags=1; break;
            case 10: i.trackSources=false; break;
            case 11: ++i.revision; break;
            case 12: i.requireSource=false; break;
            case 13: ++i.generation; break;
            }
            Assert::IsTrue(meter.SubmitIntent(i));
            if (change!=14) meter.ObserveEvent(e);
            meter.Drain(1000000);
        }
    };

    TEST_METHOD(ScreenClockConfirmsOnlyCompensatingDirectPairsAndKeepsMeasuredTime)
    {
        for (int first : {17848,18015,15927}) {
            DirectRun r;
            const auto initial=r.meter.Snapshot();
            const auto since=r.meter.LatestDelay().phaseSince;
            Assert::IsTrue(since>0);
            r.Step(first);
            Assert::IsTrue(!r.meter.LatestDelay().screen && !r.meter.RejectedClock().count);
            r.Step(33361-first);
            const auto after=r.meter.Snapshot();
            const auto d=r.meter.LatestDelay();
            Assert::IsTrue(after.displayed==initial.displayed+2 && after.intervals==initial.intervals+2);
            Assert::IsTrue(!after.held && !after.gaps && !r.meter.RejectedClock().count);
            Assert::IsTrue(r.meter.RecoveredClock().count==1 && d.phaseSince==since &&
                d.screen==r.at && d.source==r.source && d.progress.paired && !d.progress.serial);
            r.Step(33300);
            Assert::IsTrue(r.meter.Snapshot().held==1 && r.meter.LatestDelay().progress.held==1);
        }
    }
    TEST_METHOD(ScreenClockCannotBridgeAnAmbiguousOrInterruptedSpan)
    {
        for (int change=1; change<=14; ++change) {
            DirectRun r;
            r.Step(18015);
            r.Step(15346,change);
            if (change==14) for (int n=0; n<18; ++n) r.Step(16681);
            Assert::IsTrue(!r.meter.RecoveredClock().count && r.meter.RejectedClock().count>0);
            if (change==4) Assert::IsTrue(r.meter.Snapshot().discarded==1);
            if (change==3) Assert::IsTrue(r.meter.Snapshot().plannedRepeats==1);
        }
        for (int second : {18015,16681,16100,14600,33361,0}) {
            DirectRun r;
            r.Step(18015); r.Step(second);
            Assert::IsTrue(!r.meter.RecoveredClock().count && r.meter.Snapshot().gaps>0);
        }
    }
    TEST_METHOD(ScreenClockDoesNotRepairAlternationLossOrReset)
    {
        for (int mode=0; mode<4; ++mode) {
            DirectRun r;
            r.Step(mode==3 ? 19000 : 18015);
            if (mode==0) { r.Step(15346); r.Step(18015); }
            if (mode==1) r.meter.ReportGap();
            if (mode==2) r.meter.RequestReset(r.submit+10);
            r.Step(mode==3 ? 14361 : 15346);
            Assert::IsTrue(r.meter.RecoveredClock().count==(mode==0 ? 1u : 0u));
            Assert::IsTrue(!r.meter.LatestDelay().screen);
            if (mode!=2) Assert::IsTrue(r.meter.Snapshot().gaps>0);
        }
    }

    TEST_METHOD(ScreenClockRejectsForeignEventsEvenAtIdenticalRates)
    {
        ClockRun c;
        for (int n=0;n<40;++n) c.Step(41708);
        Assert::IsTrue(c.meter.LatestDelay().stableSince>0 && c.meter.Headroom().samples>0);
        for (int n=0;n<50;++n) {
            c.Step(41708,0);
            Assert::IsTrue(!c.meter.LatestDelay().screen && !c.meter.Headroom().samples);
        }
        Assert::IsTrue(c.meter.RejectedClock().count==50 && c.meter.Snapshot().held==0);
        c.Step(41708,UINT32_MAX);
        c.Step(41708,1,UINT32_MAX);
        Assert::IsTrue(c.meter.RejectedClock().count==52 && !c.meter.LatestDelay().screen);
        for(int n=0;n<3;++n) c.Step(41708);
        Assert::IsTrue(!c.meter.LatestDelay().screen);
        c.Step(41708);
        Assert::IsTrue(c.meter.LatestDelay().screen==c.at && !c.meter.LatestDelay().stableSince);
        for(int n=0;n<28;++n) c.Step(41708);
        const auto d=c.meter.LatestDelay();
        Assert::IsTrue(d.stableSince && d.screen-d.stableSince>=1000000 && !d.flipChange);
    }

    TEST_METHOD(ScreenClockRejectsAlternationAndPreservesRealHolds)
    {
        ClockRun c;
        for(int n=0;n<40;++n) c.Step(41708);
        c.Step(83417);
        Assert::IsTrue(c.meter.Snapshot().held==1);
        for (int n=0;n<60;++n) {
            c.Step(n%2 ? 50041 : 33359);
            Assert::IsTrue(!c.meter.LatestDelay().screen);
        }
        for (int n=0;n<60;++n) c.Step(n%2 ? 46230 : 37180);
        Assert::IsTrue(!c.meter.LatestDelay().screen && c.meter.Snapshot().held==1);
        Assert::IsTrue(!c.meter.Headroom().samples && c.meter.RejectedClock().count>=60);
    }

    TEST_METHOD(ScreenClockReacquiresAcrossOutputAndRateChanges)
    {
        ClockRun c;
        for(int n=0;n<40;++n) c.Step(41708);
        ++c.epoch;
        c.Step(16683,1,0,true,60000.0/1001);
        Assert::IsTrue(!c.meter.LatestDelay().screen);
        for(int n=0;n<10;++n) c.Step(16683,0,0,true,60000.0/1001);
        Assert::IsTrue(c.meter.LatestDelay().screen==c.at);
        c.Step(41708,0,0);
        Assert::IsTrue(!c.meter.LatestDelay().screen);
        c.Step(41708,UINT32_MAX,0,false); // sole path, no DPC identity required
        Assert::IsTrue(c.meter.LatestDelay().screen==c.at);
        c.Step(41708,1,0,false);
        Assert::IsTrue(!c.meter.LatestDelay().screen);
    }

    TEST_METHOD(OnlyCompletedQueueWaitOnSameThreadAndContextIsAttributedOnce)
    {
        DisplayQueueWait q;
        q.Submit(1000,21,3,77,true);
        q.Submit(1005,22,4,45,false);
        q.Complete(1100,21,3);
        Assert::IsTrue(!q.Present(1192,45).end);
        q.Submit(2000,21,7,77,true);
        q.Submit(2010,21,8,45,false);
        q.Complete(2070,21,8);
        Assert::IsTrue(!q.Present(2080,45).end);
        q.Complete(2100,21,7);
        Assert::IsTrue(!q.Present(2192,77).end);
        auto found=q.Present(2192,45);
        Assert::IsTrue(found.begin==2010 && found.end==2100);
        Assert::IsTrue(!q.Present(2193,45).end);
    }

    TEST_METHOD(FrameCostExcludesOnlyMeasuredInDrawRefreshWaitAndKeepsPacketTail)
    {
        PassiveDisplayStatistics::HeadroomWindow w;
        auto i=Frame(1190);
        i.hz=50; i.perRefresh=true; i.slotWorkMs=19; i.drawWorkMs=17;
        i.drawBegin=1000; i.drawEnd=1180;
        PassiveDisplayProtocol::Message e{};
        Assert::IsTrue(PassiveDisplayProtocol::Parse("EVENT3 4 45 0x7b 1192 1700 1 3 0x00 1205 1010 1100",e));
        w.Record(i,e,1100,10000);
        Assert::IsTrue(w.LastDisplayWaitMs()==9 && w.Snapshot().peak.usedMs==11);
        const auto h=w.Snapshot();
        Assert::IsTrue(h.hasSubmission && h.submitPeak.usedMs==10);
        Assert::IsTrue(h.displayWaitAverageMs==9 && h.packetLagAverageMs==1);
        for (int n=0;n<6;++n) {
            auto j=i; auto f=e;
            if (n==0) j.drawBegin=1011;
            if (n==1) j.perRefresh=false;
            if (n==2) f.mode=4;
            if (n==3) f.waitEnd=1105;
            if (n==4) f.waitBegin=f.waitEnd=0;
            if (n==5) j.repeat=true;
            w.Clear(); w.Record(j,f,1100,10000);
            Assert::IsTrue(w.LastDisplayWaitMs()==0 && w.Snapshot().peak.usedMs==20);
            Assert::IsTrue(w.Snapshot().submitPeak.usedMs==19 && !w.Snapshot().displayWaitAverageMs);
        }
        for (auto line : {"EVENT3 4 45 0x7b 1192 1700 1 3 0x00 1205 1010",
            "EVENT3 4 45 0x7b 1192 1700 1 3 0x00 1205 1101 1100",
            "EVENT3 4 45 0x7b 1192 1700 1 3 0x00 1205 0 1100",
            "EVENT3 4 45 0x7b 1192 1700 1 3 0x00 1205 1000 1300"})
            Assert::IsFalse(PassiveDisplayProtocol::Parse(line,e));
    }

    TEST_METHOD(EpsonWaitAndPacketLagAreSeparateFromSubmissionBudget)
    {
        // Dec 18, 11:04:42, source 38519. The trace records slot cost,
        // display wait, Present and screen times. Reconstruct the draw bounds
        // and wait placement, and vary the unlogged packet completion time.
        const int64_t start=1651506266606LL, end=1651506267380LL;
        const int64_t screen=1651507883685LL, period=417083, ticks=10000000;
        for (int64_t packetDelay : {0LL,380000LL}) {
            Meter m;
            for (int n=-4; n<=120; ++n) {
                const auto offset=n*period;
                auto i=Frame(start+offset);
                i.source=38519+n; i.hz=24000.0/1001; i.end=end+offset;
                i.slotWorkMs=40.821; i.drawWorkMs=40.3;
                i.drawBegin=i.start-352680; i.drawEnd=i.start-50;
                auto e=Present(i.start,screen+offset);
                e.mode=3; e.packetEnd=i.end+packetDelay;
                e.waitEnd=e.screen-4*period;
                e.waitBegin=e.waitEnd-299730;
                m.ObserveEvent(e);
                Assert::IsTrue(m.SubmitIntent(i));
                m.Drain(ticks);
            }
            const auto h=m.Headroom();
            Assert::IsTrue(h.hasSubmission && h.frameSamples==120);
            Assert::AreEqual(29.973,h.displayWaitAverageMs,0.0001);
            Assert::AreEqual(packetDelay/10000.0,h.packetLagAverageMs,0.0001);
            Assert::AreEqual(10.848,h.OsdAverage().usedMs,0.0001);
            Assert::AreEqual(10.848,h.OsdPeak().usedMs,0.0001);
            Assert::AreEqual(10.848*2400.0/1001,h.OsdAverage().usedPercent,0.0001);
            // The older export still describes the full packet interval.
            const PresentationHeadroomV2 old=h;
            Assert::AreEqual(10.848+packetDelay/10000.0,old.average.usedMs,0.0001);
            const PresentationHeadroomV3 v6=h;
            Assert::AreEqual(10.848, v6.submitAverage.usedMs, 0.0001);
            Assert::IsTrue(h.hasWorstRemaining);
            Assert::AreEqual(1001.0/24-old.average.usedMs,h.worstRemainingMs,0.0001);
            Assert::IsTrue(m.Snapshot().intervals==124 && !m.Snapshot().held);
            m.ReportGap();
            Assert::IsFalse(m.Headroom().hasSubmission);
            Assert::IsFalse(m.Headroom().hasWorstRemaining);
        }
    }

    TEST_METHOD(HeadroomObserverReadsNewAndLegacyPacketsWithoutChangingCounts)
    {
        PassiveDisplayProtocol::Message e{};
        Assert::IsTrue(PassiveDisplayProtocol::Parse("EVENT2 4 45 0x7b 1002 1100 1 3 0x00 1007", e));
        Assert::IsTrue(e.packetEnd == 1007 && e.screen == 1100 && e.address == 123);
        Assert::IsTrue(PassiveDisplayProtocol::Parse("EVENT 4 45 0x7b 1002 1100 1 3 0x00", e));
        Assert::IsTrue(e.packetEnd == 0 && e.screen == 1100);
        for (auto line : {"EVENT2 4 45 0x7b 1002 1100 1 3 0x00",
            "EVENT2 4 45 0x7b 1002 1100 1 3 0x00 9223372036854775808",
            "EVENT2 4 45 0x7b 1002 1100 1 3 0x00 1007 1"})
            Assert::IsFalse(PassiveDisplayProtocol::Parse(line, e));
    }

    static void ObserveMargin(Meter& m, int64_t start, int64_t at, int64_t packet,
        double cost, uint32_t mode=3, uint64_t epoch=2, bool matched=true, double hz=50,
        double drawMs=-1, double renderHz=0, int64_t blockedTicks=5)
    {
        auto f = Frame(start);
        f.hz = hz; f.perRefresh = matched; f.outputEpoch = epoch; f.slotWorkMs = cost;
        f.drawWorkMs=drawMs; f.renderBudgetHz=renderHz; f.end=start+blockedTicks;
        auto e = Present(start, at);
        e.packetEnd = packet; e.mode = mode;
        m.ObserveEvent(e);  // batched delivery can precede Present return
        Assert::IsTrue(m.SubmitIntent(f));
        m.Drain(10000);
    }

    TEST_METHOD(HeadroomCountsOnlyThePacketTailAndKeepsRealQueueCushion)
    {
        Meter m;
        ObserveMargin(m, 1000, 1600, 1040, 4);
        Assert::IsTrue(m.Headroom().samples == 0);
        ObserveMargin(m, 1200, 1800, 1235, 6);
        const auto h = m.Headroom();
        Assert::IsTrue(h.samples == 1);
        Assert::AreEqual(11.0, h.workMs, 0.0001); // 20 - 6 - 3
        Assert::AreEqual(9.0, h.average.usedMs, 0.0001);
        Assert::AreEqual(45.0, h.average.usedPercent, 0.0001);
        Assert::AreEqual(11.0, h.average.remainingMs, 0.0001);
        Assert::AreEqual(56.5, h.flipMs, 0.0001); // Work excludes two queued refreshes
        ObserveMargin(m, 1400, 2000, 1403, 22);
        Assert::AreEqual(-2.0, m.Headroom().workMs, 0.0001); // overlapped Present
        Assert::AreEqual(56.5, m.Headroom().flipMs, 0.0001); // minima can differ
        const auto pair=m.Headroom();
        Assert::IsTrue(pair.frameSamples==2);
        Assert::AreEqual(15.5, pair.average.usedMs, 0.0001);
        Assert::AreEqual(77.5, pair.average.usedPercent, 0.0001);
        Assert::AreEqual(4.5, pair.average.remainingMs, 0.0001);
        Assert::AreEqual(22.0, pair.peak.usedMs, 0.0001);
        Assert::AreEqual(110.0, pair.peak.usedPercent, 0.0001);
        Assert::AreEqual(-2.0, pair.peak.remainingMs, 0.0001);
        Assert::AreEqual(14.0, pair.submitAverage.usedMs, 0.0001);
        Assert::AreEqual(70.0, pair.submitAverage.usedPercent, 0.0001);
        Assert::AreEqual(1.5, pair.packetLagAverageMs, 0.0001);
        Assert::AreEqual(110.0, pair.submitPeak.usedPercent, 0.0001);
        Assert::AreEqual(-2.0, pair.submitPeak.remainingMs, 0.0001);
        Assert::IsTrue(m.Snapshot().held == 0);
    }

    TEST_METHOD(HeadroomDetectsALatePacketWithoutMovingItsDeadlineToALaterRefresh)
    {
        Meter m;
        ObserveMargin(m, 1000, 1200, 1040, 4);
        ObserveMargin(m, 1390, 1600, 1430, 5);
        Assert::AreEqual(-3.0, m.Headroom().flipMs, 0.0001);
        Assert::IsTrue(m.Snapshot().held == 1);
        // The next interval starts from the actual display without carrying debt.
        for (int n=1; n<=500; ++n) {
            const int at = 1600 + n*200;
            ObserveMargin(m, at-100, at, at-80, 6);
            if (n == 249) Assert::AreEqual(8.5, m.Headroom().peak.usedMs, 0.0001);
            if (n == 250) {
                const auto h=m.Headroom();
                Assert::IsTrue(h.frameSamples==250);
                Assert::AreEqual(7.5, h.peak.usedMs, 0.0001);
                Assert::AreEqual(7.5, h.average.usedMs, 0.0001);
                Assert::AreEqual(-3.0, h.flipMs, 0.0001);
            }
            if (n == 499) Assert::AreEqual(-3.0, m.Headroom().flipMs, 0.0001);
        }
        Assert::AreEqual(8.0, m.Headroom().flipMs, 0.0001);
        Assert::IsTrue(m.Headroom().samples == 500);
    }

    TEST_METHOD(HeadroomRejectsDiscontinuousAndUnavailableEvidence)
    {
        for (int n=0; n<11; ++n) {
            Meter m;
            ObserveMargin(m, 1000, 1200, 1040, 4);
            ObserveMargin(m, 1200, 1400, 1240, 4);
            Assert::IsTrue(m.Headroom().samples == 1);
            if (n==0) m.ReportGap();
            else if (n==1) { m.RequestReset(1401); m.Drain(10000); }
            else ObserveMargin(m, 1400, n==2 ? 0 : 1600,
                n==3 ? 0 : n==4 ? 1401 : n==5 ? 1601 : 1440,
                n==6 ? -1 : 4, n==7 ? 4 : 3, n==8 ? 3 : 2, n!=9, n==10 ? 60 : 50);
            Assert::IsTrue(m.Headroom().samples == 0 && m.Headroom().frameSamples == 0);
        }
    }

    TEST_METHOD(HeadroomUsesOutputPeriodsAtFilmAndHighRefreshRates)
    {
        for (double hz : {24000.0/1001, 24., 25., 30., 50., 60000.0/1001, 60., 120.}) {
            Meter m;
            const auto period = static_cast<int64_t>(std::llround(10000 / hz));
            ObserveMargin(m, 980, 1000, 985, 3, 3, 2, true, hz);
            ObserveMargin(m, 1000, 1000 + period, 1005, 3, 3, 2, true, hz);
            Assert::AreEqual(1000/hz - 3.0, m.Headroom().workMs, 0.0001);
            Assert::AreEqual(3.0*hz/10, m.Headroom().average.usedPercent, 0.0001);
            Assert::AreEqual(1000/hz - 3.0, m.Headroom().peak.remainingMs, 0.0001);
            Assert::AreEqual(1000/hz - 0.5, m.Headroom().flipMs, 0.0001);
        }
    }

    TEST_METHOD(FrameUsageIsIndependentOfTheEpsonPresentationQueue)
    {
        Meter m;
        const double hz=24000.0/1001;
        ObserveMargin(m, 1000, 2195, 1005, 4, 3, 2, true, hz);
        ObserveMargin(m, 1417, 2612, 1422, 4, 3, 2, true, hz);
        const auto h=m.Headroom();
        Assert::AreEqual(119.00833, h.flipMs, 0.0001);
        Assert::AreEqual(4.0, h.average.usedMs, 0.0001);
        Assert::AreEqual(9.59041, h.average.usedPercent, 0.0001);
        Assert::AreEqual(37.70833, h.average.remainingMs, 0.0001);
        Assert::AreEqual(h.average.remainingMs,h.peak.remainingMs,0.0001);
    }

    TEST_METHOD(FramePeakPairsTimeUsageAndMarginAtThatFramesRate)
    {
        Meter m;
        ObserveMargin(m, 1000, 1200, 1005, 4);
        ObserveMargin(m, 1200, 1400, 1205, 4);
        ObserveMargin(m, 1400, 1600, 1405, 3.9999, 3, 2, true, 50.005);
        const auto h=m.Headroom();
        Assert::IsTrue(h.frameSamples == 2);
        Assert::AreEqual((20.0+3.9999*50.005/10)/2, h.average.usedPercent, 0.000001);
        Assert::AreEqual(4.0, h.peak.usedMs, 0.000001);
        Assert::AreEqual(20.0, h.peak.usedPercent, 0.000001);
        Assert::AreEqual(16.0, h.peak.remainingMs, 0.000001);
        Assert::AreEqual(1000.0/50.005-3.9999, h.worstRemainingMs, 0.000001);
        Assert::IsTrue(h.worstRemainingMs<h.peak.remainingMs);
    }

    TEST_METHOD(WindowedCopyCountsWorkThroughPacketCompletionWithoutVsyncOrFlipCredit)
    {
        for (auto mode : {5u,6u}) {
            Meter m;
            ObserveMargin(m,1000,1400,1050,-1,mode,2,true,50,2,50,100);
            ObserveMargin(m,1200,1600,1250,-1,mode,2,true,50,2,50,100);
            ObserveMargin(m,1400,1800,1460,-1,mode,2,true,50,3,50,10);
            const auto h=m.Headroom();
            Assert::IsTrue(h.frameSamples==2 && !h.samples && !h.flipMs && !h.workMs);
            Assert::AreEqual(8.0,h.average.usedMs,0.0001); // (2+5 and 3+6)
            Assert::AreEqual(40.0,h.average.usedPercent,0.0001);
            Assert::AreEqual(9.0,h.peak.usedMs,0.0001);
            Assert::AreEqual(2.5,h.submitAverage.usedMs,0.0001);
            Assert::AreEqual(5.5,h.packetLagAverageMs,0.0001);
            Assert::IsTrue(!h.displayWaitAverageMs);
            Assert::IsTrue(m.Snapshot().intervals==2 && !m.Snapshot().held && !m.LatestDelay().flipChange);
            ObserveMargin(m,1600,2000,1650,4,3);
            Assert::IsTrue(!m.Headroom().frameSamples);
            ObserveMargin(m,1800,2200,1805,4,3);
            Assert::AreEqual(4.0,m.Headroom().peak.usedMs,0.0001);
            ObserveMargin(m,2000,2400,2050,-1,mode,2,true,50,2,50);
            Assert::IsTrue(!m.Headroom().frameSamples && !m.LatestDelay().flipChange);
        }
    }

    // 60 kHz synthetic QPC gives exactly 1000 ticks per refresh at 60 Hz.
    // Submit at a constant cadence so only the observed screen time varies.
    static Intent FilmIntent(int n, double hz=60)
    {
        auto i = Frame(1000 + 2500*n);
        i.source = 100 + n;
        i.hz = hz;
        i.cadenceHz = 24;
        i.perRefresh = false;
        i.screenSourceId = 0;
        return i;
    }
    static PassiveDisplayProtocol::Message FilmScreen(const Intent& i, int64_t at, unsigned mode=3)
    {
        auto e = Present(i.start, at);
        e.screenSourceId = i.screenSourceId;
        e.mode = mode;
        return e;
    }
    static void ObserveFilm(Meter& m, const Intent& i, const PassiveDisplayProtocol::Message& e)
    {
        Assert::IsTrue(m.SubmitIntent(i));
        m.ObserveEvent(e);
        m.Drain(60000);
    }

    TEST_METHOD(SourcePacedFilmReportsDrawAndPacketCostWithoutCreatingFlipEvidence)
    {
        for (double source : {24.,24000./1001}) {
            for (unsigned mode : {3u,4u,8u}) {
                Meter m;
                for (int n=0;n<=160;++n) {
                    auto i=FilmIntent(n,59.951);
                    i.renderBudgetHz=i.cadenceHz=source;
                    i.drawWorkMs=n==0 ? 40. : (n==154 ? 9. : 4.);
                    i.slotWorkMs=-1.;
                    auto e=FilmScreen(i,6000+int64_t(std::llround(n*59.951/source))*1001,mode);
                    e.packetEnd=i.start+120; // two ms, independent of display residence
                    ObserveFilm(m,i,e);
                }
                const auto h=m.Headroom();
                Assert::IsTrue(h.frameSamples==120 && !h.smoothMotion && !h.sourceSamples);
                Assert::IsTrue(!h.samples && !h.flipMs && !h.workMs && !h.displayWaitAverageMs);
                Assert::AreEqual(6.+5./120,h.average.usedMs,.00001);
                Assert::AreEqual(11.,h.peak.usedMs,.00001);
                Assert::AreEqual(11.*source/10.,h.peak.usedPercent,.00001);
                Assert::AreEqual(1000./source-11.,h.peak.remainingMs,.00001);
                Assert::IsTrue(!m.Snapshot().intervals && !m.Snapshot().held && m.Snapshot().gaps==160);
                Assert::IsTrue(m.Cadence().intervals==160 && !m.Cadence().extraRefreshes);
                auto s=Example(true);
                s.headroom=h;
                s.playbackPhase=OsdPlaybackSession::Phase::Counting;
                s.displayCounters.fresh=true;
                s.displayCounters.cutoff=10;
                s.displayCounters.lastPresent=900;
                s.filmCadence=m.Cadence();
                StatsData::FrameHistory saved;
                s.UpdateFrameHistory(saved,1000,59.951);
                Assert::IsTrue(s.frameHistoryText.IsEmpty() && saved.present==900);
                const auto rows=StatsOverlayWindow::BuildStatsRows(s);
                const auto text=Find(rows,L"Frame (5s):").value;
                // The raw window above still includes both milliseconds
                // of packet latency. The OSD and its saved history report
                // only the per-source submission using the film budget.
                Assert::IsTrue(h.hasSubmission);
                Assert::AreEqual(4.+5./120,saved.average,.00001);
                Assert::AreEqual(9.,saved.peak,.00001);
                Assert::IsTrue(text.find(L"avg 4.04 ms")!=std::wstring::npos &&
                    text.find(L"max 9.00 ms (22%)")!=std::wstring::npos);
            }
        }
    }

    TEST_METHOD(SourcePacedCostsCannotBridgeMissingTimingOrChangedOutput)
    {
        for (int fault=0;fault<11;++fault) {
            Meter m;
            for (int n=0;n<3;++n) {
                auto i=FilmIntent(n);
                i.drawWorkMs=4.;
                i.renderBudgetHz=24.;
                auto e=FilmScreen(i,6000+2500*n+(n%2)*500);
                e.packetEnd=i.start+60;
                if (n==2) switch(fault) {
                    case 0: e.packetEnd=0; break;
                    case 1: i.drawWorkMs=-1.; break;
                    case 2: e.mode=4; break;
                    case 3: ++i.revision; break;
                    case 4: ++i.source; break;
                    case 5: ++i.outputEpoch; break;
                    case 6: i.repeat=true; break;
                    case 7: i.perRefresh=true; i.motionInput=i.source; break;
                    case 8: i.renderBudgetHz=60; break;
                    case 9: e.screenSourceId=1; break;
                    case 10: m.ReportGap(); break;
                }
                ObserveFilm(m,i,e);
                Assert::IsTrue(m.Headroom().frameSamples==(n==1 ? 1u : 0u));
            }
        }
    }

    TEST_METHOD(FilmCadenceCountsOnlyRefreshesBeyondThreeWithoutChangingCorrectionInputs)
    {
        for (auto mode : {3u, 4u, 5u, 6u, 8u}) {
            Meter m;
            int n=0, tick=15000;
            for (int span : {0,2,3,3,2,2,3,4,2,5}) {
                auto i=FilmIntent(n);
                tick+=span*1000;
                ObserveFilm(m,i,FilmScreen(i,tick,mode));
                const auto c=m.Cadence();
                Assert::IsTrue(c.eligible==(n>0) && c.intervals==n);
                Assert::IsTrue(c.extraRefreshes==(n<7 ? 0 : n<9 ? 1 : 3));
                ++n;
            }
            auto d=m.Snapshot();
            Assert::IsTrue(d.displayed==10 && d.gaps==9 && !d.intervals && !d.held &&
                !d.repeated && !d.dxgiHeld && !d.discarded);
        }
    }

    TEST_METHOD(FilmCadenceAllowsPhaseSlipsAcrossLongNoisyFractionalRuns)
    {
        for (double hz : {59.951,60000./1001,60.}) {
            for (double input : {24.,24000./1001}) {
                Meter m;
                int64_t prior=0;
                int expected=0;
                for (int n=0; n<=4800; ++n) {
                    auto i=FilmIntent(n,hz);
                    i.cadenceHz=input;
                    i.start=1000+std::llround(n*60000./input);
                    i.end=i.start+5;
                    // Perfect display quantization, then force two late flips.
                    const auto cycle=static_cast<int64_t>(std::floor(n*hz/input)) +
                        (n>=1621 ? 2 : 0) + (n>=3719 ? 3 : 0);
                    if (cycle-prior>3) expected+=static_cast<int>(cycle-prior-3);
                    prior=cycle;
                    const auto tick=15000+std::llround(cycle*60000./hz)+(n%3-1)*8;
                    ObserveFilm(m,i,FilmScreen(i,tick,5));
                    Assert::IsTrue(m.Cadence().extraRefreshes==static_cast<uint64_t>(expected));
                }
                Assert::IsTrue(m.Cadence().intervals==4800 && expected>=3);
            }
        }
    }

    TEST_METHOD(FilmCadenceRejectsMissingAmbiguousOrCrossContextEvidence)
    {
        for (int fault=0; fault<21; ++fault) {
            Meter m;
            auto a=FilmIntent(0), b=FilmIntent(1);
            auto x=FilmScreen(a,5000), y=FilmScreen(b,9000);
            switch (fault) {
            case 0: b.generation++; break;
            case 1: b.outputEpoch++; break;
            case 2: b.revision++; break;
            case 3: b.viewport++; break;
            case 4: b.source++; break;
            case 5: b.repeat=true; break;
            case 6: a.plannedRepeat=true; break;
            case 7: b.timing.plannedDrop=101; break;
            case 8: b.perRefresh=true; break;
            case 9: a.cadenceHz=25; break;
            case 10: b.cadenceHz=24000./1001; break;
            case 11: b.hz=59.94; break;
            case 12: y.screenSourceId=1; break;
            case 13: x.screenSourceId=UINT32_MAX; break;
            case 14: y.mode=5; break;
            case 15: y.screen+=100; break;
            case 16: y.screen=21000; break;
            case 17: y.flags=1; break;
            case 18: y.disposition=2; break;
            case 19: b.source=a.source; break;
            case 20: b.cadenceHz=0; break;
            }
            ObserveFilm(m,a,x);
            ObserveFilm(m,b,y);
            auto c=m.Cadence();
            Assert::IsTrue(!c.eligible && !c.intervals && !c.extraRefreshes);
        }
    }

    TEST_METHOD(FilmCadenceSurvivesBatchesAndFractionalRatesButDoesNotBridgeLoss)
    {
        for (double hz : {59.951,60000./1001,60.}) {
            Meter m;
            auto a=FilmIntent(0,hz), b=FilmIntent(1,hz), c=FilmIntent(2,hz);
            a.cadenceHz=b.cadenceHz=c.cadenceHz=24000./1001;
            Assert::IsTrue(m.SubmitIntent(a) && m.SubmitIntent(b));
            m.ObserveEvent(FilmScreen(b,9004));
            m.ObserveEvent(FilmScreen(a,5000));
            m.Drain(60000);
            Assert::IsTrue(m.Cadence().eligible && m.Cadence().extraRefreshes==1);
            m.ReportGap();
            ObserveFilm(m,c,FilmScreen(c,13008));
            Assert::IsTrue(!m.Cadence().eligible && m.Cadence().intervals==1);
            m.RequestReset(c.end+1);
            m.Drain(60000);
            Assert::IsTrue(!m.Cadence().intervals && !m.Cadence().extraRefreshes);
        }
    }

    TEST_METHOD(FilmCadenceDoesNotCountAcrossDiscardOrSmoothMotionToggle)
    {
        Meter m;
        for (int n=0;n<7;++n) {
            auto i=FilmIntent(n);
            auto e=FilmScreen(i,6000+4000*n);
            if (n==1) e.disposition=2;
            if (n==2) --i.source;
            if (n==3 || n==4) {
                i.perRefresh=true;
                i.cadenceHz=0;
                i.motionInput=i.source;
                i.motionSourceHz=24;
            }
            ObserveFilm(m,i,e);
            Assert::IsTrue(m.Cadence().extraRefreshes==(n==6 ? 1 : 0));
        }
        Assert::IsTrue(m.Cadence().intervals==1 && m.Snapshot().held==3);
    }

    TEST_METHOD(CadenceRowSeparatesExpectedPatternExtraRefreshesAndMissingEvidence)
    {
        auto s=Example(true);
        s.hasPlaybackCounters=true;
        s.refreshRate=24;
        s.displayRefreshRate=59.951;
        s.displayCounters.cutoff=100;
        s.displayCounters.fresh=true;
        s.cadenceIntervalEstimate=L"Repeat every <1s";
        Assert::IsTrue(s.CadenceText().Find(L"N/A")>0);
        s.filmCadence={24,59.951,12,0,true};
        auto rows=StatsOverlayWindow::BuildStatsRows(s);
        Assert::IsTrue(Find(rows,L"Cadence:").value==L"3:2 expected   0 extra refreshes");
        for (auto& row:rows) Assert::IsFalse(row.label==L"Frame interval:");
        s.filmCadence.extraRefreshes=1;
        Assert::IsTrue(s.CadenceText()==L"3:2 expected   1 extra refresh");
        Assert::IsTrue(s.OutputByCause().unplannedRepeats==0);
        VerifyNative(s);
        s.displayCounters.fresh=false;
        Assert::IsTrue(s.CadenceText().Find(L"N/A")>0);
        s.displayCounters.fresh=true;
        s.displayCounters.error=1;
        Assert::IsTrue(s.CadenceText().Find(L"N/A")>0);
        s.displayCounters.error=0;
        s.headroom.smoothMotion=true;
        Assert::IsTrue(s.CadenceText()==L"Smooth Motion");
        s.headroom.smoothMotion=false;
        s.displayRefreshRate=24;
        Assert::IsTrue(s.CadenceText()==L"1:1");
        Assert::IsTrue(Find(StatsOverlayWindow::BuildStatsRows(s),L"Frame interval:").value.size()>0);
        s.displayRefreshRate=60;
        Assert::IsTrue(s.CadenceText().Find(L"N/A")>0);
        s.playbackPhase=OsdPlaybackSession::Phase::WarmingUp;
        Assert::IsTrue(s.CadenceText().Find(L"Measuring")>0);
    }

    TEST_METHOD(FilmFiCadenceReportsOnlyAnActiveFilmFiSchedule)
    {
        auto s=Example(true);
        s.hasPlaybackCounters=true;
        s.refreshRate=24;
        s.displayRefreshRate=48;
        s.cadenceIntervalEstimate=L"Repeat every <1s";
        s.headroom.smoothMotion=true;
        Assert::IsTrue(s.CadenceText()==L"Smooth Motion"); // Older renderer.
        s.filmFiActive=true;
        for (double hz : {48.0,59.94,60.0}) {
            s.displayRefreshRate=hz;
            const auto rows=StatsOverlayWindow::BuildStatsRows(s);
            Assert::IsTrue(Find(rows,L"Cadence:").value==L"FilmFI");
            for (const auto& row:rows) Assert::IsFalse(row.label==L"Frame interval:");
        }
        s.headroom.smoothMotion=false;
        s.displayRefreshRate=24;
        Assert::IsTrue(s.CadenceText()==L"1:1");
    }

    TEST_METHOD(FilmFiSportsLabelRequiresAnActiveScheduleOnSportsInput)
    {
        auto s=Example(true);
        s.hasPlaybackCounters=true;
        s.cadenceIntervalEstimate=L"Measuring";
        for (double input : {60000./1001.,60.}) {
            s.refreshRate=input;
            s.displayRefreshRate=input;
            s.headroom.smoothMotion=true;
            s.filmFiActive=false;
            Assert::IsTrue(s.CadenceText()==L"Smooth Motion");
            s.filmFiActive=true;
            const auto rows=StatsOverlayWindow::BuildStatsRows(s);
            Assert::IsTrue(Find(rows,L"Cadence:").value==L"FilmFI Sports");
            Assert::IsTrue(Find(rows,L"Frame interval:").value==L"Measuring");
            s.headroom.smoothMotion=false;
            Assert::IsTrue(s.CadenceText()==L"1:1");
        }
    }

    TEST_METHOD(CadenceManualResetIsRelativeAndNewSessionClearsTheBaseline)
    {
        OsdOutputBaseline baseline;
        OsdCounters vp{};
        DisplayCountersV2 d{};
        d.cutoff=100;
        DisplayCadenceV1 film{24,60,100,5,true};
        baseline.Apply(vp,d,true,&film);
        Assert::IsTrue(!film.intervals && !film.extraRefreshes);
        film={24,60,106,7,true};
        baseline.Apply(vp,d,false,&film);
        Assert::IsTrue(film.intervals==6 && film.extraRefreshes==2);
        d.cutoff=200;
        film={24,60,102,6,true};
        baseline.Apply(vp,d,false,&film);
        Assert::IsTrue(film.intervals==102 && film.extraRefreshes==6);
    }

    TEST_METHOD(WindowedFilmUsesDrawBudgetAndPreservesUnmatchedCadenceCounters)
    {
        Meter m;
        for (int n=0;n<=121;++n) {
            const int start=1000+n*417;
            ObserveMargin(m,start,start+350,start+30,-1,5,2,false,60,n==1?42:1,24,100);
            if (n==120) Assert::AreEqual(45.0,m.Headroom().peak.usedMs,0.0001);
        }
        const auto h=m.Headroom();
        Assert::IsTrue(h.frameSamples==120 && !h.samples);
        Assert::AreEqual(4.0,h.peak.usedMs,0.0001);
        Assert::AreEqual(9.6,h.peak.usedPercent,0.0001);
        Assert::AreEqual(1000.0/24-4,h.worstRemainingMs,0.0001);
        Assert::AreEqual(1.0,h.submitPeak.usedMs,0.0001);
        Assert::AreEqual(2.4,h.submitPeak.usedPercent,0.0001);
        const auto counts=m.Snapshot();
        Assert::IsTrue(counts.displayed==122 && counts.gaps==121 && !counts.intervals && !counts.held);
        m.ReportGap();
        Assert::IsTrue(!m.Headroom().frameSamples);
    }

    TEST_METHOD(WindowedCopyDropsStaleAndUnprovenReadings)
    {
        for (int n=0;n<8;++n) {
            Meter m;
            ObserveMargin(m,1000,1400,1050,-1,5,2,true,50,2,50);
            ObserveMargin(m,1200,1600,1250,-1,5,2,true,50,2,50);
            Assert::IsTrue(m.Headroom().frameSamples==1);
            ObserveMargin(m,1400,n==0?0:1800,n==1?0:n==2?1401:n==3?1801:1450,
                -1,5,n==4?3:2,true,50,n==5?-1:2,n==6?0:n==7?24:50);
            Assert::IsTrue(!m.Headroom().frameSamples);
        }
    }

    TEST_METHOD(GpuCompletionHeadroomPairsEachFrameAndExpiresAtFiveSeconds)
    {
        Meter m;
        ObserveMargin(m,1000,1600,1005,2);
        // 50 Hz. One 10 ms submission completes 13 ms later, the next
        // 15 ms submission overlaps completion. The two peaks cannot add.
        ObserveMargin(m,1200,1800,1335,10);
        ObserveMargin(m,1400,2000,1403,15);
        auto h=m.Headroom();
        Assert::IsTrue(h.hasWorstRemaining && h.frameSamples==2);
        Assert::AreEqual(19.0,h.average.usedMs,0.0001);
        Assert::AreEqual(23.0,h.peak.usedMs,0.0001);
        Assert::AreEqual(1.0,h.average.remainingMs,0.0001);
        Assert::AreEqual(-3.0,h.worstRemainingMs,0.0001);
        Assert::AreEqual(15.0,h.submitPeak.usedMs,0.0001);
        for (int n=2;n<=250;++n) {
            const int start=1200+n*200;
            ObserveMargin(m,start,start+600,start+5,4);
        }
        h=m.Headroom();
        Assert::IsTrue(h.frameSamples==250);
        Assert::AreEqual(5.0,h.worstRemainingMs,0.0001);
        Assert::AreEqual(-3.0,h.workMs,0.0001); // distinct ten-second history
        ObserveMargin(m,51400,52000,0,4);
        Assert::IsFalse(m.Headroom().hasWorstRemaining);
        Assert::IsTrue(m.Headroom().frameSamples==0);
    }

    TEST_METHOD(FrameHistoryMarksMissingAndPartialSamplesWithoutChangingLiveCounters)
    {
        auto s=Example(true);
        StatsData::FrameHistory saved;
        s.displayCounters.fresh=true;
        s.displayCounters.cutoff=10;
        s.displayCounters.lastPresent=600;
        s.headroom.frameSamples=300;
        s.headroom.average.usedMs=8.185;
        s.headroom.peak.usedMs=9.558;
        s.UpdateFrameHistory(saved,1000,59.941);
        Assert::IsTrue(saved.tick==1000 && s.frameHistoryText.IsEmpty());
        s.UpdateFrameHistory(saved,2000,59.941);
        Assert::IsTrue(saved.tick==1000); // redraw cannot renew a measurement
        s.displayCounters.fresh=false;
        s.displayCounters.error=WAIT_TIMEOUT;
        s.headroom={};
        s.UpdateFrameHistory(saved,13000,0);
        Assert::IsTrue(s.frameHistoryText.Find(L"12 s ago")==0 && s.frameHistoryText.Find(L"9.56 ms")>0);
        Assert::IsTrue(!s.headroom.frameSamples && !s.displayCounters.fresh && s.displayCounters.error==WAIT_TIMEOUT);
        Graphics g;
        const auto rows=StatsOverlayLayout::Arrange(g.dc,StatsOverlayWindow::BuildStatsRows(s));
        Assert::IsTrue(Find(rows,L"Frame (5s):").value==s.frameHistoryText.GetString());
        const int width=StatsOverlayLayout::Width-StatsOverlayLayout::Padding-StatsOverlayLayout::ValueX(g.dc);
        const auto& value=Find(rows,L"Frame (5s):").value;
        Assert::IsTrue(StatsOverlayLayout::FitText(g.dc,value,width)==value);
        s.displayCounters.fresh=true;
        s.displayCounters.error=0;
        s.displayCounters.lastPresent=1200;
        s.headroom.frameSamples=4;
        s.UpdateFrameHistory(saved,14000,59.941);
        Assert::IsTrue(s.frameHistoryText.Find(L"13 s ago")==0 && saved.present==600);
        s.UpdateFrameHistory(saved,17000,59.941);
        Assert::IsTrue(s.frameHistoryText.Find(L"Partial")==0);
        s.headroom.frameSamples=300;
        s.headroom.peak.usedMs=4.25;
        s.UpdateFrameHistory(saved,18000,59.941);
        Assert::IsTrue(saved.peak==4.25 && s.frameHistoryText.IsEmpty());
        s.headroom={};
        auto prior=saved;
        ++s.displayCounters.cutoff;
        s.UpdateFrameHistory(prior,18500,59.941);
        Assert::IsTrue(!prior.present && s.frameHistoryText.IsEmpty());
        --s.displayCounters.cutoff;
        s.UpdateFrameHistory(saved,19000,24);
        Assert::IsTrue(!saved.present && s.frameHistoryText.IsEmpty());
        s.displayCounters.cutoff=0;
        s.UpdateFrameHistory(saved,20000,0);
        Assert::IsTrue(!saved.present && s.frameHistoryText.IsEmpty());
    }

    TEST_METHOD(FrameHistoryKeepsSubmissionTimesWhenPacketCompletionTrailsTheNextDraw)
    {
        auto s=Example(true);
        Graphics g;
        const auto frame=[&] {
            const auto rows=StatsOverlayLayout::Arrange(g.dc,StatsOverlayWindow::BuildStatsRows(s));
            return Find(rows,L"Frame (5s):").value;
        };
        StatsData::FrameHistory saved;
        s.displayCounters.fresh=true;
        s.displayCounters.cutoff=10;
        s.displayCounters.lastPresent=600;
        auto& h=s.headroom;
        h.frameSamples=120;
        h.average={55.70,133.55,-13.99};
        h.peak={56.28,134.94,-14.57};
        h.hasSubmission=true;
        h.submitAverage={2.87,6.88,38.84};
        h.submitPeak={3.34,8.01,38.37};
        h.packetLagAverageMs=52.83;
        s.UpdateFrameHistory(saved,1000,23.976);
        Assert::IsTrue(frame()==L"avg 2.87 ms (7%)   max 3.34 ms (8%)");
        VerifyNative(s);

        s.displayCounters.fresh=false;
        s.UpdateFrameHistory(saved,3000,23.976);
        Assert::IsTrue(frame()==L"2 s ago   avg 2.87 ms   max 3.34 ms");
        s.displayCounters.fresh=true;
        h.frameSamples=4;
        h.submitAverage={2.15,5.15,39.56};
        s.UpdateFrameHistory(saved,17000,23.976);
        Assert::IsTrue(frame()==L"Partial   avg 2.15 ms   max 3.34 ms");
        Assert::IsTrue(h.average.usedMs==55.70 && h.peak.usedMs==56.28 && h.packetLagAverageMs==52.83);

        // Older observers lack a separate submission measurement.
        h.hasSubmission=false;
        s.UpdateFrameHistory(saved,18000,23.976);
        Assert::IsTrue(frame()==L"Partial   avg 55.70 ms   max 56.28 ms");
    }

    TEST_METHOD(SmoothMotionCostsUseCompleteInputsAndIndividualOutputs)
    {
        auto w=std::make_unique<PassiveDisplayStatistics::HeadroomWindow>();
        int64_t clock=100000;
        const auto push=[&](uint64_t input, bool first, double work, int tail, double hz=24.0) {
            clock+=16667;
            auto i=Frame(clock-9000);
            i.hz=60; i.slotWorkMs=work; i.drawWorkMs=work;
            i.motionInput=input; i.motionSourceHz=hz; i.firstMotionDraw=first;
            // Selected picture and input packet are deliberately different.
            i.source=uint64_t(clock);
            auto e=Present(i.start,clock); e.mode=3; e.packetEnd=i.end+tail;
            w->Record(i,e,clock-16667,1000000);
        };
        push(10,false,1,0); // observer joined mid-picture
        push(11,true,12,2000);
        push(11,false,1,1000);
        Assert::IsTrue(w->Snapshot().smoothMotion && !w->Snapshot().sourceSamples);
        push(12,true,17,1000);
        push(12,false,1,2000);
        push(12,false,1,1000);
        push(13,true,2,0);
        const auto h=w->Snapshot();
        Assert::IsTrue(h.sourceSamples==2 && h.frameSamples==7);
        // The two input batches cost 14 and 20. Overlapping packet tails
        // must not be added again to the input's work.
        Assert::AreEqual(17.0,h.sourceAverage.usedMs,0.00001);
        Assert::AreEqual(40.8,h.sourceAverage.usedPercent,0.00001);
        Assert::AreEqual(20.0,h.sourcePeak.usedMs,0.00001);
        Assert::AreEqual(48.0,h.sourcePeak.usedPercent,0.00001);
        Assert::AreEqual(42.0/7,h.average.usedMs,0.00001);
        Assert::AreEqual(18.0,h.peak.usedMs,0.00001);
        Assert::AreEqual(108.0,h.peak.usedPercent,0.00001);
        auto stats=Example(true);
        stats.headroom=h;
        stats.displayCounters.fresh=true;
        Graphics g;
        const auto rows=StatsOverlayLayout::Arrange(g.dc,StatsOverlayWindow::BuildStatsRows(stats));
        Assert::IsTrue(Find(rows,L"Source (5s):").value==L"avg 17.00 ms (41%)   max 20.00 ms (48%)");
        Assert::IsTrue(Find(rows,L"Output (5s):").value==L"avg 5.00 ms (30%)   max 17.00 ms (102%)");
        VerifyNative(stats);
        push(14,true,4,0,25);
        Assert::IsTrue(!w->Snapshot().sourceSamples && w->Snapshot().frameSamples==1);
        push(15,true,5,0,25);
        Assert::AreEqual(10.0,w->Snapshot().sourcePeak.usedPercent,0.00001);
        push(0,false,3,0,0);
        Assert::IsTrue(!w->Snapshot().smoothMotion && w->Snapshot().frameSamples==1);
        Assert::IsTrue(w->Snapshot().samples==10 && !w->Snapshot().sourceSamples);
        push(16,true,9,0);
        Assert::IsTrue(!w->Snapshot().sourceSamples && w->Snapshot().frameSamples==1);
        w->Clear();
        push(16,false,1,0);
        push(17,true,13,0);
        Assert::IsTrue(!w->Snapshot().sourceSamples);
        for (int j=18;j<=319;++j) push(j,true,1,0);
        const auto rolling=w->Snapshot();
        Assert::IsTrue(rolling.frameSamples==300 && rolling.sourceSamples==299);
        Assert::AreEqual(1.0,rolling.sourcePeak.usedMs,0.00001);
    }

    TEST_METHOD(SmoothMotionShowsTwoIndependentRowsOnlyWhileMixing)
    {
        auto s=Example(true);
        Graphics g;
        const auto rows=[&] { return StatsOverlayLayout::Arrange(g.dc,StatsOverlayWindow::BuildStatsRows(s)); };
        s.displayCounters.fresh=true;
        s.headroom.smoothMotion=true;
        s.headroom.frameSamples=300;
        s.headroom.average={8.59,51.5,8.09};
        s.headroom.peak={18.69,112.04,-2.01};
        s.frameHistoryText=L"stale";
        Assert::IsTrue(Find(rows(),L"Source (5s):").value==L"---");
        s.headroom.sourceSamples=119;
        s.headroom.sourceAverage={14.5,34.8,27.17};
        s.headroom.sourcePeak={23.5,56.4,18.17};
        for (bool windowed : {false,true}) {
            if (windowed) s.surfaceMode=L"Windowed / LG HDR QHD";
            const auto list=rows();
            for (const auto& row:list) Assert::IsFalse(row.label==L"Frame (5s):");
            const auto& source=Find(list,L"Source (5s):");
            const auto& output=Find(list,L"Output (5s):");
            Assert::IsTrue(source.value==L"avg 14.50 ms (35%)   max 23.50 ms (56%)" && !source.wrap);
            Assert::IsTrue(output.value==L"avg 8.59 ms (52%)   max 18.69 ms (112%)" && !output.wrap);
            VerifyNative(s);
        }
        StatsData::FrameHistory saved{1,2,3,60,9,20};
        s.displayCounters.cutoff=3;
        s.UpdateFrameHistory(saved,1000,60);
        Assert::IsTrue(!saved.present && s.frameHistoryText.IsEmpty());
        s.displayCounters.fresh=false;
        Assert::IsTrue(Find(rows(),L"Output (5s):").value==L"---" && Find(rows(),L"Source (5s):").value==L"---");
        s.playbackPhase=OsdPlaybackSession::Phase::WarmingUp;
        Assert::IsTrue(Find(rows(),L"Output (5s):").value==L"warming..." && Find(rows(),L"Source (5s):").value==L"warming...");
        s.headroom={};
        for (const auto& r:rows()) Assert::IsFalse(r.label==L"Source (5s):" || r.label==L"Output (5s):");
        Assert::IsTrue(Find(rows(),L"Frame (5s):").value==L"warming...");
    }

    TEST_METHOD(FrameUsesSubmissionWhenAvailableAndFallsBackToLegacyCompletion)
    {
        auto s=Example(true);
        Graphics g;
        const auto rows=[&] { return StatsOverlayLayout::Arrange(g.dc,StatsOverlayWindow::BuildStatsRows(s)); };
        const auto height=StatsOverlayLayout::Height(rows());
        s.displayCounters.fresh=true;
        Assert::IsTrue(Find(rows(),L"Frame (5s):").value==L"---");
        s.headroom.frameSamples=120;
        s.headroom.average={4,9.59,37.708};
        s.headroom.peak={43.71,104.8,-2};
        Assert::IsTrue(Find(rows(),L"Frame (5s):").value==L"avg 4.00 ms (10%)   max 43.71 ms (105%)");
        s.headroom.hasSubmission=true;
        s.headroom.submitAverage=s.headroom.average;
        s.headroom.submitPeak=s.headroom.peak;
        s.headroom.average={42.0,100.7,-0.29};
        s.headroom.peak={61.0,146.3,-19.29};
        s.headroom.hasWorstRemaining=true;
        s.headroom.worstRemainingMs=-19.30;
        s.displayCounters.fresh=false;
        Assert::IsTrue(Find(rows(),L"Frame (5s):").value==L"---");
        s.displayCounters.fresh=true;
        s.playbackPhase=OsdPlaybackSession::Phase::WarmingUp;
        Assert::IsTrue(Find(rows(),L"Frame (5s):").value==L"warming...");
        s.playbackPhase=OsdPlaybackSession::Phase::Counting;
        for (bool windowed : {false,true}) {
            if (windowed) s.surfaceMode=L"Windowed / LG HDR QHD";
            const auto layout=rows();
            const auto& total=Find(layout,L"Frame (5s):");
            Assert::IsTrue(total.value==L"avg 4.00 ms (10%)   max 43.71 ms (105%)" && !total.wrap);
            Assert::AreEqual(height,StatsOverlayLayout::Height(layout));
            VerifyNative(s);
        }
        s.headroom.submitPeak={12345.67,123456.7,-12345.67};
        Assert::AreEqual(height,StatsOverlayLayout::Height(rows()));
        s.isAlphaRenderer=false;
        for (const auto& r : rows())
            Assert::IsFalse(r.label==L"Submit (5s):" || r.label==L"Frame (5s):" || r.label==L"Headroom (5s):");
    }

    TEST_METHOD(DisplayDelayRejectsEveryStaleOutputAndKeepsConsumerAgeLimits)
    {
        PassiveDisplayStatistics::DisplayDelay delay{};
        Assert::IsFalse(delay.Recent(100,3000));
        delay.generation=1; delay.epoch=2; delay.revision=3; delay.viewport=4; delay.chain=5;
        delay.screen=10000;
        Assert::IsTrue(delay.MatchesOutput(1,2,3,4,5));
        for (int n=1; n<=5; ++n)
            Assert::IsFalse(delay.MatchesOutput(1+(n==1),2+(n==2),3+(n==3),4+(n==4),5+(n==5)));
        Assert::IsFalse(delay.Recent(9999,3000));
        for (int age : {500,750,1000,3000}) {
            Assert::IsTrue(delay.Recent(10000+age,age));
            Assert::IsFalse(delay.Recent(10001+age,age));
        }
        Assert::IsFalse(delay.Recent(10800,750));
        Assert::IsTrue(delay.Recent(10800,3000));
    }

    TEST_METHOD(DisplayDisruptionsInvalidatePendingCorrectionsEvenWithFreshCounts)
    {
        DisplayCountersV1 old{};
        old.fresh=true;
        auto next=old;
        ++next.displayed; ++next.intervals;
        Assert::IsTrue(DisplayEventsUnchanged(old,next));
        for (auto member : {&DisplayCountersV1::held, &DisplayCountersV1::repeated,
                &DisplayCountersV1::discarded, &DisplayCountersV1::gaps}) {
            auto changed=next;
            ++(changed.*member);
            Assert::IsFalse(DisplayEventsUnchanged(old,changed));
        }
    }

    TEST_METHOD(FlipChangeCoversBothDirectionsAndSurvivesAMissingClockPair)
    {
        for (unsigned from : {1u,3u,4u,5u,6u,8u}) for(unsigned to : {1u,3u,4u,5u,6u,8u}) {
            Meter m;
            for(int n=0;n<3;++n) {
                const int at=1000+100*n;
                auto f=Frame(at);
                auto e=Present(at,at+40);
                e.mode=n ? to : from;
                if(n!=1) f.clock={1,50000,100000,at-10,at-10};
                f.capture=45000; f.source=20+n;
                m.SubmitIntent(f);
                m.ObserveEvent(e);
                m.Drain(6000);
                const bool flip=from!=to && from!=5 && from!=6 && to!=5 && to!=6;
                Assert::IsTrue(m.LatestDelay().flipChange==(n==2 && flip ? 1140 : 0));
            }
        }
    }

    TEST_METHOD(FlipChangeNeedsAnObservedSwitchOnTheSameOutput)
    {
        for (int kind=0;kind<12;++kind) {
            Meter m;
            for (int k=0;k<3;++k) {
                const int at=1000+100*k;
                auto f=Frame(at);
                auto e=Present(at,at+40);
                f.clock={1,50000,100000,at-10,at-10};
                f.capture=45000; f.source=20+k;
                e.mode=k || kind==1 ? 3 : 4;
                if (k) {
                    if (kind==2) ++f.outputEpoch;
                    if (kind==3) ++f.viewport;
                    if (kind==4) ++f.revision;
                    if (kind==5) { ++f.generation; ++f.clock.generation; }
                    if (kind==6) { ++f.swapchain; ++e.address; }
                    if (kind==7) f.perRefresh=false;
                    if (kind==8) f.hz=24.0;
                    if (kind==9 && k==1) m.RequestReset(at);
                    if (kind==10) f.hz += k==1 ? 0.0001 : -0.0001;
                    if (kind==11) f.hz=60.0;
                }
                m.SubmitIntent(f);
                m.ObserveEvent(e);
                m.Drain(6000);
                Assert::IsTrue(m.LatestDelay().flipChange == ((kind==0 || kind==10) && k ? 1140 : 0));
            }
        }
    }

    TEST_METHOD(CallbackProofBelongsToTheDisplayedSourceEvenWithBatchedEvents)
    {
        for (int kind=0;kind<7;++kind) {
            Meter meter;
            for (int n=0;n<4;++n) {
                const int64_t t=1000000+n*41708;
                auto i=Frame(t);
                i.hz=24000.0/1001; i.source=n+1; i.settledReserve=4;
                i.clock={1,t-20,1000000,t-20,t-20};
                i.capture=t-214984;
                i.callback=t-209501; i.dequeue=t-41001;
                if (n==2) {
                    switch (kind) {
                    case 1: i.callback=0; break;
                    case 2: i.dequeue=t+10; break;
                    case 3: i.dequeue=i.callback-10; break;
                    case 4: i.settledReserve=0; break;
                    case 5: i.repeat=true; break;
                    case 6: i.perRefresh=false; break;
                    }
                }
                if (n==3) i.callback-=41708; // already submitted, not yet displayed
                Assert::IsTrue(meter.SubmitIntent(i));
                if (n<3) {
                    auto e=Present(t,t+120294);
                    e.mode=3;
                    meter.ObserveEvent(e);
                }
            }
            meter.Drain(1000000);
            const auto d=meter.LatestDelay();
            Assert::IsTrue(d.source==3);
            Assert::AreEqual(335.278,d.totalMs,0.001);
            Assert::AreEqual(kind ? 0.0 : 329.795,d.callbackToScreenMs,0.001);
            Assert::AreEqual(kind ? 0.0 : 168.5,d.callbackToDequeueMs,0.001);
        }
    }

    TEST_METHOD(SameOutputHoldCarriesOnlyTheVerifiedPreHoldDelayThroughObserverBatch)
    {
        // Wakanda Forever. Sources 220 and 221 straddled an 83.5 ms
        // screen interval, while callbacks and submissions advanced by one.
        for (int kind=0;kind<=17;++kind) {
            Meter meter;
            meter.RequestReset(1);
            for (int n=0;n<42;++n) {
                const int64_t t=1000000+41708*n;
                auto i=Frame(t);
                i.hz=24000.0/1001;
                i.source=205+n;
                i.settledReserve=3;
                i.screenSourceId=1;
                i.requireSource=true;
                i.clock={1,t-20,1000000,t-20,t-20};
                i.capture=t-144687;
                i.callback=t-138806;
                i.dequeue=t-13545;
                const bool held=n>=16;
                auto e=Present(t,t+85789+(held ? 41708 : 0)+(n==16 ? 84 : 0));
                e.mode=3;
                e.screenSourceId=1;
                if (n==16) {
                    switch (kind) {
                    case 1: ++i.source; break;
                    case 2: ++i.revision; break;
                    case 3: ++i.viewport; break;
                    case 4: ++i.outputEpoch; break;
                    case 5: e.screenSourceId=0; break;
                    case 6: i.repeat=true; break;
                    case 7: i.capture+=41708; break;
                    case 8: i.callback=0; break;
                    case 9: i.dequeue-=10000; break;
                    case 10: i.settledReserve=0; break;
                    case 11: e.mode=4; break;
                    case 12: e.disposition=2; break;
                    }
                }
                if (kind==13) e.screen+=41708; // already late before hold
                if (kind==14 && n==14) i.perRefresh=false;
                if (kind==15 && n==20) ++i.source;
                if (kind==16 && n==20) i.repeat=true;
                if (kind==17 && n>=20) e.screen-=41708;
                Assert::IsTrue(meter.SubmitIntent(i));
                meter.ObserveEvent(e);
            }
            meter.Drain(1000000);
            const auto d=meter.LatestDelay();
            Assert::IsTrue(d.source==246);
            Assert::AreEqual(kind ? 0.0 : 230.476,d.preHoldMs,0.001);
            Assert::IsTrue((d.heldAt>0)==(kind==0));
            if (!kind) {
                Assert::IsTrue(meter.Snapshot().held==1);
                Assert::AreEqual(272.184,d.totalMs,0.001);
            }
        }
    }

    TEST_METHOD(FilmReprimeUsesMatchedDequeueAcrossTheWarmupDraw)
    {
        // Times in us. Include the SDR -> film trace before early HDR
        // activation and its ordinary direct-start control.
        for (int kind=0; kind<=10; ++kind) {
            Meter meter;
            for (int n=0; n<48; ++n) {
                const double hz=kind==6 ? 25.0 : kind==1 ? 24.0 : 24000.0/1001;
                const int64_t t=1000000+static_cast<int64_t>(n*1000000.0/hz);
                auto i=Frame(t);
                i.hz=hz; i.source=n+1; i.settledReserve=3;
                i.clock={1,t-20,1000000,t-20,t-20};
                i.capture=t-143608; i.callback=t-137878; i.dequeue=t-12334;
                auto e=Present(t,t+136703);
                e.mode=3;
                switch (kind) {
                case 2: i.capture=t-138605; i.callback=t-132904; i.dequeue=t-7000;
                        e.screen=t+96263; break; // direct start
                case 3: i.callback=0; break;
                case 4: i.dequeue=t+1; break;
                case 5: i.callback-=41708; break;
                case 6: i.capture=t-137600; i.callback=t-132000; i.dequeue=t-12000;
                        e.screen=t+131100; break; // same phase at 25 Hz
                case 7: i.capture=t-163608; i.dequeue=t-32334;
                        i.callback=t-157878; e.screen=t+116703; break; // long draw
                case 8: i.capture=t-139000; i.callback=t-133270; i.dequeue=t-7726;
                        e.screen=t+130163; break; // ordinary phase
                case 9: e.screen=t+142510; break; // old unclassified gap
                case 10: if (n==47) i.callback=0; break;
                }
                Assert::IsTrue(meter.SubmitIntent(i));
                meter.ObserveEvent(e);
                meter.Drain(1000000);
            }
            const auto d=meter.LatestDelay();
            Assert::IsTrue(d.needsReprime == (kind==0 || kind==1 || kind==9));
            Assert::IsTrue(d.stableSince && (d.screen-d.stableSince>=1000000)==(kind!=10));
        }
    }

    TEST_METHOD(OutputChangeShortLeadRequiresPairedFullFifoAndDirectProgress)
    {
        for (int fault=0;fault<=7;++fault) {
            Meter meter;
            for (int n=0;n<220;++n) {
                const int64_t screen=1000000+n*16683;
                auto i=Frame(screen-22637);
                i.hz=59.941; i.source=69791+n; i.settledReserve=6;
                i.clock={1,i.start-20,1000000,i.start-20,i.start-20};
                i.capture=screen-129007; i.callback=screen-125007; i.dequeue=i.callback+100350;
                auto e=Present(i.start,screen); e.mode=3;
                switch(fault) {
                case 1: i.callback=0; break;
                case 2: i.dequeue-=16683; break;
                case 3: i.capture-=16683; break;
                case 4: i.settledReserve=0; break;
                case 5: e.mode=4; break;
                case 6: if(n==217) ++i.revision; break;
                case 7: i.repeat=true; break;
                }
                meter.SubmitIntent(i); meter.ObserveEvent(e); meter.Drain(1000000);
            }
            const auto f=meter.LatestDelay();
            Assert::IsTrue((f.earlyReserve==6 && f.earlySince>0 &&
                f.screen-f.earlySince>=3000000)==(fault==0));
        }
    }

    TEST_METHOD(FilmWarmupKeepsFullReserveWhenDrawShortensPresentationLead)
    {
        for (int kind=0;kind<=9;++kind) {
            Meter meter;
            for (int n=0;n<60;++n) {
                // 231.6 ms to screen, including 125.5 ms in the capture FIFO.
                // Only the draw cost varies as the renderer warms up.
                const int64_t screen=1000000+n*41708;
                const int64_t lead=kind==3 ? 74000 : kind>=8 ? 81000 :
                    n%3==0 ? 81933 : n%3==1 ? 87494 : 95000;
                auto i=Frame(screen-lead);
                i.hz=24000.0/1001; i.source=n+1; i.settledReserve=3;
                i.clock={1,i.start-20,1000000,i.start-20,i.start-20};
                i.capture=screen-231627; i.callback=screen-225927; i.dequeue=screen-100427;
                auto e=Present(i.start,screen);
                e.mode=3;
                switch(kind) {
                case 1: i.callback=0; break;
                case 2: i.dequeue-=41708; break;
                case 3: i.capture+=20000; i.callback+=20000; i.dequeue+=20000; break;
                case 4: i.settledReserve=0; break;
                case 5: e.mode=4; break;
                case 6: if (n==52) ++i.revision; break;
                case 7: // 228.9 ms, the live fallback that added a refresh.
                case 8: { // A full reserve despite a shorter delivery phase.
                    const int64_t shift=kind==7 ? 2724 : 10000;
                    i.capture+=shift; i.callback+=shift; i.dequeue+=shift;
                    break;
                }
                case 9: i.capture-=20000; break; // inconsistent capture clock
                }
                Assert::IsTrue(meter.SubmitIntent(i));
                meter.ObserveEvent(e);
                meter.Drain(1000000);
                const auto d=meter.LatestDelay();
                if (n==58 && kind==3) Assert::IsTrue(d.needsReprime);
            }
            const auto d=meter.LatestDelay();
            const bool keep=d.stableSince && d.screen-d.stableSince>=1000000 && !d.needsReprime;
            Assert::IsTrue(keep==(kind==0 || kind==7 || kind==8));
        }
    }

    TEST_METHOD(MovieRefreshSeparatesOrdinaryPhaseFromExtraOrMissingFlip)
    {
        for (int lead : {2070, 2770, 3140, 3300, 3500, 3910}) {
            Meter meter;
            for (int n=0; n<36; ++n) {
                const int64_t t=100000+n*1001;
                auto i=Frame(t);
                i.hz=24000.0/1001; i.source=n+1; i.settledReserve=4;
                i.clock={1,t-20,24000,t-20,t-20};
                i.capture=t-4200;
                auto e=Present(t,t+lead);
                e.mode=3;
                meter.SubmitIntent(i);
                meter.ObserveEvent(e);
                meter.Drain(24000);
            }
            const auto d=meter.LatestDelay();
            Assert::IsTrue(d.stableSince && d.screen-d.stableSince>=24000);
            Assert::IsTrue(d.needsReprime == (lead==2070 || lead>=3500));
        }
    }

    TEST_METHOD(FilmExcessPreservesPairedTimesAcrossTheLegacyAgeBoundary)
    {
        for (const bool shortQueue : {false,true}) {
            Meter meter;
            for (int n=0;n<100;++n) {
                const int64_t t=1000000+n*41708;
                auto i=Frame(t);
                i.hz=24000.0/1001; i.source=n+1; i.settledReserve=4;
                i.clock={1,t-20,1000000,t-20,t-20};
                // 4.27 periods after the four-frame reserve. Previously
                // the direct scanout was classified late but lost both times.
                i.capture=t-173500; i.callback=t-169500;
                i.dequeue=i.callback+(shortQueue ? 155000 : 167320);
                auto e=Present(t,t+175500); e.mode=3;
                Assert::IsTrue(meter.SubmitIntent(i));
                meter.ObserveEvent(e); meter.Drain(1000000);
            }
            const auto d=meter.LatestDelay();
            Assert::IsTrue(d.needsReprime && d.reserve==4);
            Assert::AreEqual(shortQueue ? 0. : 345.,d.callbackToScreenMs,0.001);
            Assert::AreEqual(shortQueue ? 0. : 167.320,d.callbackToDequeueMs,0.001);
            Assert::IsTrue(shortQueue ? !d.offTargetSince :
                d.offTargetSince && d.screen-d.offTargetSince>=3000000);
        }
    }

    TEST_METHOD(MenuRefillKeepsFullStockAcrossVariableDrawTime)
    {
        for(int extra : {0,1,2,3}) {
            Meter meter;
            for (int n=0;n<90;++n) {
                const int64_t callback=100000+n*1000;
                const int64_t screen=callback+(extra==3 ? 8130 : extra==2 ? 7328 : 6200+extra*1000);
                const int64_t t=callback+(extra==3 ? 4705 : (extra==2 ? 4335 : 4000)+(n%2 ? 250 : 375));
                auto i=Frame(t);
                i.hz=60; i.source=n+1; i.settledReserve=4;
                i.clock={1,t-20,60000,t-20,t-20};
                i.capture=callback-232; i.callback=callback; i.dequeue=callback+(extra==3 ? 4500 : extra==2 ? 4335 : 4000);
                auto e=Present(t,screen); e.mode=3;
                Assert::IsTrue(meter.SubmitIntent(i));
                meter.ObserveEvent(e); meter.Drain(60000);
            }
            const auto d=meter.LatestDelay();
            Assert::IsTrue(d.stableSince && d.screen-d.stableSince>=60000);
            Assert::IsFalse(d.needsReprime);
            Assert::IsTrue(bool(d.offTargetSince && d.screen-d.offTargetSince>=60000)==bool(extra));
        }
    }

    TEST_METHOD(StableFullscreenReserveRequiresUninterruptedMatchedSources)
    {
        for (int change=0; change<=8; ++change) {
            Meter meter;
            for (int n=0; n<=70; ++n) {
                const int64_t t = 100000 + n*1000;
                auto i = Frame(t);
                i.hz=60; i.source=n+1; i.settledReserve=4;
                i.clock={1,t-20,60000,t-20,t-20};
                i.capture=t-5000;
                auto e=Present(t,t+2800);
                e.mode=3;
                if (n==70) {
                    switch (change) {
                    case 1: i.settledReserve=0; break;
                    case 2: i.repeat=true; break;
                    case 3: e.mode=4; break;
                    case 4: e.screen+=1000; break;
                    case 5: ++i.source; break;
                    case 6: i.capture-=1000; break;
                    case 7: ++i.viewport; break;
                    case 8: ++i.revision; break;
                    }
                }
                meter.SubmitIntent(i);
                meter.ObserveEvent(e);
                meter.Drain(60000);
            }
            const auto d=meter.LatestDelay();
            Assert::IsTrue((d.stableSince && d.screen-d.stableSince>=60000) == (change==0));
        }
    }

    TEST_METHOD(PreviewRestoreDiscardsOldIntentsAndLateEventsOnTheSameChain)
    {
        Meter m;
        auto old = Frame(1000);
        old.clock = {1,50000,100000,900,900};
        old.source = 12;
        old.capture = 45000;
        m.SubmitIntent(old);
        m.Drain(10000);
        m.RequestReset(1100); // hidden with an outstanding flip
        m.Drain(10000);
        m.RequestReset(13000); // restored
        m.ObserveEvent(Present(1000,13030));
        auto current = Frame(13100);
        current.generation = 2;
        current.clock = {2,80000,100000,13000,13000};
        current.source = 13;
        current.capture = 75000;
        m.SubmitIntent(current);
        m.ObserveEvent(Present(13100,13300));
        m.Drain(10000);
        Assert::AreEqual(uint64_t{13},m.LatestDelay().source);
        Assert::AreEqual(uint64_t{1},m.Snapshot().displayed);
        Assert::AreEqual(uint64_t{0},m.Snapshot().held);
        Assert::AreEqual(uint64_t{0},m.Snapshot().gaps);
        Assert::AreEqual(80.0,m.LatestDelay().totalMs,0.0001);
    }

    TEST_METHOD(DisplayDelayUsesSelectedCaptureAndActualScanoutAcrossClockDomains)
    {
        Meter m;
        auto f = Frame(1000);
        f.clock = {1,50000,100000,900,900};
        f.source = 27;
        f.capture = 45000;
        m.SubmitIntent(f);
        m.ObserveEvent(Present(1000,1200));
        m.Drain(10000);
        const auto d=m.LatestDelay();
        Assert::AreEqual(uint64_t(27),d.source);
        Assert::AreEqual(80.0,d.totalMs,0.0001);
        Assert::AreEqual(19.5,d.leadMs,0.0001);
        m.RequestReset(1201);
        m.Drain(10000);
        Assert::IsTrue(m.LatestDelay().screen==0);
        f.end = 1300;
        const auto blocked=PassiveDisplayStatistics::MeasureDelay(f,1200,10000,5);
        Assert::AreEqual(80.0,blocked.totalMs,0.0001);
        Assert::AreEqual(0.0,blocked.leadMs,0.0001);
        f.clock.generation=2;
        Assert::IsTrue(!PassiveDisplayStatistics::MeasureDelay(f,1200,10000,5).screen);
        f.clock.generation=1;
        f.clock.after=925;
        Assert::IsTrue(!PassiveDisplayStatistics::MeasureDelay(f,1200,10000,5).screen);
        f.clock.after=900;
        f.capture=-1;
        Assert::IsTrue(!PassiveDisplayStatistics::MeasureDelay(f,1200,10000,5).screen);
    }

    TEST_METHOD(PlannedRowsClassifyDisplayedIntentAndNeverConsumeWindowsHolds) {
        auto stats = Example(true);
        stats.hasPlaybackCounters = true;
        stats.sceneDetectMode = L"Correction";
        stats.queueDroppedFrames = 4;
        stats.sceneDetectCorrectionDrops = 1;
        stats.sceneDetectCorrectionRepeats = 4;
        stats.repeatPresents = 4;
        Meter meter;
        // Three planned repeats actually shown, one rejected and eight
        // held refreshes. A discarded copy cannot convert a hold to a plan.
        for (int i=1;i<=5;++i) {
            auto f=Frame(100*i);
            f.repeat=f.plannedRepeat=i>1;
            meter.SubmitIntent(f);
            meter.ObserveEvent(Present(100*i,i==5 ? 0 : (100*i+40+(i>1 ? 800 : 0))));
        }
        meter.Drain(6000);
        stats.displayCounters=meter.Snapshot();
        auto rows=StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"1 dropped, 3 repeated",Find(rows,L"Planned:").value.c_str());
        Assert::AreEqual(L"4 dropped, 8 repeated",Find(rows,L"Unplanned:").value.c_str());
        const auto t=stats.OutputFrames();
        Assert::IsTrue(t.dropped==5 && t.repeated==11);
        VerifyNative(stats);
        auto other=Frame(1500);other.repeat=true;
        meter.SubmitIntent(other);meter.ObserveEvent(Present(1500,1340+200));meter.Drain(6000);
        auto snapshot=meter.Snapshot();
        Assert::AreEqual(uint64_t(4),snapshot.repeated);
        Assert::AreEqual(uint64_t(3),snapshot.plannedRepeats);
        meter.RequestReset(2000);meter.Drain(6000);
        auto baseline=stats;
        stats.Subtract(baseline);
        stats.displayCounters=meter.Snapshot();
        rows=StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"0 dropped, 0 repeated",Find(rows,L"Planned:").value.c_str());
        Assert::AreEqual(L"0 dropped, 0 repeated",Find(rows,L"Unplanned:").value.c_str());
        stats.sceneDetectMode=L"Off";
        rows=StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"0 dropped, 0 repeated",Find(rows,L"Output frames:").value.c_str());
        Assert::IsTrue(std::none_of(rows.begin(),rows.end(),[](const auto& row) {
            return row.label==L"Planned:" || row.label==L"Unplanned:" || row.label==L"- Action D/R:";
        }));
    }
    TEST_METHOD(PlannedRowsKeepObserverAndRendererOnlyFallbacksSeparate) {
        auto s=Example(true);
        s.hasPlaybackCounters=true;
        s.sceneDetectMode=L"Correction";
        s.queueDroppedFrames=1;
        s.sceneDetectCorrectionDrops=2;
        s.repeatPresents=3;
        s.sceneDetectCorrectionRepeats=5;
        s.displayCounters.dxgiHeld=2;
        auto b=s.OutputByCause();
        Assert::IsTrue(b.plannedDrops==1 && !b.unplannedDrops && b.plannedRepeats==3 && b.unplannedRepeats==2);
        s.displayCounters.displayed=100;
        s.displayCounters.held=1;
        s.displayCounters.repeated=2;
        s.displayCounters.hasPlannedRepeats=true;
        b=s.OutputByCause();
        Assert::IsTrue(!b.plannedRepeats && b.unplannedRepeats==3);
        s.hasPlaybackCounters=false;
        auto rows=StatsOverlayWindow::BuildStatsRows(s);
        Assert::AreEqual(L"0 dropped, repeats N/A",Find(rows,L"Unplanned:").value.c_str());
    }
    TEST_METHOD(ObservedOutputMatchesHoldsDiscardsAndExplicitRepeatsOnce)
    {
        Meter m;
        auto frame = Frame(100);
        Assert::IsTrue(m.SubmitIntent(frame));
        m.ObserveEvent(Present(100, 140));
        Assert::IsTrue(m.SubmitIntent(Frame(200)));
        Assert::IsTrue(m.SubmitIntent(Frame(300)));
        frame = Frame(400); frame.repeat = true;
        frame.dxgiPrevious = 305; frame.dxgiRefreshes = 3;
        Assert::IsTrue(m.SubmitIntent(frame));
        m.Drain(6000);
        m.ObserveEvent(Present(300, 340));  // Arrives before the discard.
        m.ObserveEvent(Present(200, 0));
        m.ObserveEvent(Present(400, 640));
        m.Drain(6000);
        auto d = m.Snapshot();
        Assert::AreEqual(uint64_t(3), d.displayed);
        Assert::AreEqual(uint64_t(1), d.discarded);
        Assert::AreEqual(uint64_t(3), d.held);
        Assert::AreEqual(uint64_t(2), d.dxgiHeld);
        Assert::AreEqual(uint64_t(1), d.repeated);
        Assert::AreEqual(uint64_t(0), d.gaps);
        auto stats = Example(true);
        stats.hasPlaybackCounters = true;
        stats.displayCounters = d;
        stats.queueDroppedFrames = 2;
        stats.repeatPresents = 1;
        auto rows = StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"3 dropped, 4 repeated", Find(rows,L"Output frames:").value.c_str());
        stats.displayCounters.fresh = true;
        rows = StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"3 dropped, 4 repeated", Find(rows,L"Output frames:").value.c_str());
        VerifyNative(stats);
        stats.displayCounters = {};
        stats.displayCounters.dxgiIntervals = 1;
        stats.displayCounters.dxgiHeld = 2;
        rows = StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"2 dropped, 3 repeated", Find(rows,L"Output frames:").value.c_str());
    }

    TEST_METHOD(OutputRowKeepsCoverageDiagnosticsOutOfThePicture)
    {
        auto stats = Example(true);
        stats.hasPlaybackCounters = true;
        stats.queueDroppedFrames = 1;
        stats.repeatPresents = 2;
        auto& d = stats.displayCounters;
        for (bool enhanced : {false, true})
        {
            stats.enhancedLogging = enhanced;
            d = {};
            for (auto coverage : {OutputTotals::Coverage::VP, OutputTotals::Coverage::Partial,
                                  OutputTotals::Coverage::Observed})
            {
                if (coverage != OutputTotals::Coverage::VP) {
                    d.displayed = 120;
                    d.intervals = 119;
                    d.repeated = 2;
                    d.fresh = true;
                    d.gaps = coverage == OutputTotals::Coverage::Partial ? 1 : 0;
                }
                Assert::IsTrue(stats.OutputFrames().coverage == coverage);
                const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
                Assert::AreEqual(L"1 dropped, 2 repeated", Find(rows, L"Output frames:").value.c_str());
            }
        }
    }

    TEST_METHOD(DisplayResetRejectsLateEventsForeignChainsAndMissingEvidence)
    {
        Meter m;
        m.SubmitIntent(Frame(100));
        m.Drain(6000);
        m.RequestReset(175);
        m.ObserveEvent(Present(100,240));
        m.SubmitIntent(Frame(200));
        m.SubmitIntent(Frame(300));
        m.SubmitIntent(Frame(400));
        m.ObserveEvent(Present(200,340));
        auto other = Present(300,440); ++other.address;
        m.ObserveEvent(other);
        m.ObserveEvent(Present(400,640));
        m.Drain(6000);
        Assert::AreEqual(uint64_t(0), m.Snapshot().gaps);
        m.SubmitIntent(Frame(2100));
        auto lost = Present(2100,2140);
        lost.flags = 1;
        m.ObserveEvent(lost);
        m.Drain(6000);
        auto d = m.Snapshot();
        Assert::AreEqual(uint64_t(2), d.displayed);
        Assert::AreEqual(uint64_t(2), d.gaps);
        Assert::AreEqual(uint64_t(0), d.held);
        m.RequestReset(13001);
        m.SubmitIntent(Frame(13100));
        m.SubmitIntent(Frame(13200));
        m.ObserveEvent(Present(13100,13140));
        m.ObserveEvent(Present(13200,13240));
        m.Drain(6000);
        d = m.Snapshot();
        Assert::IsTrue(d.firstPresent == 13102 && d.lastPresent == 13202 && d.intervals == 1 && !d.gaps);
    }

    TEST_METHOD(DelayedTraceBatchCannotExpireSuccessfulVideoSubmissions)
    {
        Meter m;
        // 180 successful presents at 60 Hz before the OS delivers any events.
        for (int i = 1; i <= 180; ++i) {
            Assert::IsTrue(m.SubmitIntent(Frame(100*i)));
            m.Drain(6000);
        }
        Assert::IsTrue(!m.Snapshot().gaps && !m.Snapshot().displayed);
        for (int i = 1; i <= 180; ++i)
            m.ObserveEvent(Present(100*i,100*i + 40 + (i > 100 ? 100 : 0)));
        m.Drain(6000);
        const auto d = m.Snapshot();
        Assert::IsTrue(d.displayed == 180 && d.intervals == 179 && d.held == 1 && !d.gaps);
    }

    TEST_METHOD(EpsonDirectViewportChangeCountsOnlyProvenDisplayIntervals)
    {
        for (int fault=0;fault<=8;++fault) {
            Meter meter;
            for (int n=0;n<2;++n) {
                const int64_t t=100000+n*1001;
                auto i=Frame(t);
                i.hz=24000.0/1001; i.source=556+n;
                i.viewport=n; i.revision=4+2*n;
                auto e=Present(t,t+2500);
                e.mode=3;
                if (n) switch(fault) {
                case 1: ++i.outputEpoch; break;
                case 2: ++i.generation; break;
                case 3: i.revision=4; break;
                case 4: ++i.source; break;
                case 5: e.mode=4; break;
                case 6: i.hz=24; break;
                case 7: e.screen+=500; break;
                case 8: e.screen+=1001; break;
                }
                meter.SubmitIntent(i);
                meter.ObserveEvent(e);
                meter.Drain(24000);
            }
            const auto d=meter.Snapshot();
            const bool known=fault==0 || fault==8;
            Assert::IsTrue(d.displayed==2 && d.intervals==uint64_t(known) &&
                d.gaps==uint64_t(!known) && d.held==uint64_t(fault==8));
            Assert::IsTrue(meter.Headroom().frameSamples==0);
        }
    }

    TEST_METHOD(ObserverOverloadModeAndRateChangesNeverGenerateRepeats)
    {
        Meter m;
        bool full = false;
        for (int i = 1; i <= 1024; ++i) full |= !m.SubmitIntent(Frame(i*100));
        Assert::IsTrue(full);
        m.Drain(6000);
        Assert::IsTrue(m.Snapshot().gaps > 0);
        m.SubmitIntent(Frame(102600));
        auto next = Frame(102700); next.outputEpoch++;
        m.SubmitIntent(next);
        auto different = Frame(102800); different.perRefresh = false;
        m.SubmitIntent(different);
        different = Frame(102900); different.perRefresh = false;
        m.SubmitIntent(different);
        m.ObserveEvent(Present(102600,102640));
        m.ObserveEvent(Present(102700,102840));
        m.ObserveEvent(Present(102800,103040));
        m.ObserveEvent(Present(102900,103340));
        m.Drain(6000);
        const auto d = m.Snapshot();
        Assert::IsTrue(d.gaps > 1 && d.displayed == 4 && !d.held && !d.repeated);
    }

    TEST_METHOD(PlaybackCountersResetTogetherWithoutResettingRawTelemetry)
    {
        auto raw = Example(true);
        raw.hasPlaybackCounters = raw.flipActive = raw.statsAvailable = true;
        raw.enhancedLogging = true;
        raw.rendererCapturedFrames = 170181;
        raw.queueDroppedFrames = 34;
        raw.overflowDrops = 18;
        raw.recoveryDrops = 16;
        raw.capturedDroppedFrames = 7;
        raw.longSubmissions = 4;
        raw.twoRefresh = 3;
        raw.repeatPresents = 2;
        raw.sceneDetectCorrectionRepeats = 6;
        auto shown = raw;
        OsdCounters baseline = raw;
        shown.Subtract(baseline);
        const auto rows = StatsOverlayWindow::BuildStatsRows(shown);
        Assert::AreEqual(L"0 captured, 0 missed", Find(rows, L"Input frames:").value.c_str());
        Assert::AreEqual(L"0 dropped, 0 repeated", Find(rows, L"Output frames:").value.c_str());
        Assert::AreEqual(L"0 overflow, 0 recovery", Find(rows, L"Drop detail:").value.c_str());
        Assert::AreEqual(L"0", Find(rows, L"Submit gaps:").value.c_str());
        Assert::AreEqual(uint64_t(0), shown.sceneDetectCorrectionRepeats);
        Assert::AreEqual(uint64_t(34), raw.queueDroppedFrames);
        VerifyNative(shown);
        shown = raw;
        shown.queueDroppedFrames += 3;
        shown.repeatPresents += 7;
        shown.flipActive = false;
        shown.capturedDroppedFrames = 1;
        shown.Subtract(baseline);
        const auto windowed = StatsOverlayWindow::BuildStatsRows(shown);
        Assert::AreEqual(L"3 dropped, 7 repeated", Find(windowed, L"Output frames:").value.c_str());
        Assert::AreEqual(uint64_t(3), shown.queueDroppedFrames);
        Assert::AreEqual(uint64_t(1), shown.capturedDroppedFrames);
        shown = raw;
        shown.capturedDroppedFrames = 9;
        shown.Subtract(baseline);
        Assert::AreEqual(uint64_t(9), shown.capturedDroppedFrames);
    }
    TEST_METHOD(EnhancedLoggingOnlyAddsRendererDiagnosticsWithoutChangingFrameTotals)
    {
        auto stats = Example(true);
        stats.hasPlaybackCounters = stats.flipActive = true;
        stats.rendererCapturedFrames = 194274;
        stats.capturedDroppedFrames = 3;
        stats.queueDroppedFrames = 9;
        stats.overflowDrops = 2;
        stats.recoveryDrops = 5;
        stats.repeatPresents = 4;
        stats.longSubmissions = 7;
        for (bool enhanced : {false, true, false})
        {
            stats.enhancedLogging = enhanced;
            const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
            Assert::AreEqual(L"194274 captured, 3 missed", Find(rows, L"Input frames:").value.c_str());
            Assert::AreEqual(L"9 dropped, 4 repeated", Find(rows, L"Output frames:").value.c_str());
            if (enhanced)
            {
                Assert::AreEqual(L"2 overflow, 5 recovery", Find(rows, L"Drop detail:").value.c_str());
                Assert::AreEqual(L"7", Find(rows, L"Submit gaps:").value.c_str());
            }
            else
                Assert::IsTrue(std::none_of(rows.begin(), rows.end(), [](const auto& row) {
                    return row.label == L"Submit gaps:" || row.label == L"Drop detail:";
                }));
            VerifyNative(stats);
        }
        stats.enhancedLogging = true;
        stats.hasPlaybackCounters = false;
        const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"9 dropped, repeats N/A", Find(rows, L"Output frames:").value.c_str());
        Assert::IsTrue(std::none_of(rows.begin(), rows.end(), [](const auto& row) {
            return row.label == L"Submit gaps:" || row.label == L"Drop detail:";
        }));
    }
    TEST_METHOD(ElapsedAndAvailabilityRemainExplicitAfterReset)
    {
        auto stats = Example(true);
        stats.playbackSeconds = 3661;
        stats.hasPlaybackCounters = true;
        stats.twoRefresh = 2;
        auto rows = StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"01:01:01", Find(rows, L"Stats elapsed:").value.c_str());
        Assert::AreEqual(L"0 dropped, 0 repeated", Find(rows, L"Output frames:").value.c_str());
        stats.queueDroppedFrames = 2;
        stats.repeatPresents = 5;
        stats.sceneDetectCorrectionRepeats = 1;
        for (bool flip : {false, true})
        {
            stats.flipActive = flip;
            for (bool available : {false, true})
            {
                stats.statsAvailable = available;
                rows = StatsOverlayWindow::BuildStatsRows(stats);
                Assert::IsTrue(std::none_of(rows.begin(), rows.end(), [](const auto& row) {
                    return row.label == L"2-refresh gaps:";
                }));
                Assert::AreEqual(L"2 dropped, 4 repeated", Find(rows, L"Unplanned:").value.c_str());
                Assert::AreEqual(L"0 dropped, 1 repeated", Find(rows, L"Planned:").value.c_str());
                VerifyNative(stats);
            }
        }
    }
    TEST_METHOD(DelayUsesPlainMillisecondsForEstimatedDxgiAndScheduledTiming)
    {
        const auto verify = [](const StatsData& stats) {
            const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
            if (stats.isAlphaRenderer) {
                Assert::AreEqual(L"75 ms   Renderer 69 ms   Present 6 ms", Find(rows,L"Delay:").value.c_str());
                VerifyNative(stats);
                return;
            }
            Assert::AreEqual(L"75 ms", Find(rows, L"Delay:").value.c_str());
            Assert::AreEqual(L"69 ms", Find(rows, L"- Renderer:").value.c_str());
            Assert::AreEqual(L"6 ms", Find(rows, L"- Present:").value.c_str());
            VerifyNative(stats);
        };
        auto stats = Example(true);
        stats.presentationTargetTimingKnown = true;
        stats.captureToPresentationTargetMs = 75;
        stats.presentationTargetLeadMs = 6;
        verify(stats);
        stats.presentationTargetTimingEstimated = true;
        verify(stats);

        auto scheduled = Example(false);
        scheduled.scheduledLatencyKnown = scheduled.vpInternalLatencyKnown = true;
        scheduled.scheduledLatencyMs = 75;
        scheduled.dsScheduleLeadMs = 6;
        scheduled.vpInternalLatencyMs = 69;
        verify(scheduled);
    }
    TEST_METHOD(CaptureUnderDeliveryIsVisibleSeparatelyFromRendererDrops)
    {
        auto stats = Example(true);
        stats.captureDeliverySupported = true;
        stats.captureDelivery.expectedFps = 50.0;
        stats.captureDelivery.deliveredFps = 46.1;
        stats.captureDelivery.windowSeconds = 5.0;
        stats.captureDelivery.recentMissedFrames = 19;
        stats.captureDelivery.losslessRgb24Capture = true;
        stats.rendererCapturedFrames = 991;
        stats.capturedDroppedFrames = 238;
        stats.queueDroppedFrames = 0;
        auto rows = StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"46.10 / 50.00 expected (5s)", Find(rows,L"Capture fps:").value.c_str());
        Assert::AreEqual(L"991 captured, 238 missed", Find(rows,L"Input frames:").value.c_str());
        Assert::AreEqual(L"0 dropped, repeats N/A", Find(rows,L"Output frames:").value.c_str());
        Assert::AreEqual(L"RGB24 -> BGRA (lossless)", Find(rows,L"Capture packing:").value.c_str());
        VerifyNative(stats);
        stats.captureDelivery = {};
        rows = StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"unavailable", Find(rows,L"Capture fps:").value.c_str());
        stats.captureDelivery.expectedFps = 59.94;
        rows = StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"starting / 59.94 expected", Find(rows,L"Capture fps:").value.c_str());
        // Unsupported backends retain the existing counters and layout.
        stats.captureDeliverySupported = false;
        rows = StatsOverlayWindow::BuildStatsRows(stats);
        Assert::AreEqual(L"991 captured, 238 missed", Find(rows,L"Input frames:").value.c_str());
    }
    TEST_METHOD(DeckLinkCaptureStatsRenderInBothOsdPathsWithoutMagewellPackingLabel)
    {
        for (bool alpha : {false, true})
        {
            auto stats = Example(alpha);
            stats.captureDeliverySupported = true;
            stats.captureDelivery.expectedFps = 59.94;
            stats.captureDelivery.deliveredFps = 59.94;
            stats.captureDelivery.windowSeconds = 5.0;
            stats.capturedDroppedFrames = 23;
            stats.queueDroppedFrames = 2;
            const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
            Assert::AreEqual(L"59.94 / 59.94 expected (5s)", Find(rows, L"Capture fps:").value.c_str());
            Assert::AreEqual(L"0 captured, 23 missed", Find(rows, L"Input frames:").value.c_str());
            Assert::AreEqual(L"2 dropped, repeats N/A", Find(rows, L"Output frames:").value.c_str());
            Assert::IsTrue(std::none_of(rows.begin(), rows.end(), [](const auto& row) {
                return row.label == L"Capture packing:" || row.label == L"Dropped:";
            }));
            VerifyNative(stats);
        }
    }
    TEST_METHOD(PresentRowFollowsMeasuredWindowsModeWithoutAddingLines)
    {
        auto s=Example(true);
        Graphics g;
        const auto rows=[&]{ return StatsOverlayLayout::Arrange(g.dc,StatsOverlayWindow::BuildStatsRows(s)); };
        const int height=StatsOverlayLayout::Height(rows());
        const int available=StatsOverlayLayout::Width-StatsOverlayLayout::Padding-StatsOverlayLayout::ValueX(g.dc);
        Assert::IsTrue(Find(rows(),L"Presentation:").value==L"Flip (swapchain)    Queue 0/0");
        s.displayCounters.fresh=true; s.displayCounters.cutoff=11;
        ObservedVideoDelayV1 sample{};
        sample.counts=s.displayCounters;
        struct Case { unsigned mode; const wchar_t* name; };
        const Case modes[]={{3,L"Independent Flip"},{4,L"Composed Flip"},{3,L"Independent Flip"},
            {8,L"HW Composed Independent Flip"},{1,L"Legacy Flip"},{2,L"Legacy Copy"},
            {5,L"Composed Copy (GPU)"},{6,L"Composed Copy (CPU)"},{0,L"Blt (swapchain)"},{77,L"Blt (swapchain)"}};
        for (const auto& item:modes) {
            if (item.mode==5) {
                s.surfaceMode=L"Windowed / LG HDR QHD";
                s.outputMode.Replace(L" -> Flip/",L" -> Blt/");
            }
            sample.mode=item.mode;
            s.SetObservedPresentMode(sample);
            const auto layout=rows();
            const auto& row=Find(layout,L"Presentation:");
            Assert::IsTrue(row.value==std::wstring(item.name)+L"    Queue 0/0" && !row.wrap);
            Assert::IsTrue(StatsOverlayLayout::FitText(g.dc,row.value,available)==row.value);
            Assert::AreEqual(height,StatsOverlayLayout::Height(layout));
            VerifyNative(s);
        }
        s.isAlphaRenderer=false;
        sample.mode=3; s.SetObservedPresentMode(sample);
        Assert::IsTrue(Find(rows(),L"Present:").value==L"Blt");
    }

    TEST_METHOD(PresentRowRejectsStaleOrResetObserverSamples)
    {
        for (int k=0;k<7;++k) {
            auto s=Example(true);
            s.displayCounters.fresh=true; s.displayCounters.cutoff=10;
            ObservedVideoDelayV1 sample{};
            sample.mode=3; sample.counts=s.displayCounters;
            s.SetObservedPresentMode(sample);
            Assert::IsTrue(s.observedPresentMode==3);
            if(k==0) s.displayCounters.fresh=false;
            if(k==1) sample.counts.fresh=false;
            if(k==2) ++s.displayCounters.cutoff;
            if(k==3) ++s.displayCounters.gaps;
            if(k==4) ++s.displayCounters.error;
            if(k==5) ++sample.counts.error;
            if(k==6) sample.counts.cutoff=s.displayCounters.cutoff=0;
            s.SetObservedPresentMode(sample);
            Assert::IsTrue(Find(StatsOverlayWindow::BuildStatsRows(s),L"Presentation:").value==L"Flip (swapchain)    Queue 0/0");
        }
    }

    TEST_METHOD(SignalRowOnlyShowsMeaningfulDriverStatus)
    {
        for (const auto* text : {L"",L"   ",L"  ---  ",L"not requested",L" Not Requested ",
                L"BT.2020 (FAILED; wire unverified)",L"BT.2020 target unavailable",L"BT.2020 (pending; wire unverified)"}) {
            auto s=Example(true);
            s.outputMode.Replace(L"SIGNAL: native", CString(L"SIGNAL: ")+text);
            const auto rows=StatsOverlayWindow::BuildStatsRows(s);
            const auto it=std::find_if(rows.begin(),rows.end(),[](const auto& row){return row.label==L"Signal:";});
            if (text[0]==L'B') Assert::IsTrue(it!=rows.end() && it->value==text && !it->wrap);
            else Assert::IsTrue(it==rows.end());
            Assert::IsTrue(Find(rows,L"Swapchain:").value==L"R10G10B10A2");
            VerifyNative(s);
        }
    }

    TEST_METHOD(MissingAndEmptyOutputDetailsDoNotAllocatePhantomRows)
    {
        for (const bool alpha : {false, true})
        {
            StatsData stats; stats.isAlphaRenderer = alpha;
            const auto baseline = StatsOverlayWindow::BuildStatsRows(stats); VerifyNative(stats);
            stats.outputMode = L"Target SDR Rec.709 | Req A/A/A/A -> Flip/F/sRGB/709"
                L" | GAMMA:  | DISPLAY:  | STATUS:  | SIGNAL:  | SWAPCHAIN:  | PRESENTER:  | CONTRACT: ";
            const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
            // VP already has its Presentation row even before the swapchain
            // is known. DirectShow still adds Present alongside Output.
            Assert::AreEqual(baseline.size() + size_t(alpha ? 1 : 2), rows.size());
            if (alpha) Assert::IsTrue(Find(rows,L"Presentation:").value==L"Flip (swapchain)    Queue 0/0");
            VerifyNative(stats);
        }
    }
    TEST_METHOD(RasterAndShaderContinuationRowsUseExplicitSharedValueColumn)
    {
        const auto rows = StatsOverlayWindow::BuildStatsRows(Example(true));
        size_t continuationCount = 0;
        for (const auto& row : rows) if (row.label.empty())
        {
            ++continuationCount;
            Assert::IsFalse(row.value.empty());
            Assert::IsTrue(row.value.front() == L'[' || row.value.front() == L'-');
            Assert::AreEqual(0, row.gapBefore);
        }
        Assert::AreEqual(size_t(4), continuationCount);
        Graphics graphics; Assert::IsTrue(graphics.dc && graphics.font);
        SIZE columns{}; const std::wstring spaces(StatsOverlayLayout::LabelColumns, L' ');
        Assert::IsTrue(GetTextExtentPoint32W(graphics.dc, spaces.c_str(), int(spaces.size()), &columns) != FALSE);
        Assert::AreEqual(StatsOverlayLayout::Padding + int(columns.cx), StatsOverlayLayout::ValueX(graphics.dc));
    }
    TEST_METHOD(LongProfileShaderLutAndStatusNamesAreMeasuredAndEllipsized)
    {
        auto stats = Example(true); const std::wstring longName(250, L'W');
        stats.dtmProfile = longName.c_str(); stats.activeShaderRule = longName.c_str();
        stats.activeShaders = {CString(longName.c_str())}; stats.displayLut = longName.c_str();
        stats.outputSweep = longName.c_str();
        const CString status = L"STATUS: " + CString(longName.c_str());
        stats.outputMode.Replace(L"STATUS: Active", status);
        VerifyNative(stats);
        Graphics graphics; Assert::IsTrue(graphics.dc && graphics.font);
        const int available = StatsOverlayLayout::Width - StatsOverlayLayout::Padding - StatsOverlayLayout::ValueX(graphics.dc);
        const auto fitted = StatsOverlayLayout::FitText(graphics.dc, longName, available);
        Assert::IsTrue(fitted.size() < longName.size()); Assert::IsTrue(fitted.substr(fitted.size() - 3) == L"...");
        SIZE extent{}; Assert::IsTrue(GetTextExtentPoint32W(graphics.dc, fitted.c_str(), int(fitted.size()), &extent) != FALSE);
        Assert::IsTrue(extent.cx <= available);
        Assert::AreEqual(L"Cinema", StatsOverlayLayout::FitText(graphics.dc, L"Cinema", available).c_str());
        Assert::IsTrue(StatsOverlayLayout::FitText(graphics.dc, longName, 1).empty());
        Assert::IsTrue(StatsOverlayLayout::FitText(graphics.dc, longName, 0).empty());
    }
    TEST_METHOD(ProductionHdrAndGpuValuesFitOrWrapWithoutLosingDiagnosticNumbers)
    {
        Graphics graphics; Assert::IsTrue(graphics.dc && graphics.font);
        for (const bool dolby : {false,true})
            for (const double value : {10000.0, 0.001, 0.00001})
            {
                auto stats = Example(false);
                RendererHdrStatus hdr; hdr.hdr = true; hdr.dolbyVision = dolby;
                hdr.maxCll = value; hdr.maxFall = value; hdr.masteringMin = 0.00001;
                hdr.masteringMax = 0.00002; hdr.peakDetectionEnabled = true; hdr.detectedValid = true;
                hdr.detectedPeakNits = value; hdr.detectedLinearAvgNits = value;
                hdr.sceneValid = true; hdr.scenePeakNits = value; hdr.sceneAvgNits = value;
                stats.hdr10 = HdrOsdFormatting::Static(hdr); stats.measuredHdr = HdrOsdFormatting::Measured(hdr);
                stats.renderLoadKnown = true; stats.renderLoadGpuValid = true; stats.cpuUsageKnown = true;
                stats.cpuUsageAvgPercent = stats.cpuUsagePeakPercent = 100.0;
                stats.renderLoadGpuPercentValid = true;
                stats.renderLoadGpuAvgPercent = stats.renderLoadGpuPercent = 1000.0;
                const auto raw = StatsOverlayWindow::BuildStatsRows(stats);
                const auto arranged = StatsOverlayLayout::Arrange(graphics.dc, raw);
                const int available = StatsOverlayLayout::Width - StatsOverlayLayout::Padding - StatsOverlayLayout::ValueX(graphics.dc);
                for (const wchar_t* label : {L"HDR10 (nits):", L"Measured (nits):", L"10s avg/max:"})
                {
                    const auto first = std::find_if(arranged.begin(), arranged.end(),
                        [&](const auto& row) { return row.label == label; });
                    Assert::IsTrue(first != arranged.end());
                    std::wstring restored;
                    for (auto at = first; at != arranged.end() && (at == first || at->label.empty()); ++at)
                    {
                        if (!restored.empty()) restored += L" "; restored += at->value;
                        Assert::AreEqual(at->value.c_str(), StatsOverlayLayout::FitText(graphics.dc, at->value, available).c_str());
                    }
                    Assert::AreEqual(Find(raw, label).value.c_str(), restored.c_str());
                }
                VerifyNative(stats);
            }
    }
    TEST_METHOD(SectionGapsFollowExistingSectionsWithoutDoubleAlphaGap)
    {
        for (const bool alpha : {false, true})
        {
            StatsData stats; stats.isAlphaRenderer = alpha;
            const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
            Assert::AreEqual(alpha ? 0 : StatsOverlayLayout::SectionGap, Find(rows, L"Delay:").gapBefore);
            Assert::AreEqual(StatsOverlayLayout::SectionGap, Find(rows, alpha ? L"Presentation:" : L"Queue R/C/T:").gapBefore);
            const int gaps = std::accumulate(rows.begin(), rows.end(), 0, [](int sum, const auto& row) { return sum + row.gapBefore; });
            Assert::AreEqual(StatsOverlayLayout::SectionGap, Find(rows, L"Stats elapsed:").gapBefore);
            Assert::AreEqual((alpha ? 2 : 4) * StatsOverlayLayout::SectionGap, gaps);
        }
    }
    TEST_METHOD(LiveTimingDigitsNeverChangeTheNativePanelHeight)
    {
        Graphics graphics;
        const int available=StatsOverlayLayout::Width-StatsOverlayLayout::Padding-
            StatsOverlayLayout::ValueX(graphics.dc);
        {
            auto s=Example(false);
            s.renderLoadKnown=true;
            auto rows=[&] { return StatsOverlayLayout::Arrange(graphics.dc,StatsOverlayWindow::BuildStatsRows(s)); };
            const int original=StatsOverlayLayout::Height(rows());
            s.renderLoadGpuValid=true;
            s.processingPerformance.available=true;
            s.processingPerformance.windowMilliseconds=2000;
            for (size_t count : {9,99,240,600,1200,2400}) {
                s.renderLoadGpuFrames=count-1;
                s.renderLoadFrames=count;
                s.renderLoadGpuAvgMs=12.34;
                s.renderLoadGpuPeakMs=123.45;
                s.processingPerformance.preparationCalls=count;
                s.processingPerformance.preparation.wall.peak=123.45;
                s.processingPerformance.preparation.splitAvailable=true;
                s.processingPerformance.preparation.cpuAverageMs=12.34;
                s.processingPerformance.preparation.waitAverageMs=34.56;
                const auto layout=rows();
                Assert::AreEqual(original,StatsOverlayLayout::Height(layout));
                const auto& gpu=Find(layout,L"GPU span:");
                Assert::IsFalse(gpu.wrap);
                Assert::IsTrue(StatsOverlayLayout::FitText(graphics.dc,gpu.value,available)==gpu.value);
            }
            s.renderLoadGpuPeakMs=1234567890.0;
            s.renderLoadFrames=1234567890;
            const auto layout=rows();
            Assert::AreEqual(original,StatsOverlayLayout::Height(layout));
            const auto& gpu=Find(layout,L"GPU span:");
            Assert::IsTrue(StatsOverlayLayout::FitText(graphics.dc,gpu.value,available).find(L"...")!=std::wstring::npos);
            VerifyNative(s);
        }
    }
    TEST_METHOD(EpsonTimingFitsNativeLinesAndUsesTheObservedDelayPair)
    {
        auto s = Example(true);
        s.sceneDetectMode=L"Correction";
        s.sceneTimingRatesCompatible=true;
        s.rawQueueSize=3; s.maxQueueSize=8;
        s.displayCounters.fresh=true; s.displayCounters.cutoff=11;
        ObservedPresentationV2 sample{};
        sample.mode=3; sample.counts=s.displayCounters; sample.hz=24;
        sample.totalMs=264; sample.presentMs=126; sample.referenceMs=263.19;
        s.SetObservedPresentation(sample,1.0/57600);
        s.headroom.frameSamples=120;
        s.headroom.average={8.78,21.05,32.92};
        s.headroom.peak={9.28,22.25,32.42};
        Graphics g;
        const auto layout=StatsOverlayLayout::Arrange(g.dc,StatsOverlayWindow::BuildStatsRows(s));
        const int available=StatsOverlayLayout::Width-StatsOverlayLayout::Padding-StatsOverlayLayout::ValueX(g.dc);
        const auto* first=&Find(layout,L"Presentation:");
        const auto* end=&Find(layout,L"Stats elapsed:");
        Assert::IsTrue(end-first==7);
        for (auto* row=first;row!=end;++row) {
            Assert::IsFalse(row->wrap);
            Assert::IsTrue(StatsOverlayLayout::FitText(g.dc,row->value,available)==row->value);
        }
        Assert::IsTrue(first[0].value==L"Independent Flip    Queue 3/8");
        Assert::IsTrue(first[1].value==L"264 ms   Renderer 138 ms   Present 126 ms");
        Assert::IsTrue(first[2].value==L"avg 8.78 ms (21%)   max 9.28 ms (22%)");
        Assert::IsTrue(first[3].value==L"+0.81 ms   +0.02 frames");
        Assert::IsTrue(first[4].value==L"+2.6 ms/h");
        Assert::IsTrue(first[5].value==L"Drop every ~16h");
        Assert::IsTrue(first[6].value==L"Drop eligible in ~10h   26.3 ms left");
        for (const auto& row:layout)
            Assert::IsTrue(row.label!=L"Last adjustment:" && row.label!=L"Last frame event:" &&
                row.label!=L"Timing error:");
        VerifyNative(s);
    }

    TEST_METHOD(LastObservedTimingRemainsVisibleWithoutLiveTiming)
    {
        auto stats = Example(true);
        stats.sceneDetectMode = L"Correction";
        stats.lastObservedPresentMode = 3;
        stats.lastObservedDrift = L"+2.00 ms";
        stats.lastObservedCorrection = L"24.0 ms to nearest threshold";
        Graphics graphics;
        const auto rows = StatsOverlayLayout::Arrange(graphics.dc, StatsOverlayWindow::BuildStatsRows(stats));
        Assert::IsTrue(Find(rows, L"Presentation:").value.find(L"Independent Flip (last seen)") == 0);
        Assert::IsTrue(Find(rows, L"Clock drift:").value == L"Last seen: +2.00 ms");
        Assert::IsTrue(Find(rows, L"Correction:").value == L"Last seen: 24.0 ms to nearest threshold");
        Assert::AreEqual(0u, stats.observedPresentMode);
        stats.sceneDetectMode = L"Off";
        CString drift, correction;
        stats.FormatClockRows(drift, correction);
        Assert::IsTrue(correction == L"Off");
    }

    TEST_METHOD(LgShowsResidualAfterVerifiedStepsAndKeepsTheRateThroughRechecks)
    {
        StatsData::TimingHistory history;
        auto sample=[](double error, uint64_t repeats, bool recovering) {
            auto s=Example(true);
            s.sceneDetectMode=L"Correction";
            s.sceneTimingRatesCompatible=true;
            s.sceneTimingStatus=L"Ready";
            s.displayCounters.fresh=true; s.displayCounters.cutoff=11;
            s.displayCounters.repeated=s.sceneDetectCorrectionRepeats=repeats;
            s.cadenceIntervalEstimate=recovering ? L"Unavailable" : L"Repeat every 1m47s";
            ObservedPresentationV2 o{};
            o.mode=3; o.counts=s.displayCounters; o.hz=59.95;
            o.referenceMs=149.133; o.totalMs=o.referenceMs+error;
            s.SetObservedPresentation(o,0,recovering ? 0 : -0.0094);
            s.driftEvidenceSeconds=recovering ? 0 : 302.9;
            return s;
        };
        auto before=sample(-16.392,2,false);
        before.sceneCorrectionDue=true; before.sceneCorrectionAction=1; before.sceneCorrectionBlockReason=L"scene";
        before.UpdateTimingHistory(history,1000,false);
        CString drift, correction;
        before.FormatClockRows(drift,correction);
        Assert::IsTrue(drift==L"-16.39 ms   -0.98 frames" && correction.Find(L"Waiting for scene cut")>=0);
        auto after=sample(0.232,3,true);
        after.adjustment={1,SceneAdjustment::Verified,20123};
        after.UpdateTimingHistory(history,2000,true);
        after.FormatClockRows(drift,correction);
        Assert::IsTrue(drift==L"+0.23 ms   +0.01 frames" && correction.Find(L"Waiting")==-1);
        Assert::IsTrue(after.DriftRateText()==before.DriftRateText());
        auto missing=sample(0,3,true);
        missing.displayCounters.fresh=false;
        missing.observedPresentMode=0; missing.observedHz=0;
        missing.sceneTimingStatus=L"Unavailable";
        missing.sceneTimingRatesCompatible=false;
        missing.displayRefreshRate=0; missing.displayRefreshRateStatus=L"unavailable";
        auto held=missing;
        held.UpdateTimingHistory(history,5500,true);
        const auto rows=StatsOverlayWindow::BuildStatsRows(held);
        Assert::IsTrue(Find(rows,L"Clock drift:").value==drift.GetString());
        Assert::IsTrue(Find(rows,L"Correction:").value==correction.GetString());
        Assert::IsTrue(Find(rows,L"Drift rate:").value==before.DriftRateText().GetString());
        Assert::IsTrue(Find(rows,L"Frame interval:").value==L"Est. Repeat every 1m47s");
        Assert::IsTrue(held.displayRefreshRate==after.displayRefreshRate);
        Assert::IsTrue(!held.observedPresentMode && !held.displayCounters.fresh);
        for(const auto& row:rows) Assert::IsTrue(row.value.find(L"Unavailable")==std::wstring::npos);
        auto expired=missing;
        expired.UpdateTimingHistory(history,10000,true);
        expired.FormatClockRows(drift,correction);
        Assert::IsTrue(drift.Find(L"Last seen:")==0 && correction==L"Unavailable");
        Assert::IsTrue(expired.lastDriftRate.IsEmpty() && expired.displayRefreshRate==0);
        auto drop=sample(-1.09,3,false);
        ++drop.sceneDetectCorrectionDrops;
        drop.UpdateTimingHistory(history,11000,false);
        drop.FormatClockRows(drift,correction);
        Assert::IsTrue(drift==L"-1.09 ms   -0.07 frames");
        ++missing.displayCounters.cutoff;
        missing.UpdateTimingHistory(history,11500,true);
        Assert::IsTrue(missing.lastObservedDrift.IsEmpty() && missing.lastDriftRate.IsEmpty());
    }

    TEST_METHOD(CorrectionUsesSignedDistanceAndRequiresActualDueEvidenceForCutStatus)
    {
        auto s=Example(true);
        s.sceneDetectMode=L"Correction";
        s.sceneTimingRatesCompatible=true;
        s.displayCounters.fresh=true; s.displayCounters.cutoff=11;
        ObservedPresentationV2 sample{};
        sample.mode=3; sample.counts=s.displayCounters; sample.hz=25; sample.referenceMs=250;
        CString drift, correction;
        const auto show=[&](double ms, double rate) {
            sample.totalMs=250+ms;
            s.SetObservedPresentation(sample,rate);
            s.FormatClockRows(drift, correction);
        };
        show(2.0,0);
        Assert::IsTrue(drift==L"+2.00 ms   +0.05 frames" && s.DriftRateText()==L"Measuring trend" && correction==L"24.0 ms to nearest threshold");
        s.SetObservedPresentation(sample,0,1.0/36000,true);
        s.FormatClockRows(drift,correction);
        Assert::IsTrue(drift==L"+2.00 ms   +0.05 frames" && s.DriftRateText()==L"+4.0 ms/h (rates)" && correction==L"24.0 ms to nearest threshold");
        s.SetObservedPresentation(sample,0,-1.0/36000,false);
        s.FormatClockRows(drift,correction);
        Assert::IsTrue(drift==L"+2.00 ms   +0.05 frames" && s.DriftRateText()==L"-4.0 ms/h (estimate)" && correction==L"24.0 ms to nearest threshold");
        s.driftEvidenceSeconds=242.0;
        s.FormatClockRows(drift,correction);
        Assert::IsTrue(drift==L"+2.00 ms   +0.05 frames" && s.DriftRateText()==L"-4.0 ms/h   242 s fit" && correction==L"24.0 ms to nearest threshold");
        show(2.0,-1.0/36000);
        Assert::IsTrue(correction==L"Repeat eligible in ~7h   28.0 ms left");
        show(-2.0,-1.0/36000);
        Assert::IsTrue(correction==L"Repeat eligible in ~6h   24.0 ms left");
        show(80,0);
        Assert::IsTrue(correction==L"2 frames late   Confirming");
        s.sceneCorrectionDue=true; s.sceneCorrectionAction=-1; s.sceneCorrectionBlockReason=L"scene";
        show(80,0);
        Assert::IsTrue(correction==L"2 frames late   Waiting for scene cut");
        s.sceneCorrectionBlockReason=L"upload";
        show(80,0);
        Assert::IsTrue(correction==L"2 frames late   Last cut missed (upload)");
        s.sceneCorrectionBlockReason=L"scene";
        s.sceneCorrectionAction=1;
        show(-40,0);
        Assert::IsTrue(correction==L"1 frame early   Waiting for scene cut");
        s.sceneCorrectionBlockReason=L"buffer";
        show(-40,0);
        Assert::IsTrue(correction==L"1 frame early   Waiting for buffer");
        ++s.displayCounters.cutoff;
        show(-40,1.0/36000);
        Assert::IsTrue(correction==L"Measuring" && drift==L"Measuring");
        sample.counts=s.displayCounters;
        sample.referenceMs=0;
        show(10,0);
        Assert::IsTrue(correction==L"Measuring" && drift==L"Measuring");
        s.sceneDetectMode=L"Off";
        show(10,0);
        Assert::IsTrue(correction==L"Off");
    }

    TEST_METHOD(DetailedTimingStaysOutOfVpAndDirectShowRetainsItsOwnMetrics)
    {
        for (const bool alpha : {false, true})
            for (const bool available : {false, true})
            {
                auto stats = Example(alpha);
                stats.renderLoadKnown = true; stats.renderLoadGpuValid = available;
                stats.renderLoadGpuAvgMs = 5; stats.renderLoadGpuPeakMs = 9;
                stats.renderLoadGpuFrames = 50; stats.renderLoadFrames = 120;
                stats.cpuUsageKnown = available;
                stats.cpuUsageAvgPercent = 12; stats.cpuUsagePeakPercent = 34;
                stats.renderLoadGpuPercentValid = available;
                stats.renderLoadGpuAvgPercent = 16; stats.renderLoadGpuPercent = 20;
                stats.measuredRefreshRate = 59.94;
                stats.renderLoadFramePeriodMs = 16.68;
                stats.renderLoadFramePeriodFromRenderCadence = true;
                stats.processingPerformance.available = available;
                stats.processingPerformance.windowMilliseconds = 2000;
                stats.processingPerformance.sourceDraws = 48;
                const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
                if (alpha) {
                    for (const auto& row : rows)
                        for (const auto* name : {L"GPU span:", L"Prep avg (ms):", L"New avg (ms):",
                            L"Reuse avg (ms):", L"10s avg/max:", L"Source interval:", L"Render budget:",
                            L"Queue:", L"Present:", L"- Present:", L"- Renderer:", L"Headroom (5s):",
                            L"Submit (5s):", L"Timing (5s avg):", L"D/R estimate:", L"Scene Mode:"})
                            Assert::IsTrue(row.label != name);
                    Find(rows, L"Input frames:"); Find(rows, L"Output frames:");
                    VerifyNative(stats);
                    continue;
                }
                Find(rows, L"GPU span:"); Find(rows, L"10s avg/max:");
                Find(rows, L"Source interval:"); Find(rows, L"Render budget:");
                Find(rows, L"Queue R/C/T:");
                Find(rows, L"Input frames:"); Find(rows, L"Output frames:"); Find(rows, L"D/R estimate:");
                if (available)
                {
                    Assert::IsTrue(Find(rows,L"GPU span:").value.find(L"50/120 async 10s") != std::wstring::npos);
                    Assert::IsTrue(Find(rows,L"10s avg/max:").value == L"CPU 12/34%, GPU span/budget 16/20%");
                    Assert::IsTrue(Find(rows,L"Source interval:").value.find(L"59.940 fps") != std::wstring::npos);
                    Assert::IsTrue(Find(rows,L"Render budget:").value.find(L"16.68 ms") != std::wstring::npos);
                }
                VerifyNative(stats);
            }
    }
    TEST_METHOD(WarmupAndUnavailableStatusesRemainVisibleAndDoNotFabricateNumbers)
    {
        auto stats = Example(true); stats.renderLoadKnown = true;
        stats.displayRefreshRate = 0.0; stats.displayRefreshRateStatus = L"quarantined";
        stats.presentationTimingStatus = L"warming"; stats.sceneDetectMode = L"Repeat/Drop";
        stats.sceneTimingStatus = L"warming"; stats.renderLoadSettling = true;
        const auto rows = StatsOverlayWindow::BuildStatsRows(stats);
        Assert::IsTrue(Find(rows, L"- Display Rate:").value.find(L"quarantined") != std::wstring::npos);
        Assert::IsTrue(Find(rows, L"Delay:").value == L"Measuring");
        Assert::IsTrue(Find(rows, L"Frame (5s):").value == L"---");
        Assert::IsTrue(Find(rows, L"Clock drift:").value == L"Measuring");
        VerifyNative(stats);
    }
};
}
