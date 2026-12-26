#include <pch.h>
#include <type_traits>

#include <ConfigFile.h>
#include "version.h"
#include <DebugLog.h>
#include <AnalysisDiagnosticHooks.h>
#include <vprenderer/LibplaceboRendererPluginApi.h>
#include <vprenderer/LibplaceboVideoRenderer.h>


extern "C" __declspec(dllexport) void __cdecl VideoProcessorLibplaceboSetLogOptions(bool enabled, bool enhanced, bool counter)
{
    DebugLog::SetEnhancedLoggingEnabled(enhanced);
    DebugLog::SetAlwaysShowCounter(counter);
    DebugLog::SetLoggingRequested(enabled);
}

extern "C" __declspec(dllexport) void __cdecl VideoProcessorLibplaceboSetEnhancedLogging(bool enabled)
{
    DebugLog::SetEnhancedLoggingEnabled(enabled);
}

extern "C" __declspec(dllexport) uint32_t __cdecl
VideoProcessorLibplaceboGetApiVersion()
{
	return VP_LIBPLACEBO_PLUGIN_API_VERSION;
}


extern "C" __declspec(dllexport) IVideoRenderer* __cdecl
VideoProcessorLibplaceboCreateRenderer(
	IRendererCallback* callback,
	uint32_t rendererGeneration,
	HWND videoHwnd,
	ITimingClock* timingClock,
	bool useFrameQueue,
	size_t frameQueueMaxSize,
	VideoConversionOverride videoConversionOverride,
	const char* rendererConfigPath,
	VideoProcessorLibplaceboLogSink logSink)
{
	DebugLog::SetExternalSink(logSink);
	DebugLog::Log("VP build identity: module=renderer commit=%ls branch=%ls dirty=%d build=%ls",
		VERSION_URL, VERSION_BRANCH, VERSION_DIRTY ? 1 : 0, VERSION_DESCRIBE);
	ConfigFile::SetRendererConfigurationPath(
		rendererConfigPath ? rendererConfigPath : "");
	if (!callback)
	{
		DebugLog::Log("libplacebo plugin factory rejected a null renderer callback");
		return nullptr;
	}

	try
	{
		return new LibplaceboVideoRenderer(
			*callback,
			rendererGeneration,
			videoHwnd,
			timingClock,
			useFrameQueue,
			frameQueueMaxSize,
			videoConversionOverride);
	}
	catch (const std::exception& e)
	{
		DebugLog::Log("libplacebo plugin factory failed: %s", e.what());
	}
	catch (...)
	{
		DebugLog::Log("libplacebo plugin factory failed: unknown exception");
	}
	return nullptr;
}


extern "C" __declspec(dllexport) void __cdecl
VideoProcessorLibplaceboDestroyRenderer(IVideoRenderer* renderer)
{
	delete renderer;
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorRefreshHandoffV1(IVideoRenderer* renderer, RefreshHandoffOp op, IVideoRenderer* successor)
{
    if (!renderer) return false;
    auto& vp = *static_cast<LibplaceboVideoRenderer*>(renderer);
    switch (op) {
    case RefreshHandoffOp::Prepare: vp.PrepareRefreshHandoff(); return true;
    case RefreshHandoffOp::PrepareFixed: return vp.PrepareFixedRefreshHandoff();
    case RefreshHandoffOp::Pending: return vp.HasRefreshHandoff();
    case RefreshHandoffOp::Transfer:
        return successor && vp.TransferRefreshTo(*static_cast<LibplaceboVideoRenderer*>(successor));
    }
    return false;
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorQueryFullscreenQueueV1(const IVideoRenderer* renderer, double* totalMs, bool* reprime)
{
    return renderer && totalMs && reprime &&
        static_cast<const LibplaceboVideoRenderer*>(renderer)->QueryFullscreenQueue(*totalMs, *reprime);
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetObservedPresentationV3(const IVideoRenderer* renderer, ObservedPresentationV3* sample)
{
    if (!renderer || !sample) return false;
    // The UI polls this export. Log after the nonblocking read has released
    // its locks. Scene decisions and startup never log on a failed poll.
    const char* failure=nullptr;
    const bool ok=static_cast<const LibplaceboVideoRenderer*>(renderer)->GetObservedVideoDelay(
        *sample,true,sample,sample,&failure);
    // A sustained unavailable state should log once, not once per UI poll.
    static thread_local const char* previousFailure=nullptr;
    if (!ok && failure!=previousFailure)
        DebugLog::Log("OSD presentation read: result=missed reason=%s",failure);
    previousFailure=ok ? nullptr : failure;
    return ok;
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetObservedPresentationV2(const IVideoRenderer* renderer, ObservedPresentationV2* sample)
{
    return renderer && sample &&
        static_cast<const LibplaceboVideoRenderer*>(renderer)->GetObservedVideoDelay(*sample, true, sample);
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetObservedPresentationV1(const IVideoRenderer* renderer, ObservedVideoDelayV1* sample)
{
    return renderer && sample &&
        static_cast<const LibplaceboVideoRenderer*>(renderer)->GetObservedVideoDelay(*sample, true);
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetObservedDelayV1(const IVideoRenderer* renderer, ObservedVideoDelayV1* delay)
{
    return renderer && delay &&
        static_cast<const LibplaceboVideoRenderer*>(renderer)->GetObservedVideoDelay(*delay);
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetEstimatedDelayV1(const IVideoRenderer* renderer, double* leadMs, double* totalMs)
{
	return renderer && leadMs && totalMs &&
		static_cast<const LibplaceboVideoRenderer*>(renderer)->GetEstimatedPresentationDelay(*leadMs, *totalMs);
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetPlaybackCountersV1(const IVideoRenderer* renderer, PlaybackCountersV1* counts)
{
    return renderer && counts &&
        static_cast<const LibplaceboVideoRenderer*>(renderer)->GetPlaybackCounters(*counts);
}

// Legacy callers allocate exactly their declared type. Copy only its base
// subobject, and only after the full snapshot succeeded.
template<class Headroom>
static bool GetDisplayCountersPrefix(const IVideoRenderer* renderer, DisplayCountersV2* counts, bool reset,
    bool liveStart, Headroom* headroom)
{
    PresentationHeadroomV5 sample{};
    if (!renderer || !counts ||
        !static_cast<const LibplaceboVideoRenderer*>(renderer)->GetDisplayCounters(
            *counts, reset, liveStart, headroom ? &sample : nullptr)) return false;
    if (headroom) *headroom = static_cast<const Headroom&>(sample);
    return true;
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetDisplayCountersV5(const IVideoRenderer* renderer, DisplayCountersV2* counts, bool reset,
    bool liveStart, PresentationHeadroomV2* headroom)
{
    return GetDisplayCountersPrefix(renderer, counts, reset, liveStart, headroom);
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetDisplayCountersV6(const IVideoRenderer* renderer, DisplayCountersV2* counts, bool reset,
    bool liveStart, PresentationHeadroomV3* headroom)
{
    return GetDisplayCountersPrefix(renderer, counts, reset, liveStart, headroom);
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetDisplayCountersV7(const IVideoRenderer* renderer, DisplayCountersV2* counts, bool reset,
    bool liveStart, PresentationHeadroomV4* headroom)
{
    return GetDisplayCountersPrefix(renderer, counts, reset, liveStart, headroom);
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetDisplayCountersV8(const IVideoRenderer* renderer, DisplayCountersV2* counts, bool reset,
    bool liveStart, PresentationHeadroomV5* headroom)
{
    return renderer && counts &&
        static_cast<const LibplaceboVideoRenderer*>(renderer)->GetDisplayCounters(*counts, reset, liveStart, headroom);
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetDisplayCountersV9(const IVideoRenderer* renderer, DisplayCountersV2* counts, bool reset,
    bool liveStart, PresentationHeadroomV5* headroom, DisplayCadenceV1* cadence)
{
    return renderer && counts &&
        static_cast<const LibplaceboVideoRenderer*>(renderer)->GetDisplayCounters(*counts, reset, liveStart, headroom, cadence);
}

extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorGetDisplayCountersV10(const IVideoRenderer* renderer, DisplayCountersV2* counts, bool reset,
    bool liveStart, PresentationHeadroomV5* headroom, DisplayCadenceV1* cadence, bool* filmFiActive)
{
    return renderer && counts &&
        static_cast<const LibplaceboVideoRenderer*>(renderer)->GetDisplayCounters(
            *counts, reset, liveStart, headroom, cadence, filmFiActive);
}

static_assert(std::is_same_v<decltype(&VideoProcessorGetDisplayCountersV10), GetDisplayCountersV10Fn>);
static_assert(std::is_same_v<decltype(&VideoProcessorGetDisplayCountersV5), GetDisplayCountersV5Fn>);
static_assert(std::is_same_v<decltype(&VideoProcessorGetDisplayCountersV6), GetDisplayCountersV6Fn>);
static_assert(std::is_same_v<decltype(&VideoProcessorGetDisplayCountersV7), GetDisplayCountersV7Fn>);
static_assert(std::is_same_v<decltype(&VideoProcessorGetDisplayCountersV8), GetDisplayCountersV8Fn>);
static_assert(std::is_same_v<decltype(&VideoProcessorGetDisplayCountersV9), GetDisplayCountersV9Fn>);

// Every renderer this plugin creates is a LibplaceboVideoRenderer.
extern "C" __declspec(dllexport) bool __cdecl
VideoProcessorLibplaceboGetHdrStatus(
	const IVideoRenderer* renderer,
	RendererHdrStatus* status)
{
	if (!renderer || !status || !status->Supported())
		return false;
	return static_cast<const LibplaceboVideoRenderer*>(renderer)->GetHdrStatus(*status);
}

#if defined(VP_SCENE_CORRECTION)
extern "C" __declspec(dllexport) bool __cdecl VideoProcessorSceneCorrectionV1()
{
    return true;
}
#endif

extern "C" __declspec(dllexport) bool __cdecl VideoProcessorLibplaceboIsBeta()
{
#if defined(VP_LIBPLACEBO_BETA)
    return true;
#else
    return false;
#endif
}

extern "C" __declspec(dllexport) void __cdecl
VideoProcessorLibplaceboConfigureDolbyBodySink(AnalysisDiagnosticTrace::DolbyBodySink sink)
{
    AnalysisDiagnosticTrace::SetDolbyBodySink(sink);
}

extern "C" __declspec(dllexport) void __cdecl
VideoProcessorLibplaceboConfigureAnalysisDiagnosticSink(void* context,
    AnalysisDiagnosticTrace::RecordSink records, AnalysisDiagnosticTrace::FrameSink frames,
    AnalysisDiagnosticTrace::FrameCaptureActiveCallback active)
{
    InitializeAnalysisTraceOwnerPool();
    AnalysisDiagnosticTrace::SetExternalSinks(context,records,frames,active);
}

extern "C" __declspec(dllexport) uint32_t __cdecl
VideoProcessorLibplaceboGetStartupPresentationReadinessV1(
    IVideoRenderer* renderer, StartupPresentation::SnapshotV1* snapshot)
{
    using namespace StartupPresentation;
    if (!renderer || !snapshot || !Supported(*snapshot))
        return static_cast<uint32_t>(QueryStatus::Unsupported);
    auto* vp = dynamic_cast<LibplaceboVideoRenderer*>(renderer);
    if (!vp) return static_cast<uint32_t>(QueryStatus::Unsupported);
    SnapshotV1 current;
    if (!vp->GetStartupPresentationReadiness(current))
        return static_cast<uint32_t>(QueryStatus::Busy);
    *snapshot = current;
    return static_cast<uint32_t>(QueryStatus::Available);
}
