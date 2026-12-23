#include "pch.h"
#include "CppUnitTest.h"

#include "../VideoProcessor-Lib/vprenderer/LibplaceboPluginVideoRenderer.h"
#include "../VideoProcessor-Lib/AspectRatioOsd.h"
#include "../VideoProcessor-Lib/vprenderer/OptionalRendererLayout.h"

#include <type_traits>
#include <ConfigFile.h>
#include <UnifiedProfileRuntime.h>
#include "../VideoProcessor-Lib/vprenderer/LibplaceboRendererPluginApi.h"
#include <atomic>
#include <fstream>
#include <mutex>
#include <thread>
#include <chrono>

namespace
{
    std::mutex snapshotTestLogMutex;
    std::ofstream snapshotTestLog;
    std::atomic<unsigned> snapshotTestReads{0};
    std::atomic<int> snapshotDeviceDepth{0};
    std::atomic<unsigned> nativeP210Initializations{0};
    void __cdecl SnapshotTestLog(const char* message)
    {
        if (strstr(message, "native P210 (no CPU repack) upload")) ++nativeP210Initializations;
        if (strstr(message, "Configuration disk read:")) ++snapshotTestReads;
        if (const auto* limit = strstr(message, "applied_device_limit="))
            snapshotDeviceDepth = std::atoi(limit + sizeof("applied_device_limit=") - 1);
        std::lock_guard<std::mutex> guard(snapshotTestLogMutex);
        if (snapshotTestLog) snapshotTestLog << message << std::endl;
    }
    struct NativeP210Buffer : IUnknown
    {
        std::atomic<int> references{0};
        HRESULT QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
        ULONG AddRef() override { ++references; return 1; }
        ULONG Release() override { --references; return 0; }
    };
    struct SnapshotTestCallback : IRendererCallback
    {
        std::atomic<RendererState> state{RENDERSTATE_UNKNOWN};
        void OnRendererState(RendererState value, uint32_t) override { state = value; }
        void OnRendererDetailString(const CString&, uint32_t) override {}
    };
}



using namespace Microsoft::VisualStudio::CppUnitTestFramework;


namespace VideoProcessorTest
{
	TEST_CLASS(LibplaceboPluginProxyTests)
	{
	public:
        TEST_METHOD(PluginApiVersionCompatibilityFailsClosed)
        {
            Assert::AreEqual(uint32_t(40), VP_LIBPLACEBO_PLUGIN_API_VERSION);
            Assert::IsTrue(IsCompatibleLibplaceboPluginApiVersion(40));
            Assert::IsFalse(IsCompatibleLibplaceboPluginApiVersion(35));
            Assert::IsFalse(IsCompatibleLibplaceboPluginApiVersion(36));
            Assert::IsFalse(IsCompatibleLibplaceboPluginApiVersion(37));
            Assert::IsFalse(IsCompatibleLibplaceboPluginApiVersion(38));
            Assert::IsFalse(IsCompatibleLibplaceboPluginApiVersion(39));
            Assert::IsFalse(IsCompatibleLibplaceboPluginApiVersion(41));
            Assert::IsFalse(IsCompatibleLibplaceboPluginApiVersion(0));
        }

        TEST_METHOD(CurrentRendererUsesItsPrivatePluginAndRuntime)
        {
            using namespace OptionalRendererLayout;
            Assert::IsTrue(PluginPath(L"C:\\VP") == L"C:\\VP\\vprenderer-beta\\VideoProcessorVPRendererBeta.dll");
            Assert::AreEqual(L"vprenderer-beta", DirectoryName());
            Assert::AreEqual(L"VideoProcessorVPRendererBeta.dll", PluginFileName());
            Assert::AreEqual(L"VideoProcessorVPRendererScene.dll", PluginFileName(true));
            Assert::IsTrue(PluginPath(L"C:\\VP", true) == L"C:\\VP\\vprenderer-beta\\VideoProcessorVPRendererScene.dll");
            Assert::AreEqual(L"libplacebo-388.dll", PrivateDependencies()[3]);
        }
        template<class Headroom, class GetCounters>
        static void CheckDisplayCounterExport(HMODULE plugin, const IVideoRenderer* renderer, const char* name)
        {
            const auto get = reinterpret_cast<GetCounters>(GetProcAddress(plugin, name));
            Assert::IsTrue(get != nullptr);
            struct Guarded {
                Headroom sample{};
                uint64_t guard = UINT64_MAX;
                PresentationHeadroomV5 padding{};
            } buffer;
            DisplayCountersV2 counts{};
            buffer.sample.frameSamples = UINT32_MAX;
            Assert::IsFalse(get(nullptr, &counts, false, false, &buffer.sample));
            Assert::IsTrue(buffer.sample.frameSamples == UINT32_MAX);
            Assert::IsTrue(get(renderer, &counts, false, false, &buffer.sample));
            Assert::IsTrue(buffer.sample.frameSamples != UINT32_MAX);
            Assert::IsTrue(buffer.guard == UINT64_MAX, L"Renderer overran the caller's headroom layout");
            Assert::IsTrue(get(renderer, &counts, false, false, nullptr));
        }

		TEST_METHOD(AspectOsdMapsEveryNamedFormat)
		{
			struct Expected { double value; const wchar_t* ratio; const wchar_t* name; };
			const Expected expected[] = {
				{ 4.0 / 3.0, L"4:3", L"TV" },
				{ 1.37, L"1.37:1", L"Academy" },
				{ 1.43, L"1.43:1", L"IMAX 70mm" },
				{ 1.66, L"1.66:1", L"European widescreen" },
				{ 16.0 / 9.0, L"16:9", L"HDTV" },
				{ 1.85, L"1.85:1", L"Flat" },
				{ 1.90, L"1.90:1", L"Digital IMAX" },
				{ 2.00, L"2.00:1", L"Univisium" },
				{ 2.20, L"2.20:1", L"70mm / Todd-AO" },
				{ 2.35, L"2.35:1", L"CinemaScope" },
				{ 2.39, L"2.39:1", L"Scope" },
				{ 2.40, L"2.40:1", L"Scope" },
				{ 2.76, L"2.76:1", L"Ultra Panavision 70" }
			};
			for (const auto& item : expected)
			{
				const auto label = AspectRatioOsd::Classify(item.value);
				Assert::IsTrue(label.ratio == item.ratio);
				Assert::IsTrue(label.name == item.name);
			}
			Assert::IsTrue(AspectRatioOsd::Classify(1.50).name == L"Unknown");
			Assert::IsTrue(AspectRatioOsd::Classify(1.503).ratio == L"1.503:1");
			Assert::IsTrue(AspectRatioOsd::Classify(2.50).ratio == L"2.50:1");
			Assert::IsTrue(AspectRatioOsd::Classify(0.0).ratio == L"---");
		}

		TEST_METHOD(AspectOsdSnapsAtOnePercentAndHoldsAmbiguousChanges)
		{
			const double isolatedTargets[] = {
				4.0 / 3.0, 1.37, 1.43, 1.66, 16.0 / 9.0,
				1.85, 1.90, 2.00, 2.20, 2.76
			};
			for (double target : isolatedTargets)
			{
				const auto atTarget = AspectRatioOsd::Classify(target);
				Assert::IsTrue(AspectRatioOsd::Classify(
					target * 0.99).ratio == atTarget.ratio);
				Assert::IsTrue(AspectRatioOsd::Classify(
					target * 1.01).ratio == atTarget.ratio);
				Assert::IsTrue(AspectRatioOsd::Classify(
					target * 0.9899).name == L"Unknown");
				Assert::IsTrue(AspectRatioOsd::Classify(
					target * 1.0101).name == L"Unknown");
			}
			const auto atBoundary = AspectRatioOsd::Classify(2.76 * 1.01);
			Assert::IsTrue(atBoundary.ratio == L"2.76:1");
			Assert::IsTrue(AspectRatioOsd::Classify(2.76 * 1.01001).name == L"Unknown");
			Assert::IsTrue(AspectRatioOsd::Classify(2.39).ratio == L"2.39:1");
			Assert::IsTrue(AspectRatioOsd::Classify(2.40).ratio == L"2.40:1");
			Assert::IsTrue(AspectRatioOsd::Classify(
				2.0 * 2.39 * 2.40 / (2.39 + 2.40)).ratio == L"2.39:1");
			Assert::IsTrue(AspectRatioOsd::Classify(2.345).ratio == L"2.35:1");
			Assert::IsTrue(AspectRatioOsd::Classify(21.0 / 9.0).ratio == L"2.35:1");
			Assert::IsTrue(AspectRatioOsd::Classify(2.324455).ratio == L"2.35:1");
			AspectRatioOsd osd;
			DetectedPictureAspect reading{1, 1, 2.39, true};
			Assert::IsTrue(osd.Update(reading, 1000).ratio == L"2.39:1");
			reading.publicationGeneration = 2;
			reading.ratio = 2.40;
			Assert::IsTrue(osd.Update(reading, 1100).ratio == L"2.39:1");
			Assert::IsTrue(osd.Update(reading, 6099).ratio == L"2.39:1");
			Assert::IsTrue(osd.Update(reading, 6100).ratio == L"2.40:1");
			reading.publicationGeneration = 3;
			reading.ratio = 2.40 * 1.03;
			Assert::IsTrue(osd.Update(reading, 6200).ratio == L"2.40:1");
			reading.sourceGeneration = 2;
			reading.publicationGeneration = 1;
			reading.ratio = 2.39;
			Assert::IsTrue(osd.Update(reading, 6300).ratio == L"2.39:1");
			reading.available = false;
			reading.sourceGeneration = 0; // display-mode handoff
			Assert::IsTrue(osd.Update(reading, 6400).ratio == L"2.39:1");
			Assert::IsTrue(osd.Update(reading, 16399).ratio == L"2.39:1");
			Assert::IsTrue(osd.Update(reading, 16400).name == L"Unknown");
			reading.available = true;
			reading.sourceGeneration = 3; // actual new source
			reading.ratio = 16.0 / 9.0;
			Assert::IsTrue(osd.Update(reading, 16500).ratio == L"16:9");
			reading.publicationGeneration = 2;
			reading.ratio = 1.90;
			Assert::IsTrue(osd.Update(reading, 16600).ratio == L"1.90:1");
			Assert::IsTrue(osd.Update(reading, 16600).name == L"Digital IMAX");
		}

		TEST_METHOD(AspectOsdDiagnosticsSeparateRawLabelAndReportHeldReads)
		{
			AspectRatioOsd osd;
			DetectedPictureAspect reading{ 7, 3, 2.345, true };
			Assert::IsTrue(osd.Update(reading, 1000).ratio == L"2.35:1");
			auto state = osd.GetDiagnosticState(1100);
			Assert::IsTrue(state.readStatus == AspectRatioOsd::ReadStatus::AVAILABLE);
			Assert::AreEqual(2.345, state.lastReading.ratio, 1e-12);
			Assert::IsTrue(state.displayedLabel.ratio == L"2.35:1");
			Assert::IsTrue(state.labelStatus == AspectRatioOsd::LabelStatus::CURRENT);
			Assert::IsTrue(osd.ShouldLogDiagnostic(state));
			Assert::IsFalse(osd.ShouldLogDiagnostic(osd.GetDiagnosticState(1200)));

			reading.publicationGeneration = 4;
			reading.ratio = 2.40;
			osd.Update(reading, 1300);
			state = osd.GetDiagnosticState(1600);
			Assert::AreEqual(2.40, state.lastReading.ratio, 1e-12);
			Assert::IsTrue(state.displayedLabel.ratio == L"2.35:1");
			Assert::IsTrue(state.labelStatus == AspectRatioOsd::LabelStatus::HELD_AMBIGUOUS);
			Assert::AreEqual(uint64_t(300), state.holdAgeMs);
			Assert::IsTrue(osd.ShouldLogDiagnostic(state));

			osd.MarkReadBusy(1700);
			state = osd.GetDiagnosticState(1800);
			Assert::IsTrue(state.readStatus == AspectRatioOsd::ReadStatus::BUSY);
			Assert::AreEqual(uint64_t(500), state.lastReadAgeMs);
			Assert::IsTrue(state.labelStatus == AspectRatioOsd::LabelStatus::HELD_BUSY);
			Assert::IsTrue(osd.ShouldLogDiagnostic(state));
			Assert::IsFalse(osd.ShouldLogDiagnostic(osd.GetDiagnosticState(1900)));

			reading.available = false;
			reading.ratio = 0.0;
			osd.Update(reading, 2000);
			state = osd.GetDiagnosticState(2500);
			Assert::IsTrue(state.readStatus == AspectRatioOsd::ReadStatus::UNAVAILABLE);
			Assert::IsTrue(state.labelStatus == AspectRatioOsd::LabelStatus::HELD_UNAVAILABLE);
			Assert::AreEqual(uint64_t(500), state.holdAgeMs);
			Assert::IsTrue(osd.ShouldLogDiagnostic(state));
			osd.Update(reading, 12000);
			state = osd.GetDiagnosticState(12000);
			Assert::IsTrue(state.displayedLabel.ratio == L"---");
			Assert::IsTrue(state.labelStatus == AspectRatioOsd::LabelStatus::UNKNOWN);
			Assert::IsTrue(osd.ShouldLogDiagnostic(state));
		}

		TEST_METHOD(RendererMetadataCyclesReuseAcceptedSnapshotWithoutDiskReads)
		{
			// Exercise the real renderer DLL and D3D initialization without capture hardware.
			HMODULE testModule = nullptr;
			Assert::IsTrue(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
				GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&SnapshotTestLog), &testModule) != FALSE);
			wchar_t modulePath[MAX_PATH] = {};
			GetModuleFileNameW(testModule, modulePath, MAX_PATH);
			const std::wstring fullPath(modulePath);
			const std::wstring root = fullPath.substr(0, fullPath.find_last_of(L"\\/"));
            const std::wstring pluginPath = root + L"\\..\\vprenderer-beta\\VideoProcessorVPRendererBeta.dll";
			HMODULE plugin = LoadLibraryExW(pluginPath.c_str(), nullptr,
				LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
			Assert::IsNotNull(plugin, L"Build the Release renderer DLL before this integration test");
			const auto version = reinterpret_cast<VideoProcessorLibplaceboGetApiVersionFn>(
				GetProcAddress(plugin, VP_LIBPLACEBO_VERSION_EXPORT));
			const auto create = reinterpret_cast<VideoProcessorLibplaceboCreateRendererFn>(
				GetProcAddress(plugin, VP_LIBPLACEBO_CREATE_EXPORT));
			const auto destroy = reinterpret_cast<VideoProcessorLibplaceboDestroyRendererFn>(
				GetProcAddress(plugin, VP_LIBPLACEBO_DESTROY_EXPORT));
			Assert::IsTrue(version && create && destroy);
			Assert::AreEqual(VP_LIBPLACEBO_PLUGIN_API_VERSION, version());
			char temp[MAX_PATH] = {};
			GetTempPathA(MAX_PATH, temp);
			const std::string path = std::string(temp) + "vp0188-renderer-synthetic.cfg";
			const std::string initial = "[general]\npersist_profile_selection: false\nswitch_refresh_rate: never\n"
				"[vprenderer]\nquality: high\nprofile_update_mode: live\n"
				"[vprenderer.fast]\nshortcut: F4\nquality: fast\n"
				"[queue.Normal]\nqueue_size: 8\npresentation_queue_depth: 4\n"
				"[queue.Same]\nshortcut: F1\npresentation_queue_depth: 4\n"
				"[queue.Fast]\nshortcut: F2\npresentation_queue_depth: 1\n";
			std::ofstream(path) << initial;
			snapshotTestLog.open(root + L"\\vp0188-renderer-integration.log", std::ios::trunc);
			snapshotTestReads = 0;
			snapshotDeviceDepth = 0;
			SnapshotTestCallback callback;
			struct Cleanup
			{
				HMODULE plugin;
				HWND window;
				IVideoRenderer* renderer = nullptr;
				VideoProcessorLibplaceboDestroyRendererFn destroy;
				~Cleanup()
				{
					if (renderer) { renderer->Stop(); destroy(renderer); }
					if (window) DestroyWindow(window);
					FreeLibrary(plugin);
					std::lock_guard<std::mutex> guard(snapshotTestLogMutex);
					snapshotTestLog.close();
				}
			} cleanup{plugin, CreateWindowExW(0, L"STATIC", L"VP-0188 renderer test",
				WS_POPUP, 0, 0, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr), nullptr, destroy};
			Assert::IsNotNull(cleanup.window);
			cleanup.renderer = create(&callback, 188, cleanup.window, nullptr, false, 1,
				VideoConversionOverride::VIDEOCONVERSION_NONE, path.c_str(), SnapshotTestLog);
			Assert::IsNotNull(cleanup.renderer);
			ConfigFile config;
			Assert::IsTrue(config.Load(path));
			UnifiedProfileRuntime::Runtime runtime;
			std::string error;
			Assert::IsTrue(runtime.Initialize(config, {}, error), std::wstring(error.begin(), error.end()).c_str());
			CString active;
			bool restart = false, reset = false;
			Assert::IsTrue(cleanup.renderer->ApplyApplicationState(*runtime.GetSnapshot(), active, restart, reset));
			VideoStateComPtr state = new VideoState();
			state->valid = true;
			state->displayMode = std::make_shared<DisplayMode>(320, 180, false, 60000, 1001);
			state->videoFrameEncoding = VideoFrameEncoding::BGRA_8BIT;
			state->eotf = EOTF::PQ;
			state->colorspace = ColorSpace::BT_2020;
			state->hdrData = std::make_shared<HDRData>();
			state->hdrData->masteringDisplayMaxLuminance = 1000;
			state->hdrData->maxCll = 1000;
			state->hdrData->maxFall = 400;
			const auto startRenderer = [&]() {
				Assert::IsTrue(cleanup.renderer->OnVideoState(state));
				cleanup.renderer->Build();
				cleanup.renderer->Start();
				const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
				while (callback.state != RENDERSTATE_RENDERING && callback.state != RENDERSTATE_FAILED &&
					std::chrono::steady_clock::now() < deadline)
				{
					MSG message;
					while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
					{ TranslateMessage(&message); DispatchMessageW(&message); }
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
				}
				Assert::IsTrue(callback.state == RENDERSTATE_RENDERING, L"Renderer did not initialize; see vp0188-renderer-integration.log");
			};
			startRenderer();
            CheckDisplayCounterExport<PresentationHeadroomV2, GetDisplayCountersV5Fn>(plugin, cleanup.renderer, VP_DISPLAY_COUNTERS_V5_EXPORT);
            CheckDisplayCounterExport<PresentationHeadroomV3, GetDisplayCountersV6Fn>(plugin, cleanup.renderer, VP_DISPLAY_COUNTERS_V6_EXPORT);
            CheckDisplayCounterExport<PresentationHeadroomV4, GetDisplayCountersV7Fn>(plugin, cleanup.renderer, VP_DISPLAY_COUNTERS_V7_EXPORT);
            CheckDisplayCounterExport<PresentationHeadroomV5, GetDisplayCountersV8Fn>(plugin, cleanup.renderer, VP_DISPLAY_COUNTERS_V8_EXPORT);
            const auto getV9 = reinterpret_cast<GetDisplayCountersV9Fn>(
                GetProcAddress(plugin, VP_DISPLAY_COUNTERS_V9_EXPORT));
            Assert::IsTrue(getV9 != nullptr);
            struct GuardedCadence {
                DisplayCadenceV1 film{24,60,99,9,true};
                uint64_t guard = UINT64_MAX;
            } cadence;
            DisplayCountersV2 displayed{};
            PresentationHeadroomV5 work{};
            Assert::IsFalse(getV9(nullptr, &displayed, false, false, &work, &cadence.film));
            Assert::IsTrue(cadence.film.extraRefreshes == 9);
            // No video has been submitted. This must invalidate even a previously
            // non-empty reading, including for callers requesting only cadence.
            Assert::IsTrue(getV9(cleanup.renderer, &displayed, false, false, nullptr, &cadence.film));
            Assert::IsTrue(!cadence.film.eligible && !cadence.film.intervals && !cadence.film.extraRefreshes);
            Assert::IsTrue(getV9(cleanup.renderer, &displayed, true, false, &work, &cadence.film));
            Assert::IsTrue(cadence.guard == UINT64_MAX && !cadence.film.eligible);
            Assert::IsTrue(getV9(cleanup.renderer, &displayed, false, false, &work, nullptr));
			Assert::AreEqual(4,snapshotDeviceDepth.load(),L"Initial Queue depth was not applied to the D3D device");
			UnifiedProfileRuntime::SelectionResult queue;
			Assert::IsTrue(runtime.SelectKey("F1",{},queue,error));
			Assert::IsTrue(cleanup.renderer->ApplyApplicationState(*queue.snapshot,active,restart,reset));
			Assert::IsFalse(restart,L"Identical presentation depth requested a device rebuild");
			Assert::IsTrue(runtime.SelectKey("F2",{},queue,error));
			Assert::IsTrue(cleanup.renderer->ApplyApplicationState(*queue.snapshot,active,restart,reset));
			Assert::IsTrue(restart,L"Changing Queue depth needs a new swap chain");
			cleanup.renderer->Stop();
			destroy(cleanup.renderer);
			cleanup.renderer = nullptr;
			callback.state = RENDERSTATE_UNKNOWN;
			snapshotDeviceDepth = 0;
			cleanup.renderer = create(&callback,189,cleanup.window,nullptr,false,1,
				VideoConversionOverride::VIDEOCONVERSION_NONE,path.c_str(),SnapshotTestLog);
			Assert::IsNotNull(cleanup.renderer);
			Assert::IsTrue(cleanup.renderer->ApplyApplicationState(*queue.snapshot,active,restart,reset));
			startRenderer();
			Assert::AreEqual(1,snapshotDeviceDepth.load(),L"Rebuilt renderer used the wrong Queue profile");
			const unsigned reads = snapshotTestReads.load();
			// Disk now disagrees with the accepted snapshot. Source updates must ignore it.
			std::ofstream(path) << "[general]\nswitch_refresh_rate: never\n[vprenderer]\nquality: balanced\n";
			for (int cycle = 0; cycle < 10; ++cycle)
			{
				VideoStateComPtr missing = new VideoState(*state);
				missing->hdrData.reset();
				Assert::IsTrue(cleanup.renderer->OnVideoState(missing));
				Assert::IsTrue(cleanup.renderer->OnVideoState(state));
			}
			Assert::AreEqual(reads, snapshotTestReads.load(), L"HDR cycles reread the config file");
			UnifiedProfileRuntime::SelectionResult selection;
			Assert::IsTrue(runtime.SelectKey("F4", {}, selection, error));
			Assert::IsTrue(selection.changed);
			Assert::IsTrue(cleanup.renderer->ApplyApplicationState(*selection.snapshot, active, restart, reset));
			Assert::AreEqual(reads, snapshotTestReads.load(), L"Profile selection reread the config file");
			Assert::IsTrue(config.Load(path));
			UnifiedProfileRuntime::RefreshResult reload;
			Assert::IsTrue(runtime.Reload(config, {}, reload, error));
			Assert::IsTrue(cleanup.renderer->ApplyApplicationState(*reload.snapshot, active, restart, reset));
			Assert::AreEqual(reads, snapshotTestReads.load(), L"Accepted host reload was reread by renderer");
			Logger::WriteMessage("VP-0188: real renderer initialized; 10 HDR withdrawal/restoration cycles, profile F4, and explicit reload passed with zero renderer config disk reads.\n");
			DeleteFileA(path.c_str());
		}

        TEST_METHOD(RealRendererUploadsNativeP210AndP010ForSdrAndHdrWithoutConversion)
        {
            HMODULE module = nullptr;
            Assert::IsTrue(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&SnapshotTestLog), &module) != FALSE);
            wchar_t modulePath[MAX_PATH] = {};
            GetModuleFileNameW(module, modulePath, MAX_PATH);
            std::wstring path(modulePath); path.resize(path.find_last_of(L"\\/"));
            path += L"\\..\\vprenderer-beta\\VideoProcessorVPRendererBeta.dll";
            HMODULE plugin = LoadLibraryExW(path.c_str(), nullptr,
                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            Assert::IsNotNull(plugin);
            struct PluginCleanup { HMODULE plugin; ~PluginCleanup(){ FreeLibrary(plugin); } } pluginCleanup{plugin};
            const auto create = reinterpret_cast<VideoProcessorLibplaceboCreateRendererFn>(
                GetProcAddress(plugin, VP_LIBPLACEBO_CREATE_EXPORT));
            const auto destroy = reinterpret_cast<VideoProcessorLibplaceboDestroyRendererFn>(
                GetProcAddress(plugin, VP_LIBPLACEBO_DESTROY_EXPORT));
            Assert::IsTrue(create && destroy);
            VideoStateComPtr state = new VideoState();
            for (const auto nativeEncoding : {VideoFrameEncoding::P210, VideoFrameEncoding::P010})
            {
            state->valid = true; state->videoFrameEncoding = nativeEncoding;
            state->displayMode = std::make_shared<DisplayMode>(130, 130, false, 60000, 1001);
            std::vector<uint16_t> pixels(state->BytesPerFrame()/2);
            for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = uint16_t((64+(i%877)) << 6);
            for (const auto eotf : {EOTF::SDR, EOTF::PQ})
            {
                state->eotf = eotf; state->colorspace = eotf == EOTF::PQ ? ColorSpace::BT_2020 : ColorSpace::REC_709;
                char temporary[MAX_PATH] = {}, configPath[MAX_PATH] = {};
                Assert::IsTrue(GetTempPathA(MAX_PATH, temporary) != 0);
                Assert::IsTrue(GetTempFileNameA(temporary, "p21", 0, configPath) != 0);
                std::ofstream(configPath) << "[general]\npersist_profile_selection: false\nswitch_refresh_rate: never\n"
                    "[vprenderer]\nquality: fast\n";
                SnapshotTestCallback callback; NativeP210Buffer buffer;
                const unsigned initialized = nativeP210Initializations.load();
                {
                    struct Cleanup
                    {
                        HWND window; IVideoRenderer* renderer; VideoProcessorLibplaceboDestroyRendererFn destroy;
                        const char* config;
                        ~Cleanup(){ if(renderer){ renderer->Stop(); destroy(renderer); }
                            if(window) DestroyWindow(window); DeleteFileA(config); }
                    } cleanup{CreateWindowExW(0, L"STATIC", L"Native P210 fixture", WS_POPUP,
                        0, 0, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr), nullptr, destroy, configPath};
                    Assert::IsNotNull(cleanup.window);
                    // An explicit P010 consumer must wait for legacy v210 capture.
                    auto* forced = create(&callback, 1, cleanup.window, nullptr, false, 1,
                        VideoConversionOverride::VIDEOCONVERSION_V210_TO_P010, configPath, SnapshotTestLog);
                    Assert::IsNotNull(forced);
                    const bool accepted = forced->OnVideoState(state);
                    destroy(forced);
                    Assert::IsFalse(accepted);
                    cleanup.renderer = create(&callback, 2, cleanup.window, nullptr, false, 1,
                        VideoConversionOverride::VIDEOCONVERSION_NONE, configPath, SnapshotTestLog);
                    Assert::IsNotNull(cleanup.renderer);
                    Assert::IsTrue(cleanup.renderer->OnVideoState(state));
                    cleanup.renderer->Build(); cleanup.renderer->Start();
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
                    uint64_t sequence = 1; bool presented = false;
                    while (std::chrono::steady_clock::now() < deadline && callback.state != RENDERSTATE_FAILED)
                    {
                        MSG message;
                        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                        { TranslateMessage(&message); DispatchMessageW(&message); }
                        if (callback.state == RENDERSTATE_RENDERING)
                        {
                            VideoFrame frame(pixels.data(), sequence++, 0, &buffer);
                            cleanup.renderer->OnVideoFrame(frame);
                            CString ingress;
                            presented = cleanup.renderer->HasPresentedLiveFrame() &&
                                cleanup.renderer->GetVideoIngressInfo(ingress) &&
                                ingress.Find(nativeEncoding==VideoFrameEncoding::P010 ? L"P010 (card capture; 10-bit 4:2:0; no CPU repack)" : L"P210 (native capture; no CPU repack)") >= 0;
                            if (presented) break;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(30));
                    }
                    Assert::IsTrue(presented, L"Native P210 failed to upload and present");
                    Assert::AreEqual(initialized+(nativeEncoding==VideoFrameEncoding::P210?1u:0u), nativeP210Initializations.load());
                }
                Assert::AreEqual(0, buffer.references.load(), L"Renderer retained a capture buffer after shutdown");
            }
            }
        }

		TEST_METHOD(ActivePictureLookaheadHasExplicitProxyOverride)
		{
			using ExpectedMethod = void (
				LibplaceboPluginVideoRenderer::*)(size_t);
			Assert::IsTrue((std::is_same_v<
				decltype(&LibplaceboPluginVideoRenderer::
					SetActivePictureLookaheadFrames),
				ExpectedMethod>));
		}

		TEST_METHOD(ShutdownFinalizationHasExplicitProxyOverride)
		{
#if defined(__cpp_noexcept_function_type)
			using ExpectedMethod = bool (
				LibplaceboPluginVideoRenderer::*)() noexcept;
#else
			using ExpectedMethod = bool (
				LibplaceboPluginVideoRenderer::*)();
#endif
			Assert::IsTrue((std::is_same_v<
				decltype(&LibplaceboPluginVideoRenderer::
					FinalizeRetirementForShutdown),
				ExpectedMethod>));
		}

		TEST_METHOD(OptionalRendererUsesOnePrivateDependencyDirectory)
		{
			wchar_t temporaryDirectory[MAX_PATH] = {};
			Assert::IsTrue(GetTempPathW(
				ARRAYSIZE(temporaryDirectory), temporaryDirectory) > 0);
			const std::wstring root = std::wstring(temporaryDirectory) +
				L"VideoProcessor-vp0107-" +
				std::to_wstring(GetCurrentProcessId());
			const std::wstring pluginDirectory =
				OptionalRendererLayout::Directory(root);
			std::wstring missing;
			Assert::IsTrue(OptionalRendererLayout::FindMissingRuntimeFile(
				root, missing));
			Assert::AreEqual(OptionalRendererLayout::PluginPath(root).c_str(),
				missing.c_str());
			CreateDirectoryW(root.c_str(), nullptr);
			Assert::IsTrue(CreateDirectoryW(pluginDirectory.c_str(), nullptr) != FALSE);

			auto touch = [](const std::wstring& path)
			{
				const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0,
					nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
				Assert::IsTrue(file != INVALID_HANDLE_VALUE);
				CloseHandle(file);
			};
			const std::wstring retiredDirectory =
				OptionalRendererLayout::Join(root, L"vprenderer");
			Assert::IsTrue(CreateDirectoryW(retiredDirectory.c_str(), nullptr) != FALSE);
			// Previous API 360 files cannot satisfy the current renderer's
			// private runtime contract or become a loader fallback.
			touch(OptionalRendererLayout::Join(retiredDirectory,
				L"VideoProcessorVPRenderer.dll"));
			// Populate a complete old-family directory so this also proves
			// the loader cannot silently fall back to a usable API 360 set.
			for (const wchar_t* dependency : OptionalRendererLayout::PrivateDependencies())
			{
				std::wstring retiredDependency(dependency);
				if (retiredDependency == L"libplacebo-388.dll")
					retiredDependency = L"libplacebo-360.dll";
				touch(OptionalRendererLayout::Join(retiredDirectory,
					retiredDependency.c_str()));
			}
			Assert::IsTrue(OptionalRendererLayout::FindMissingRuntimeFile(root, missing));
			Assert::AreEqual(OptionalRendererLayout::PluginPath(root).c_str(),
				missing.c_str());
			touch(OptionalRendererLayout::PluginPath(root));
			for (size_t index = 0;
				index + 1 < OptionalRendererLayout::PrivateDependencies().size();
				++index)
			{
				touch(OptionalRendererLayout::Join(pluginDirectory,
					OptionalRendererLayout::PrivateDependencies()[index]));
			}

			const wchar_t* finalDependency =
				OptionalRendererLayout::PrivateDependencies().back();
			// A same-named root/PATH-style decoy must not satisfy the private
			// plugin contract.
			touch(OptionalRendererLayout::Join(root, finalDependency));
			Assert::IsTrue(OptionalRendererLayout::FindMissingRuntimeFile(
				root, missing));
			Assert::AreEqual(OptionalRendererLayout::Join(
				pluginDirectory, finalDependency).c_str(),
				missing.c_str());

			touch(OptionalRendererLayout::Join(
				pluginDirectory, finalDependency));
			Assert::IsFalse(OptionalRendererLayout::FindMissingRuntimeFile(
				root, missing));
			DeleteFileW(OptionalRendererLayout::Join(root, finalDependency).c_str());
			DeleteFileW(OptionalRendererLayout::PluginPath(root).c_str());
			for (const wchar_t* dependency :
				OptionalRendererLayout::PrivateDependencies())
			{
				DeleteFileW(OptionalRendererLayout::Join(
					pluginDirectory, dependency).c_str());
			}
			RemoveDirectoryW(pluginDirectory.c_str());
			DeleteFileW(OptionalRendererLayout::Join(retiredDirectory,
				L"VideoProcessorVPRenderer.dll").c_str());
			for (const wchar_t* dependency : OptionalRendererLayout::PrivateDependencies())
			{
				std::wstring retiredDependency(dependency);
				if (retiredDependency == L"libplacebo-388.dll")
					retiredDependency = L"libplacebo-360.dll";
				DeleteFileW(OptionalRendererLayout::Join(retiredDirectory,
					retiredDependency.c_str()).c_str());
			}
			RemoveDirectoryW(retiredDirectory.c_str());
			RemoveDirectoryW(root.c_str());
		}
	};
}
