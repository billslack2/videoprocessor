#include <pch.h>

#include "LibplaceboPluginVideoRenderer.h"
#include "LibplaceboRendererPluginApi.h"
#include "OptionalRendererLayout.h"

#include <ConfigFile.h>
#include <DebugLog.h>
#include <AnalysisDiagnosticHooks.h>

#include <stdexcept>
#include <string>


namespace
{
    std::atomic<unsigned> activeDiagnosticProducers{0};
	std::mutex loggingOptionsMutex;
    struct PluginLogging
    {
        VideoProcessorLibplaceboSetLogOptionsFn options = nullptr;
        VideoProcessorLibplaceboSetEnhancedLoggingFn legacy = nullptr;

        void Publish() const
        {
            if (options)
                options(DebugLog::IsLoggingRequested(), DebugLog::IsEnhancedLoggingEnabled(), DebugLog::AlwaysShowCounter());
            else if (legacy)
                legacy(DebugLog::IsEnhancedLoggingEnabled());
        }
    };
    PluginLogging logging[2]; // guarded by loggingOptionsMutex, one per loaded DLL

	struct PluginExports
	{
		HMODULE module = nullptr;
		VideoProcessorLibplaceboCreateRendererFn createRenderer = nullptr;
		VideoProcessorLibplaceboDestroyRendererFn destroyRenderer = nullptr;
		VideoProcessorLibplaceboGetStartupReadinessFn startupReadiness = nullptr;
		GetEstimatedDelayFn getEstimatedDelay = nullptr;
		GetPlaybackCountersFn getPlaybackCounters = nullptr;
		RefreshHandoffFn refreshHandoff = nullptr;
		QueryFullscreenQueueFn queryFullscreenQueue = nullptr;
		GetObservedDelayFn getObservedDelay = nullptr;
		GetObservedDelayFn getObservedPresentation = nullptr;
		GetObservedPresentationV3Fn getObservedPresentationV3 = nullptr;
		GetObservedPresentationV2Fn getObservedPresentationV2 = nullptr;
		GetDisplayCountersV5Fn getDisplayCountersV5 = nullptr;
		GetDisplayCountersV6Fn getDisplayCountersV6 = nullptr;
		GetDisplayCountersV7Fn getDisplayCountersV7 = nullptr;
		GetDisplayCountersV8Fn getDisplayCountersV8 = nullptr;
		GetDisplayCountersV9Fn getDisplayCountersV9 = nullptr;
		GetDisplayCountersV10Fn getDisplayCountersV10 = nullptr;
		VideoProcessorLibplaceboGetHdrStatusFn getHdrStatus = nullptr; // optional
	};

    void __cdecl ForwardAnalysisRecord(void* context,const AnalysisDiagnosticRecordV1* record) {
        if(record) static_cast<AnalysisDiagnosticTrace*>(context)->Submit(*record);
    }
    void __cdecl ForwardAnalysisFrame(void* context,const AnalysisDiagnosticFramePacketV1* frame) {
        if(frame) static_cast<AnalysisDiagnosticTrace*>(context)->SubmitFrame(*frame);
    }
    bool __cdecl AnalysisFramesActive(void* context) {
        return static_cast<AnalysisDiagnosticTrace*>(context)->IsFrameCaptureActive();
    }
    void TraceLifecycle(const char* text) {
        AnalysisDiagnosticRecordV1 r;r.kind=AnalysisDiagnosticRecordKindV1::Event;
        AnalysisTraceText(r.stage,"renderer-lifecycle");AnalysisTraceText(r.reason,text);
        AnalysisDiagnosticTrace::Instance().Submit(r);
    }
	void __cdecl ForwardPluginLog(const char* message)
	{
        if (message) {
            // These already-generated messages describe state resets, never pixels.
            if (strstr(message,"authority reset") || strstr(message,"look-ahead configured") ||
                strstr(message,"presentation target:") || strstr(message,"analysis contract:") ||
                strstr(message,"source generation")) TraceLifecycle(message);
            DebugLog::Log("%s", message);
        }
	}

	std::wstring ExecutableDirectory()
	{
		wchar_t executablePath[MAX_PATH] = {};
		const DWORD length = GetModuleFileNameW(nullptr, executablePath, MAX_PATH);
		if (length == 0 || length >= MAX_PATH)
			return std::wstring();

		std::wstring directory(executablePath, length);
		const size_t separator = directory.find_last_of(L"\\/");
		if (separator == std::wstring::npos)
			return std::wstring();
		directory.resize(separator);
		return directory;
	}

	PluginExports LoadPlugin(bool sceneCorrection)
	{
		PluginExports result;
		const std::wstring executableDirectory = ExecutableDirectory();
		if (executableDirectory.empty())
			return result;

		const std::wstring pluginPath =
			OptionalRendererLayout::PluginPath(executableDirectory, sceneCorrection);
		DebugLog::Log(
			"VP Renderer plugin probe: path=%ls",
			pluginPath.c_str());
		std::wstring missingPath;
		if (OptionalRendererLayout::FindMissingRuntimeFile(
			executableDirectory, missingPath, sceneCorrection))
		{
			DebugLog::Log(
				"VP Renderer plugin unavailable: missing required file path=%ls",
				missingPath.c_str());
			return result;
		}

		result.module = LoadLibraryExW(
			pluginPath.c_str(),
			nullptr,
			LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (!result.module)
		{
			DebugLog::Log(
				"Optional VP Renderer plugin could not be loaded: error=%lu",
				GetLastError());
			return PluginExports{};
		}

		const auto getApiVersion = reinterpret_cast<VideoProcessorLibplaceboGetApiVersionFn>(
			GetProcAddress(result.module, VP_LIBPLACEBO_VERSION_EXPORT));
		result.createRenderer = reinterpret_cast<VideoProcessorLibplaceboCreateRendererFn>(
			GetProcAddress(result.module, VP_LIBPLACEBO_CREATE_EXPORT));
		result.destroyRenderer = reinterpret_cast<VideoProcessorLibplaceboDestroyRendererFn>(
			GetProcAddress(result.module, VP_LIBPLACEBO_DESTROY_EXPORT));
		if (!getApiVersion || !result.createRenderer || !result.destroyRenderer)
		{
			DebugLog::Log(
				"Optional libplacebo renderer plugin is missing required exports");
			FreeLibrary(result.module);
			return PluginExports{};
		}

        const auto marker = reinterpret_cast<bool (__cdecl*)()>(
            GetProcAddress(result.module, VP_SCENE_CORRECTION_EXPORT));
        if (sceneCorrection ? (!marker || !marker()) : marker != nullptr) {
            DebugLog::Log("VP Renderer scene correction variant mismatch: path=%ls", pluginPath.c_str());
            FreeLibrary(result.module);
            return PluginExports{};
        }
        const auto isBeta = reinterpret_cast<bool (__cdecl*)()>(
            GetProcAddress(result.module, VP_LIBPLACEBO_FLAVOR_EXPORT));
        if (!isBeta || !isBeta()) {
            DebugLog::Log("VP Renderer plugin flavor mismatch: path=%ls", pluginPath.c_str());
            FreeLibrary(result.module);
            return PluginExports{};
        }
        result.startupReadiness = reinterpret_cast<VideoProcessorLibplaceboGetStartupReadinessFn>(
            GetProcAddress(result.module, VP_LIBPLACEBO_STARTUP_READINESS_EXPORT));
        const uint32_t apiVersion = getApiVersion();
		if (!IsCompatibleLibplaceboPluginApiVersion(apiVersion))
		{
			DebugLog::Log(
				"Optional libplacebo renderer plugin API mismatch: expected=%u actual=%u",
				VP_LIBPLACEBO_PLUGIN_API_VERSION,
				apiVersion);
			FreeLibrary(result.module);
			return PluginExports{};
		}
		result.getEstimatedDelay = reinterpret_cast<GetEstimatedDelayFn>(
			GetProcAddress(result.module, VP_ESTIMATED_DELAY_EXPORT));
		result.getPlaybackCounters = reinterpret_cast<GetPlaybackCountersFn>(
			GetProcAddress(result.module, VP_PLAYBACK_COUNTERS_EXPORT));
		result.refreshHandoff = reinterpret_cast<RefreshHandoffFn>(
			GetProcAddress(result.module, VP_REFRESH_HANDOFF_EXPORT));
		result.queryFullscreenQueue = reinterpret_cast<QueryFullscreenQueueFn>(
			GetProcAddress(result.module, VP_QUERY_FULLSCREEN_QUEUE_EXPORT));
		result.getObservedPresentationV3 = reinterpret_cast<GetObservedPresentationV3Fn>(
			GetProcAddress(result.module, VP_OBSERVED_PRESENTATION_V3_EXPORT));
		result.getObservedPresentationV2 = reinterpret_cast<GetObservedPresentationV2Fn>(
			GetProcAddress(result.module, VP_OBSERVED_PRESENTATION_V2_EXPORT));
		result.getObservedPresentation = reinterpret_cast<GetObservedDelayFn>(
			GetProcAddress(result.module, VP_OBSERVED_PRESENTATION_EXPORT));
		result.getObservedDelay = reinterpret_cast<GetObservedDelayFn>(
			GetProcAddress(result.module, VP_OBSERVED_DELAY_EXPORT));
		result.getDisplayCountersV5 = reinterpret_cast<GetDisplayCountersV5Fn>(
			GetProcAddress(result.module, VP_DISPLAY_COUNTERS_V5_EXPORT));
		result.getDisplayCountersV6 = reinterpret_cast<GetDisplayCountersV6Fn>(
			GetProcAddress(result.module, VP_DISPLAY_COUNTERS_V6_EXPORT));
		result.getDisplayCountersV7 = reinterpret_cast<GetDisplayCountersV7Fn>(
			GetProcAddress(result.module, VP_DISPLAY_COUNTERS_V7_EXPORT));
		result.getDisplayCountersV8 = reinterpret_cast<GetDisplayCountersV8Fn>(
			GetProcAddress(result.module, VP_DISPLAY_COUNTERS_V8_EXPORT));
		result.getDisplayCountersV9 = reinterpret_cast<GetDisplayCountersV9Fn>(
			GetProcAddress(result.module, VP_DISPLAY_COUNTERS_V9_EXPORT));
		result.getDisplayCountersV10 = reinterpret_cast<GetDisplayCountersV10Fn>(
			GetProcAddress(result.module, VP_DISPLAY_COUNTERS_V10_EXPORT));
		result.getHdrStatus = reinterpret_cast<VideoProcessorLibplaceboGetHdrStatusFn>(
			GetProcAddress(result.module, VP_LIBPLACEBO_HDR_STATUS_EXPORT));

        const auto diagnostics=reinterpret_cast<VideoProcessorLibplaceboConfigureDiagnosticFn>(
            GetProcAddress(result.module,VP_LIBPLACEBO_DIAGNOSTIC_EXPORT));
        if (!diagnostics) {
            DebugLog::Log("VP Renderer missing required analysis diagnostic export");
            FreeLibrary(result.module);return PluginExports{};
        }
        // The renderer DLL has its own logger and forwards messages to the host.
        {
            std::lock_guard<std::mutex> lock(loggingOptionsMutex);
            auto& sink = logging[sceneCorrection ? 1 : 0];
            sink.options = reinterpret_cast<VideoProcessorLibplaceboSetLogOptionsFn>(
                GetProcAddress(result.module, VP_LIBPLACEBO_LOG_OPTIONS_EXPORT));
            sink.legacy = reinterpret_cast<VideoProcessorLibplaceboSetEnhancedLoggingFn>(
                GetProcAddress(result.module, VP_LIBPLACEBO_ENHANCED_LOG_EXPORT));
            sink.Publish();
        }
        auto& recorder=AnalysisDiagnosticTrace::Instance();
        const auto configureDolby = reinterpret_cast<ConfigureDolbyBodySinkFn>(
            GetProcAddress(result.module, VP_DOLBY_BODY_EXPORT));
        if (configureDolby)
            configureDolby([](uint64_t frame, const uint8_t* body, size_t size) {
                AnalysisDiagnosticTrace::Instance().TrySampleDolbyBody(frame, body, size);
            });
        diagnostics(&recorder,ForwardAnalysisRecord,ForwardAnalysisFrame,AnalysisFramesActive);

		DebugLog::Log(
			"Optional VP Renderer plugin loaded: API=%u path=%ls",
			apiVersion,
			pluginPath.c_str());
		return result;
	}

	const PluginExports& GetPlugin(bool sceneCorrection = false)
	{
		// Keep the validated current plugin loaded for the process lifetime.
		// Renderer objects and callbacks may remain active until shutdown.
		if (sceneCorrection)
        {
            static const PluginExports scene = LoadPlugin(true);
            return scene;
        }
        static const PluginExports plugin = LoadPlugin(false);
		return plugin;
	}
}


void LibplaceboPluginVideoRenderer::RefreshLoggingOptions()
{
	std::lock_guard<std::mutex> lock(loggingOptionsMutex);
	for (const auto& sink : logging) sink.Publish();
}

bool LibplaceboPluginVideoRenderer::IsAvailable()
{
	return GetPlugin().module != nullptr;
}


LibplaceboPluginVideoRenderer::LibplaceboPluginVideoRenderer(
	IRendererCallback& callback,
	uint32_t rendererGeneration,
	HWND videoHwnd,
	ITimingClock* timingClock,
	bool useFrameQueue,
	size_t frameQueueMaxSize,
	VideoConversionOverride videoConversionOverride,
	bool sceneCorrection)
{
	const PluginExports& plugin = GetPlugin(sceneCorrection);
	if (!plugin.module)
		throw std::runtime_error(sceneCorrection
            ? "Scene correction is unavailable. Check the VP Renderer and scene observer files or disable Scene detection."
            : "optional libplacebo renderer plugin is unavailable");
    DebugLog::Log("VP Renderer selected: scene_correction=%d", static_cast<int>(sceneCorrection));

	ConfigFile rendererConfig;
	std::string rendererConfigPath;
	if (rendererConfig.Load(ConfigFile::RENDERER_FILENAME))
		rendererConfigPath = rendererConfig.GetLoadedPath();
	else if (!rendererConfig.GetWarnings().empty())
		throw std::runtime_error(rendererConfig.GetWarnings().front());

	TraceLifecycle("renderer-create; detector state will initialize");
	m_renderer = plugin.createRenderer(
		&callback,
		rendererGeneration,
		videoHwnd,
		timingClock,
		useFrameQueue,
		frameQueueMaxSize,
		videoConversionOverride,
		rendererConfigPath.c_str(),
		ForwardPluginLog);
	if (!m_renderer)
		throw std::runtime_error("optional libplacebo renderer plugin failed to create a renderer");
	m_destroyRenderer = plugin.destroyRenderer;
	m_startupReadiness = plugin.startupReadiness;
	m_getEstimatedDelay = plugin.getEstimatedDelay;
	m_getPlaybackCounters = plugin.getPlaybackCounters;
	m_refreshHandoff = plugin.refreshHandoff;
	m_scenePlugin = sceneCorrection;
	m_queryFullscreenQueue = plugin.queryFullscreenQueue;
	m_getObservedDelay = plugin.getObservedDelay;
	m_getObservedPresentation = plugin.getObservedPresentation;
	m_getObservedPresentationV3 = plugin.getObservedPresentationV3;
	m_getObservedPresentationV2 = plugin.getObservedPresentationV2;
	m_getDisplayCountersV5 = plugin.getDisplayCountersV5;
	m_getDisplayCountersV6 = plugin.getDisplayCountersV6;
	m_getDisplayCountersV7 = plugin.getDisplayCountersV7;
	m_getDisplayCountersV8 = plugin.getDisplayCountersV8;
	m_getDisplayCountersV9 = plugin.getDisplayCountersV9;
	m_getDisplayCountersV10 = plugin.getDisplayCountersV10;
	m_getHdrStatus = plugin.getHdrStatus;
    activeDiagnosticProducers.fetch_add(1, std::memory_order_relaxed);
    AnalysisDiagnosticTrace::Instance().SetProducerAvailable(true,true);
}


LibplaceboPluginVideoRenderer::~LibplaceboPluginVideoRenderer()
{
    TraceLifecycle("renderer-destroy; detector and worker state will be discarded; trace retained");
	if (m_renderer && m_destroyRenderer)
		m_destroyRenderer(m_renderer);
	m_renderer = nullptr;
    if (activeDiagnosticProducers.fetch_sub(1, std::memory_order_relaxed) == 1)
        AnalysisDiagnosticTrace::Instance().SetProducerAvailable(false,false);
}


size_t LibplaceboPluginVideoRenderer::GetConvertedQueueSize()
{
	return m_renderer->GetConvertedQueueSize();
}


bool LibplaceboPluginVideoRenderer::OnVideoState(VideoStateComPtr& videoState)
{
	return m_renderer->OnVideoState(videoState);
}


bool LibplaceboPluginVideoRenderer::SupportsDynamicVideoState() const
{
	return m_renderer->SupportsDynamicVideoState();
}


void LibplaceboPluginVideoRenderer::OnVideoFrame(VideoFrame& videoFrame)
{
	m_renderer->OnVideoFrame(videoFrame);
}


bool LibplaceboPluginVideoRenderer::HasPresentedLiveFrame() const
{
	return m_renderer->HasPresentedLiveFrame();
}


const char* LibplaceboPluginVideoRenderer::PresentedLiveFrameEvidence() const
{
	return m_renderer->PresentedLiveFrameEvidence();
}


StartupPresentation::QueryStatus LibplaceboPluginVideoRenderer::GetStartupPresentationReadiness(
    StartupPresentation::SnapshotV1& snapshot) const
{
    return QueryOptionalStartupReadiness(m_startupReadiness, m_renderer, snapshot);
}


HRESULT LibplaceboPluginVideoRenderer::OnWindowsEvent(LONG_PTR param1, LONG_PTR param2)
{
	return m_renderer->OnWindowsEvent(param1, param2);
}


void LibplaceboPluginVideoRenderer::Build()
{
	m_renderer->Build();
}


void LibplaceboPluginVideoRenderer::Start()
{
	m_renderer->Start();
}


void LibplaceboPluginVideoRenderer::Stop()
{
	m_renderer->Stop();
}


void LibplaceboPluginVideoRenderer::StopWithIngressDrain(
	const std::function<void()>& drainAfterGraphStop)
{
	m_renderer->StopWithIngressDrain(drainAfterGraphStop);
}


bool LibplaceboPluginVideoRenderer::PrepareRefreshHandoff(bool sceneCorrection)
{
	return m_scenePlugin == sceneCorrection && m_refreshHandoff &&
		m_refreshHandoff(m_renderer, RefreshHandoffOp::Prepare, nullptr);
}

bool LibplaceboPluginVideoRenderer::PrepareFixedRefreshHandoff(bool sceneCorrection)
{
	return m_scenePlugin == sceneCorrection && m_refreshHandoff &&
		m_refreshHandoff(m_renderer, RefreshHandoffOp::PrepareFixed, nullptr);
}

bool LibplaceboPluginVideoRenderer::HasRefreshHandoff() const
{
	return m_refreshHandoff && m_refreshHandoff(m_renderer, RefreshHandoffOp::Pending, nullptr);
}

bool LibplaceboPluginVideoRenderer::TransferRefreshTo(LibplaceboPluginVideoRenderer& successor)
{
	// A token allocated by the scene DLL must never be consumed by the normal DLL.
	return m_refreshHandoff && m_refreshHandoff == successor.m_refreshHandoff &&
		m_refreshHandoff(m_renderer, RefreshHandoffOp::Transfer, successor.m_renderer);
}

void LibplaceboPluginVideoRenderer::Retire() noexcept
{
	if (m_renderer)
		m_renderer->Retire();
}


bool LibplaceboPluginVideoRenderer::RetirementSucceeded() const
{
	return !m_renderer || m_renderer->RetirementSucceeded();
}


bool LibplaceboPluginVideoRenderer::FinalizeRetirementForShutdown() noexcept
{
	return m_renderer && m_renderer->FinalizeRetirementForShutdown();
}


void LibplaceboPluginVideoRenderer::Reset()
{
	m_renderer->Reset();
}


void LibplaceboPluginVideoRenderer::ResetLiveQueue()
{
	m_renderer->ResetLiveQueue();
}


bool LibplaceboPluginVideoRenderer::SetPreviewSuspended(bool suspended)
{
	return m_renderer->SetPreviewSuspended(suspended);
}


void LibplaceboPluginVideoRenderer::OnSize()
{
	m_renderer->OnSize();
}


void LibplaceboPluginVideoRenderer::OnPaint()
{
	m_renderer->OnPaint();
}


void LibplaceboPluginVideoRenderer::OnDisplayChange()
{
	m_renderer->OnDisplayChange();
}

bool LibplaceboPluginVideoRenderer::SupportsNativeStatsOverlay() const
{
	return m_renderer && m_renderer->SupportsNativeStatsOverlay();
}

bool LibplaceboPluginVideoRenderer::SetNativeStatsOverlay(
	const uint8_t* pixels, size_t byteCount, int width, int height, int stride)
{
	return m_renderer && m_renderer->SetNativeStatsOverlay(
		pixels, byteCount, width, height, stride);
}

bool LibplaceboPluginVideoRenderer::SetNativeSweepOverlay(
	const uint8_t* pixels, size_t byteCount, int width, int height, int stride)
{
	return m_renderer && m_renderer->SetNativeSweepOverlay(
		pixels, byteCount, width, height, stride);
}

bool LibplaceboPluginVideoRenderer::SetNativeProfileOverlay(
	const uint8_t* pixels, size_t byteCount, int width, int height, int stride)
{
	return m_renderer && m_renderer->SetNativeProfileOverlay(
		pixels, byteCount, width, height, stride);
}


void LibplaceboPluginVideoRenderer::SetFrameQueueMaxSize(size_t size)
{
	m_renderer->SetFrameQueueMaxSize(size);
}

void LibplaceboPluginVideoRenderer::SetQueueFramePolicy(
	size_t startupPrerollFrames, size_t steadyReserveFrames,
	bool hasSteadyReserveFrames)
{
	m_renderer->SetQueueFramePolicy(startupPrerollFrames,
		steadyReserveFrames, hasSteadyReserveFrames);
}


void LibplaceboPluginVideoRenderer::SetActivePictureLookaheadFrames(
	size_t frames)
{
	m_renderer->SetActivePictureLookaheadFrames(frames);
}


void LibplaceboPluginVideoRenderer::SetSceneAwareTimingCorrection(bool enabled)
{
	m_renderer->SetSceneAwareTimingCorrection(enabled);
}

uint64_t LibplaceboPluginVideoRenderer::SceneAwareCorrectionDropCount() const
{
	return m_renderer->SceneAwareCorrectionDropCount();
}

uint64_t LibplaceboPluginVideoRenderer::SceneAwareCorrectionRepeatCount() const
{
	return m_renderer->SceneAwareCorrectionRepeatCount();
}

uint64_t LibplaceboPluginVideoRenderer::SceneAwareDetectedCount() const
{
	return m_renderer->SceneAwareDetectedCount();
}

bool LibplaceboPluginVideoRenderer::GetSceneDetectionStatus(
	CString& status) const
{
	return m_renderer->GetSceneDetectionStatus(status);
}

bool LibplaceboPluginVideoRenderer::GetSceneTimingPrediction(
	double& secondsUntilCorrection, double& secondsUntilPlan,
	int& action, bool& planned) const
{
	return m_renderer->GetSceneTimingPrediction(
		secondsUntilCorrection, secondsUntilPlan, action, planned);
}

bool LibplaceboPluginVideoRenderer::GetSceneTimingLastCorrection(
	int& action, double& secondsFromDeadline, uint64_t& correctionTick) const
{
	return m_renderer->GetSceneTimingLastCorrection(
		action, secondsFromDeadline, correctionTick);
}

bool LibplaceboPluginVideoRenderer::SceneTimingRatesCompatible() const
{
	return m_renderer->SceneTimingRatesCompatible();
}

bool LibplaceboPluginVideoRenderer::GetSceneTimingStatus(CString& status) const
{
	return m_renderer->GetSceneTimingStatus(status);
}

bool LibplaceboPluginVideoRenderer::GetSceneTimingDueStatus(
	int& action, CString& reason) const
{
	return m_renderer->GetSceneTimingDueStatus(action, reason);
}


bool LibplaceboPluginVideoRenderer::SelectDisplayRule(
	const CString& ruleName,
	CString& activeRule,
	bool& rendererRestartRequired)
{
	return m_renderer->SelectDisplayRule(ruleName, activeRule,
		rendererRestartRequired);
}


bool LibplaceboPluginVideoRenderer::SelectShaderRule(
	const CString& ruleName,
	CString& activeRule,
	bool& rendererRestartRequired)
{
	return m_renderer->SelectShaderRule(ruleName, activeRule,
		rendererRestartRequired);
}


bool LibplaceboPluginVideoRenderer::SelectShaderProfiles(
	const std::vector<std::string>& profileSections,
	CString& activeState,
	bool& rendererRestartRequired)
{
	return m_renderer->SelectShaderProfiles(profileSections, activeState,
		rendererRestartRequired);
}


bool LibplaceboPluginVideoRenderer::GetRenderStallStatus(
	CString& status) const
{
	return m_renderer->GetRenderStallStatus(status);
}


bool LibplaceboPluginVideoRenderer::RefreshShaderRule(
	CString& activeRule,
	bool& rendererRestartRequired)
{
	return m_renderer->RefreshShaderRule(activeRule,
		rendererRestartRequired);
}


std::vector<CString>
LibplaceboPluginVideoRenderer::ActiveShaders() const
{
	return m_renderer->ActiveShaders();
}


bool LibplaceboPluginVideoRenderer::GetActiveShaderSections(
	std::vector<CString>& sections) const
{
	return m_renderer->GetActiveShaderSections(sections);
}


CString LibplaceboPluginVideoRenderer::ActiveShaderRule() const
{
	return m_renderer->ActiveShaderRule();
}


void LibplaceboPluginVideoRenderer::RequestCalibrationLutReload()
{
    if (m_renderer) m_renderer->RequestCalibrationLutReload();
}

bool LibplaceboPluginVideoRenderer::ApplyApplicationState(
	const UnifiedProfileRuntime::Snapshot& snapshot,
	CString& activeState,
	bool& rendererRestartRequired,
	bool& liveResetRequired)
{
	return m_renderer->ApplyApplicationState(snapshot, activeState,
		rendererRestartRequired, liveResetRequired);
}


void LibplaceboPluginVideoRenderer::ResetSubtitlePreviewMode()
{
	if(m_renderer) m_renderer->ResetSubtitlePreviewMode();
}

bool LibplaceboPluginVideoRenderer::CycleSubtitlePreviewMode(
	SubtitlePreviewMode& mode)
{
	return m_renderer && m_renderer->CycleSubtitlePreviewMode(mode);
}

size_t LibplaceboPluginVideoRenderer::GetFrameQueueSize()
{
	return m_renderer->GetFrameQueueSize();
}


double LibplaceboPluginVideoRenderer::EntryLatencyMs() const
{
	return m_renderer->EntryLatencyMs();
}


double LibplaceboPluginVideoRenderer::ExitLatencyMs() const
{
	return m_renderer->ExitLatencyMs();
}


uint64_t LibplaceboPluginVideoRenderer::DroppedFrameCount() const
{
	return m_renderer->DroppedFrameCount();
}


bool LibplaceboPluginVideoRenderer::GetRenderLoad(RendererRenderLoad& load) const
{
	return m_renderer->GetRenderLoad(load);
}


bool LibplaceboPluginVideoRenderer::GetEstimatedPresentationDelay(double& leadMs, double& totalMs) const
{
	return m_getEstimatedDelay && m_getEstimatedDelay(m_renderer, &leadMs, &totalMs);
}

bool LibplaceboPluginVideoRenderer::GetPlaybackCounters(PlaybackCountersV1& counts) const
{
    counts = {};
    return m_getPlaybackCounters && m_getPlaybackCounters(m_renderer, &counts);
}

bool LibplaceboPluginVideoRenderer::QueryFullscreenQueue(double& totalMs, bool& reprime) const
{
	return m_queryFullscreenQueue && m_queryFullscreenQueue(m_renderer, &totalMs, &reprime);
}

bool LibplaceboPluginVideoRenderer::GetObservedPresentation(ObservedPresentationV3& sample) const
{
	sample = {};
	if (m_getObservedPresentationV3) return m_getObservedPresentationV3(m_renderer, &sample);
	if (m_getObservedPresentationV2) return m_getObservedPresentationV2(m_renderer, &sample);
	return m_getObservedPresentation ? m_getObservedPresentation(m_renderer, &sample)
		: GetObservedVideoDelay(sample);
}

bool LibplaceboPluginVideoRenderer::GetObservedVideoDelay(ObservedVideoDelayV1& delay) const
{
	return m_getObservedDelay && m_getObservedDelay(m_renderer, &delay);
}

bool LibplaceboPluginVideoRenderer::GetDisplayCounters(DisplayCountersV2& counts, bool reset, bool liveStart,
    PresentationHeadroomV5* headroom, DisplayCadenceV1* cadence, bool* filmFiActive) const
{
    counts = {};
    if (headroom) *headroom = {};
    if (cadence) *cadence = {};
    if (filmFiActive) *filmFiActive = false;
    if (m_getDisplayCountersV10)
        return m_getDisplayCountersV10(m_renderer, &counts, reset, liveStart, headroom, cadence, filmFiActive);
    if (m_getDisplayCountersV9)
        return m_getDisplayCountersV9(m_renderer, &counts, reset, liveStart, headroom, cadence);
    if (m_getDisplayCountersV8)
        return m_getDisplayCountersV8(m_renderer, &counts, reset, liveStart, headroom);
    // Older DLLs write only their base subobject. Keep the extra fields cleared.
    if (m_getDisplayCountersV7)
        return m_getDisplayCountersV7(m_renderer, &counts, reset, liveStart, headroom);
    if (m_getDisplayCountersV6)
        return m_getDisplayCountersV6(m_renderer, &counts, reset, liveStart, headroom);
    return m_getDisplayCountersV5 && m_getDisplayCountersV5(m_renderer, &counts, reset, liveStart, headroom);
}

bool LibplaceboPluginVideoRenderer::GetHdrStatus(RendererHdrStatus& status) const
{
	status = {};
	return m_getHdrStatus && m_getHdrStatus(m_renderer, &status) &&
        status.Supported();
}


void LibplaceboPluginVideoRenderer::SetRenderLoadDisplayRefreshRate(
	double refreshRateHz)
{
	m_renderer->SetRenderLoadDisplayRefreshRate(refreshRateHz);
}


bool LibplaceboPluginVideoRenderer::GetOutputModeInfo(CString& details) const
{
	return m_renderer->GetOutputModeInfo(details);
}

bool LibplaceboPluginVideoRenderer::GetOutputContractStatus(
	RendererOutputContract::Status& status) const
{
	return m_renderer->GetOutputContractStatus(status);
}

bool LibplaceboPluginVideoRenderer::RequestRenderedOutputCapture(
	CString& status)
{
	if (!m_renderer)
	{
		status = TEXT("VP Renderer is not active");
		return false;
	}
	return m_renderer->RequestRenderedOutputCapture(status);
}


bool LibplaceboPluginVideoRenderer::GetDisplayLutInfo(CString& details) const
{
	return m_renderer->GetDisplayLutInfo(details);
}

bool LibplaceboPluginVideoRenderer::GetDetectedPictureAspect(
	DetectedPictureAspect& result) const
{
	return m_renderer->GetDetectedPictureAspect(result);
}


bool LibplaceboPluginVideoRenderer::GetVideoIngressInfo(CString& details) const
{
	return m_renderer->GetVideoIngressInfo(details);
}

bool LibplaceboPluginVideoRenderer::GetPresentationTargetTiming(
	double& leadMs, double& captureToTargetMs) const
{
	return m_renderer->GetPresentationTargetTiming(leadMs,
		captureToTargetMs);
}

bool LibplaceboPluginVideoRenderer::GetPresentationTimingStatus(
	CString& status) const
{
	return m_renderer && m_renderer->GetPresentationTimingStatus(status);
}


bool LibplaceboPluginVideoRenderer::GetConversionPerformance(
	double& currentUs, double& avg10s, double& max10s) const
{
	return m_renderer->GetConversionPerformance(currentUs, avg10s, max10s);
}


bool LibplaceboPluginVideoRenderer::GetFrameRateAndPPM(
	double& measuredFps,
	int& ppmDeviation) const
{
	return m_renderer->GetFrameRateAndPPM(measuredFps, ppmDeviation);
}


bool LibplaceboPluginVideoRenderer::GetDolbyVisionLuminanceStatus(
	DolbyVisionLuminanceStatus& status) const
{
	status = {};
	return m_renderer && m_renderer->GetDolbyVisionLuminanceStatus(status);
}
