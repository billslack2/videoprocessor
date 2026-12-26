#pragma once

#include <IRenderer.h>
#include <PlaybackCounters.h>
static constexpr const char* VP_PLAYBACK_COUNTERS_EXPORT = "VideoProcessorGetPlaybackCountersV1";
// Optional. During startup qualification only the mode is usable (totalMs=0).
static constexpr const char* VP_OBSERVED_PRESENTATION_EXPORT = "VideoProcessorGetObservedPresentationV1";
static constexpr const char* VP_OBSERVED_PRESENTATION_V3_EXPORT = "VideoProcessorGetObservedPresentationV3";
using GetObservedPresentationV3Fn = bool (__cdecl *)(const IVideoRenderer*, ObservedPresentationV3*);
static constexpr const char* VP_OBSERVED_PRESENTATION_V2_EXPORT = "VideoProcessorGetObservedPresentationV2";
using GetObservedPresentationV2Fn = bool (__cdecl *)(const IVideoRenderer*, ObservedPresentationV2*);
static constexpr const char* VP_OBSERVED_DELAY_EXPORT = "VideoProcessorGetObservedDelayV1";
// Optional. Older plugins continue to restore on every retirement.
static constexpr const char* VP_REFRESH_HANDOFF_EXPORT = "VideoProcessorRefreshHandoffV1";
// Append only. An older V1 implementation declines an unknown operation.
enum class RefreshHandoffOp : uint32_t { Prepare, Pending, Transfer, PrepareFixed };
using RefreshHandoffFn = bool (__cdecl *)(IVideoRenderer*, RefreshHandoffOp, IVideoRenderer*);
static constexpr const char* VP_QUERY_FULLSCREEN_QUEUE_EXPORT = "VideoProcessorQueryFullscreenQueueV1";
using QueryFullscreenQueueFn = bool (__cdecl *)(const IVideoRenderer*, double*, bool*);
using GetObservedDelayFn = bool (__cdecl *)(const IVideoRenderer*, ObservedVideoDelayV1*);
static constexpr const char* VP_ESTIMATED_DELAY_EXPORT = "VideoProcessorGetEstimatedDelayV1";
using GetEstimatedDelayFn = bool (__cdecl *)(const IVideoRenderer*, double*, double*);
using GetPlaybackCountersFn = bool (__cdecl *)(const IVideoRenderer*, PlaybackCountersV1*);
// V5 is the first shipped display-counter interface. Versions 1-4 were local trials.
static constexpr const char* VP_DISPLAY_COUNTERS_V5_EXPORT = "VideoProcessorGetDisplayCountersV5";
using GetDisplayCountersV5Fn = bool (__cdecl *)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV2*);
static constexpr const char* VP_DISPLAY_COUNTERS_V6_EXPORT = "VideoProcessorGetDisplayCountersV6";
using GetDisplayCountersV6Fn = bool (__cdecl *)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV3*);
static constexpr const char* VP_DISPLAY_COUNTERS_V7_EXPORT = "VideoProcessorGetDisplayCountersV7";
using GetDisplayCountersV7Fn = bool (__cdecl *)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV4*);
static constexpr const char* VP_DISPLAY_COUNTERS_V8_EXPORT = "VideoProcessorGetDisplayCountersV8";
using GetDisplayCountersV8Fn = bool (__cdecl *)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV5*);
static constexpr const char* VP_DISPLAY_COUNTERS_V9_EXPORT = "VideoProcessorGetDisplayCountersV9";
using GetDisplayCountersV9Fn = bool (__cdecl *)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV5*, DisplayCadenceV1*);
// Optional V10 reports the active FilmFI schedule without changing V5 headroom.
static constexpr const char* VP_DISPLAY_COUNTERS_V10_EXPORT = "VideoProcessorGetDisplayCountersV10";
using GetDisplayCountersV10Fn = bool (__cdecl *)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV5*, DisplayCadenceV1*, bool*);
#include <StartupPresentationReadiness.h>
#include <AnalysisDiagnosticTrace.h>
#include <ITimingClock.h>
#include <VideoConversionOverride.h>

#include <cstddef>
#include <cstdint>


// Increment whenever the factory signature or any shared interface vtable
// or shared snapshot layout changes. The executable and optional renderer DLL are deployed separately,
// so this is the fail-closed ABI boundary for a mismatched pair.
static constexpr uint32_t VP_LIBPLACEBO_PLUGIN_API_VERSION = 40; // Snapshot queue delay includes expectedMs.
inline bool IsCompatibleLibplaceboPluginApiVersion(uint32_t actual) noexcept
{
	return actual == VP_LIBPLACEBO_PLUGIN_API_VERSION;
}
static constexpr const char* VP_SCENE_CORRECTION_EXPORT = "VideoProcessorSceneCorrectionV1";
static constexpr const char* VP_LIBPLACEBO_FLAVOR_EXPORT = "VideoProcessorLibplaceboIsBeta";
static constexpr const char* VP_LIBPLACEBO_VERSION_EXPORT =
	"VideoProcessorLibplaceboGetApiVersion";
static constexpr const char* VP_LIBPLACEBO_CREATE_EXPORT =
	"VideoProcessorLibplaceboCreateRenderer";
static constexpr const char* VP_LIBPLACEBO_DESTROY_EXPORT =
	"VideoProcessorLibplaceboDestroyRenderer";

static constexpr const char* VP_LIBPLACEBO_ENHANCED_LOG_EXPORT = "VideoProcessorLibplaceboSetEnhancedLogging";
static constexpr const char* VP_LIBPLACEBO_LOG_OPTIONS_EXPORT = "VideoProcessorLibplaceboSetLogOptions";
using VideoProcessorLibplaceboSetLogOptionsFn = void (__cdecl *)(bool enabled, bool enhanced, bool counter);
using VideoProcessorLibplaceboSetEnhancedLoggingFn = void (__cdecl *)(bool);

using VideoProcessorLibplaceboLogSink = void (__cdecl *)(const char* message);
using VideoProcessorLibplaceboGetApiVersionFn = uint32_t (__cdecl *)();
using VideoProcessorLibplaceboCreateRendererFn = IVideoRenderer* (__cdecl *)(
	IRendererCallback* callback,
	uint32_t rendererGeneration,
	HWND videoHwnd,
	ITimingClock* timingClock,
	bool useFrameQueue,
	size_t frameQueueMaxSize,
	VideoConversionOverride videoConversionOverride,
	const char* rendererConfigPath,
	VideoProcessorLibplaceboLogSink logSink);
using VideoProcessorLibplaceboDestroyRendererFn = void (__cdecl *)(
	IVideoRenderer* renderer);

using ConfigureDolbyBodySinkFn = void (__cdecl*)(AnalysisDiagnosticTrace::DolbyBodySink);
static constexpr const char* VP_DOLBY_BODY_EXPORT = "VideoProcessorLibplaceboConfigureDolbyBodySink";
static constexpr const char* VP_LIBPLACEBO_DIAGNOSTIC_EXPORT = "VideoProcessorLibplaceboConfigureAnalysisDiagnosticSink";
using VideoProcessorLibplaceboConfigureDiagnosticFn = void (__cdecl *)(void*,
    AnalysisDiagnosticTrace::RecordSink, AnalysisDiagnosticTrace::FrameSink,
    AnalysisDiagnosticTrace::FrameCaptureActiveCallback);

// Optional V1 side-channel. Its absence preserves API-29 reveal behavior; it
// changes neither the factory nor any existing shared interface/snapshot.
static constexpr const char* VP_LIBPLACEBO_STARTUP_READINESS_EXPORT =
    "VideoProcessorLibplaceboGetStartupPresentationReadinessV1";
using VideoProcessorLibplaceboGetStartupReadinessFn = uint32_t (__cdecl *)(
    IVideoRenderer*, StartupPresentation::SnapshotV1*);

inline StartupPresentation::QueryStatus QueryOptionalStartupReadiness(
    VideoProcessorLibplaceboGetStartupReadinessFn query, IVideoRenderer* renderer,
    StartupPresentation::SnapshotV1& snapshot)
{
    snapshot = {};
    if (!query || !renderer) return StartupPresentation::QueryStatus::Unsupported;
    const auto status = static_cast<StartupPresentation::QueryStatus>(query(renderer, &snapshot));
    if (status == StartupPresentation::QueryStatus::Busy) return status;
    return status == StartupPresentation::QueryStatus::Available && StartupPresentation::Supported(snapshot)
        ? status : StartupPresentation::QueryStatus::Unsupported;
}
// Optional, outside the API version: the executable looks it up by name and
// shows no renderer HDR status when a plugin lacks it. The status checks its
// own layout through RendererHdrStatus::size.
static constexpr const char* VP_LIBPLACEBO_HDR_STATUS_EXPORT =
	"VideoProcessorLibplaceboGetHdrStatus";
using VideoProcessorLibplaceboGetHdrStatusFn = bool (__cdecl *)(
	const IVideoRenderer* renderer,
	RendererHdrStatus* status);
