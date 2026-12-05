/*
 * Copyright(C) 2021 Dennis Fleurbaaij <mail@dennisfleurbaaij.com>
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 3.
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License along with this program. If not, see < https://www.gnu.org/licenses/>.
 */

#pragma once

#include <SubtitlePreviewMode.h>
#include <DolbyVisionLuminanceStatus.h>


#include <VideoFrame.h>
#include <VideoState.h>
#include <RendererLiveness.h>
#include <AspectRatioOsd.h>
#include <RendererResetRequest.h>
#include <RendererOutputContractStatus.h>
#include <SubtitleRepositionMode.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace UnifiedProfileRuntime
{
	struct Snapshot;
}


enum RendererState
{
	RENDERSTATE_READY,
	RENDERSTATE_RENDERING,
	RENDERSTATE_STOPPED,

	// States which will not be sent by the card but which can be used
	// by clients when they are expecting a callback for example
	RENDERSTATE_UNKNOWN,
	RENDERSTATE_STOPPING,
	RENDERSTATE_STARTING,
	RENDERSTATE_FAILED
};


const TCHAR* ToString(const RendererState rendererState);


// HDR luminance for the picture being tone mapped, in nits. The static and
// scene values are what the frame handed to pl_render_image carries, so they
// follow any LLDV substitution or Dolby Vision metadata without knowing about
// either. The detected values are libplacebo's own peak detection
// (pl_renderer_get_hdr_metadata). When the frame carries its own scene
// peak/average, libplacebo tone maps from those; the stable renderer's
// libplacebo then stops measuring, the beta renderer's keeps measuring.
struct RendererHdrStatus
{
	// Crosses the plugin boundary through an optional export rather than the
	// renderer interface, so it carries its own layout check.
	uint32_t size = sizeof(RendererHdrStatus);
	uint32_t version = 1;
	bool hdr = false;            // the frame's transfer is HDR
	bool dolbyVision = false;    // the frame carries Dolby Vision metadata
	double maxCll = 0.0;
	double maxFall = 0.0;
	double masteringMin = 0.0;
	double masteringMax = 0.0;
	bool sceneValid = false;     // the frame carries its own scene peak/average
	double scenePeakNits = 0.0;
	double sceneAvgNits = 0.0;
	bool peakDetectionEnabled = false;
	bool detectedValid = false;
	double detectedPeakNits = 0.0;
	double detectedAvgNits = 0.0;       // PQ average of Y: what places the knee
	// Linear average of maxRGB (libplacebo's scene_avg, the HDR10 FALL
	// definition), smoothed like the peak. Zero when the renderer's libplacebo
	// does not report it, as the stable renderer's 7.360.1 does not.
	double detectedLinearAvgNits = 0.0;
	// Dolby Vision L1 scene minimum. libplacebo takes no scene minimum, so
	// this is the stream's value only; zero unless scene values come from L1.
	double sceneMinNits = 0.0;
	// libplacebo's detected maxRGB peak (scene_max; libplacebo writes the same
	// value to all three components). detectedPeakNits is this capped by the
	// maximum of Y. Zero where detectedLinearAvgNits is zero.
	double detectedSceneMaxNits = 0.0;
	uint64_t sourceSequence = 0;       // selected capture packet, not newest ingress
	uint64_t sourceGeneration = 0;
	uint64_t processingEpoch = 0;
	// Appended so the optional status size check also rejects the older layout.
	bool detectedFromMix = false; // measured temporal output; authored identity remains the selected source
	bool Supported() const { return size == sizeof(RendererHdrStatus) && version == 1; }
};


/**
 * Renderer callback
 */
struct IRendererCallback
{
	// Callbacks can originate on renderer-owner or render threads. Receivers must
	// marshal UI work and reject callbacks from a stale renderer generation.
	virtual void OnRendererState(
		RendererState rendererState, uint32_t rendererGeneration) = 0;

	// The renderer can report a human-readable string to say what it's doing
	// No need to do anything but just display.
	virtual void OnRendererDetailString(
		const CString& details, uint32_t rendererGeneration) = 0;

	// Reports the real event code drained from IMediaEventEx. The window
	// notification parameters are not DirectShow event codes.
	virtual void OnRendererGraphEvent(
		long eventCode, uint32_t rendererGeneration) {}

	// Renderer-owned display transitions are marshalled to the application so
	// every configured action uses the application's single scheduler/debounce
	// slot. The numeric values remain bound to the transition that emitted it.
	virtual void OnRendererActionEvent(const char* event,
		double actualRefreshRate, double requestedRefreshRate,
		double previousRefreshRate, uint32_t rendererGeneration) {}

	// Delivered on the callback/UI thread after an asynchronous renderer-owner
	// command discovers that the graph must be replaced.
	virtual void OnRendererRestartRequired(uint32_t rendererGeneration) {}
	virtual void OnRendererQueueContractChanged(uint32_t rendererGeneration) {}
	// Queue the latest accepted detector state. False requests a retry on the
	// next source observation when the bounded notification slot is busy.
	virtual bool OnRendererDetectedAspect(const DetectedPictureAspect& reading,
		uint32_t rendererGeneration) { return true; }
};


/**
 * Video renderer interface
 */
class IVideoRenderer
{
public:

	virtual ~IVideoRenderer() {}

	// Add to the Queues section
	virtual size_t GetConvertedQueueSize() = 0;

	//
	// Runtime
	//

	// Update the video information.
	// The renderer can decide to stop after this and it will signal so by returning false,
	// a return of true means the new state was accepted.
	// ! Only can be called if Start() exectued correctly and before Stop() is called
	virtual bool OnVideoState(VideoStateComPtr&) = 0;

	// True when EOTF/colorspace/HDR metadata changes can be applied without a
	// renderer restart. Display-mode and pixel-format changes may still reject
	// OnVideoState and request a rebuild.
	virtual bool SupportsDynamicVideoState() const { return false; }

	// Draw the current buffer as frame
	// VideoFrames can be buffered and they can be internally refcounted, hence non-constant
	// ! Only can be called if Start() exectued correctly and before Stop() is called
	virtual void OnVideoFrame(VideoFrame&) = 0;

	// True only after this renderer instance has accepted enough current input
	// to replace a retired presentation surface. DirectShow reports successful
	// downstream acceptance; renderers with explicit presentation report a
	// successful submit/present boundary.
	virtual bool HasPresentedLiveFrame() const { return false; }
	virtual const char* PresentedLiveFrameEvidence() const { return "unavailable"; }
	virtual bool GetLivenessSnapshot(RendererLivenessSnapshot& snapshot) const
	{
		snapshot = {};
		return false;
	}
	virtual bool GetLatencySnapshot(RendererLatencySnapshot&) const
	{
		return false;
	}
	// A deterministic lifecycle reset has already been armed by the host.
	// Renderers use this only to defer post-stall advisory logs until that reset
	// has had its configured settle interval; it never changes frame delivery.
	virtual void SetPostStallResetTelemetrySuppressedUntil(uint64_t) {}

	// Handler for windows events for the graph's pEvent
	virtual HRESULT OnWindowsEvent(LONG_PTR param1, LONG_PTR param2) = 0;
	// A renderer-owner lifecycle completion is deliberately separate from a
	// DirectShow graph-event wake. Renderers without an owner apartment ignore it.
	virtual HRESULT OnOwnerCompletionWake(LONG_PTR, LONG_PTR) { return S_OK; }

	// Construct the graph
	virtual void Build() = 0;

	// Ask the renderer to start, this can take some time and you'll get notified
	// through the IRendererCallback
	virtual void Start() = 0;

	// Ask the renderer to stop, this can take some time and you'll get notified
	// through the IRendererCallback
	virtual void Stop() = 0;
	virtual void StopWithIngressDrain(
		const std::function<void()>& drainAfterGraphStop)
	{
		Stop();
		if (drainAfterGraphStop)
			drainAfterGraphStop();
	}

	// Reset the internal state and the video stream.
	virtual void Reset() = 0;
	virtual void ResetWithIngressDrain(
		const std::function<void()>& drainAfterGraphStop)
	{
		drainAfterGraphStop();
		Reset();
	}
	// Stops and re-primes an existing graph while moving its presentation
	// owner to another host HWND. The operation runs on the renderer owner
	// thread and returns false when this backend cannot safely retarget.
	virtual bool RetargetWindowWithIngressDrain(
		uintptr_t,
		const std::function<void()>&)
	{
		return false;
	}

	// Flush and re-prime only the live-source queue without rebuilding the
	// renderer graph. Renderers without a live source may ignore this request.
	virtual void ResetLiveQueue() {}
	// Thread-safe publication of a VP-owned converted-frame reserve. DirectShow
	// uses it only after a serialized reset to form deterministic prefill; it
	// must never be interpreted as a madVR queue request or observation.
	virtual void SetOutputReadinessDeliveryReserve(size_t) {}
	// Startup pre-roll and steady reserve are VP-owned whole-frame policy.
	// Startup zero preserves its automatic policy. Steady zero is literal only
	// when the setting was explicitly configured; omission preserves automatic.
	// Implementations must clamp explicit values to actual queue capacity.
	virtual void SetQueueFramePolicy(size_t, size_t, bool) {}
	// DirectShow presentation scheduling margin in whole source frames. Omission
	// preserves each timestamp mode's legacy behavior; explicit zero is valid.
	virtual void SetPresentationLeadFrames(size_t, bool) {}
	// Uses only frames already held by the existing renderer queue. Zero is the
	// exact legacy decision-timing path and this setting must never add latency.
	virtual void SetActivePictureLookaheadFrames(size_t) {}

	// Installs the closeable asynchronous reset-request endpoint associated
	// with this renderer instance. Backends must never call UI or graph control
	// directly while publishing a request.
	virtual void SetResetRequestSink(
		std::shared_ptr<IRendererResetRequestSink>) {}

	// Completes blocking backend/apartment shutdown on the retirement worker.
	// Implementations must be idempotent so a later final shared_ptr release is
	// nonblocking even if a transient callback pin outlives retirement.
	virtual void Retire() noexcept {}
	// False keeps the handoff closed. A subsequent Retire() call may retry
	// restoration retained by the outgoing renderer.
	virtual bool RetirementSucceeded() const { return true; }
	// Called only on the retirement worker after an application-shutdown
	// retirement attempt remained unverified. Backends must relinquish retry
	// ownership so their later destructor cannot repeat display-global work.
	// This exception is terminal for process shutdown and must never be used to
	// admit an in-process successor renderer.
	// Return true only when destruction is now safe despite an unverified
	// retirement outcome. The default keeps graph/COM owners fail-closed.
	virtual bool FinalizeRetirementForShutdown() noexcept { return false; }

	//
	// GUI
	//

	// Window got resized
	virtual void OnSize() = 0;

	// Window needs repainting
	virtual void OnPaint() = 0;

	// Display mode/output capabilities changed without necessarily resizing the
	// render window. Renderers that negotiate an output contract may refresh it.
	virtual void OnDisplayChange() {}

	//
	// Queues
	//

	// Set the video frame queue max size.
	// Only valid te be called if the RendererState called back RENDERSTATE_RENDERING
	// Queues might not be implemented by all renderers, this will throw if it cannot be set
	virtual void SetFrameQueueMaxSize(size_t) = 0;

	// Prefer visually-safe scene boundaries when dropping a late queued frame.
	// Disabled by default; enabled only by the renderer queue UI.
	virtual void SetSceneAwareTimingCorrection(bool) = 0;
	// Applies one coherent application-owned profile/runtime snapshot. Renderer
	// backends consume this state but never resolve keys or persist profiles.
	virtual bool ApplyApplicationState(
		const UnifiedProfileRuntime::Snapshot& snapshot,
		CString& activeState, bool& rendererRestartRequired,
		bool& liveResetRequired)
	{
		activeState.Empty();
		rendererRestartRequired = false;
		liveResetRequired = false;
		return false;
	}
	// Select a named renderer display profile, or "auto" to return to the
	// configured input-driven display rules.  A selected profile is a manual
	// override and may require the renderer to rebuild safely.
	virtual bool SelectDisplayRule(const CString& ruleName, CString& activeRule,
		bool& rendererRestartRequired)
	{
		activeRule.Empty();
		rendererRestartRequired = false;
		return false;
	}
	// Select a renderer-managed external shader rule at runtime. Renderers that
	// do not expose a compatible shader interface return false.
	virtual bool SelectShaderRule(const CString& ruleName, CString& activeRule,
		bool& rendererRestartRequired)
	{
		activeRule.Empty();
		rendererRestartRequired = false;
		return false;
	}
	// Applies the already-resolved shader profile sections selected by the
	// application profile runtime. An empty list explicitly clears all profile
	// shaders. Renderers may translate this typed boundary to a legacy selector
	// internally, but callers never encode or interpret that representation.
	virtual bool SelectShaderProfiles(
		const std::vector<std::string>& profileSections,
		CString& activeState, bool& rendererRestartRequired)
	{
		activeState.Empty();
		rendererRestartRequired = false;
		return false;
	}
	// Reports a slow rendering call that is currently in flight. The GUI paints
	// the returned status independently of the renderer thread.
	virtual bool GetRenderStallStatus(CString& status) const
	{
		status.Empty();
		return false;
	}
	// Re-evaluates an armed conditional shader rule against live content.
	// Returns true only when its applied/bypassed state changed.
	virtual bool RefreshShaderRule(CString& activeRule,
		bool& rendererRestartRequired)
	{
		activeRule.Empty();
		rendererRestartRequired = false;
		return false;
	}
	virtual void SetSceneCorrectionUpstreamSample(bool) {}
	// Optional burned-in subtitle relocation. Renderers without a writable live
	// source may ignore this request.
	virtual void SetSubtitleRepositioning(bool) {}
	virtual void SetSubtitleRepositioningMode(SubtitleRepositionMode mode)
	{
		SetSubtitleRepositioning(mode != SubtitleRepositionMode::DISABLED);
	}

	// Supply the measured display refresh and capture rates used by the
	// scene-aware whole-frame phase predictor. Renderers that do not implement
	// scene correction may ignore these values.
	virtual void SetSceneTimingRates(double, double) {}
	virtual void SetSceneTimingReadiness(bool, uint64_t) {}

	// Supply the physical display vblank phase in QPC ticks.  This is optional
	// diagnostic/control information for scene-aware timing correction; normal
	// renderers may ignore it.
	virtual void SetSceneTimingPhase(int64_t, int64_t, int64_t) {}

	// Get the current frame queue size, negative means no queue
	// Only valid te be called if the RendererState called back RENDERSTATE_RENDERING
	// Queues might not be implemented by all renderers, this will return 0 if there is no queueing possible.
	virtual size_t GetFrameQueueSize() = 0;

	//
	// Metrics
	//

	// Get the time it took in milliseconds from the frame's capture timestamp to the entry of the renderer
	// as measured by the given clock.
	// This value does not need to be per frame, sampling is fine
	// Only valid te be called if the RendererState called back RENDERSTATE_RENDERING
	virtual double EntryLatencyMs() const = 0;

	// Get the time it took in milliseconds from the frame's capture timestamp to the point where we hand it
	// over to the bit which puts the image on the wire. It's the furthest possible timestamp we can take.
	// This value does not need to be per frame, sampling is fine
	// Only valid te be called if the RendererState called back RENDERSTATE_RENDERING
	virtual double ExitLatencyMs() const = 0;

	// Get the amount of dropped frames due to queue actions
	virtual uint64_t DroppedFrameCount() const = 0;

	// Requested and negotiated renderer output presentation/range/transfer.
	// Renderers without an explicit output contract return false.
	virtual bool GetOutputModeInfo(CString& details) const
	{
		details.Empty();
		return false;
	}

	// Structured counterpart to GetOutputModeInfo for automated output-contract
	// tests. Logs remain the audit trail; test code must not scrape log text.
	virtual bool GetOutputContractStatus(
		RendererOutputContract::Status& status) const
	{
		status = {};
		return false;
	}

	// Queue a one-shot capture of the renderer-owned frame that will be
	// presented. File encoding is intentionally asynchronous.
	virtual bool RequestRenderedOutputCapture(CString& status)
	{
		status = TEXT("Rendered-output capture is not supported by this renderer");
		return false;
	}

	// Concise display-calibration LUT status for the Ctrl+I OSD. Renderers
	// without this feature return false so the OSD does not imply support.
	virtual bool GetDisplayLutInfo(CString& details) const
	{
		details.Empty();
		return false;
	}

	// Actual renderer ingress selection, rather than the UI's requested
	// conversion override. Renderers without native ingress leave this empty.
	// False means the nonblocking renderer read was busy. On success,
	// available distinguishes a trusted picture from no current result.
	virtual bool GetDetectedPictureAspect(DetectedPictureAspect& result) const
	{
		result = {};
		return true;
	}
	virtual bool GetVideoIngressInfo(CString& details) const
	{
		details.Empty();
		return false;
	}

	// Direct-present renderers use a display-sync target rather than a
	// DirectShow sample PTS. The two returned values are milliseconds from the
	// latest submit to the predicted target and capture to that target. They are
	// diagnostic only until the renderer schedules against that deadline, and
	// never include panel processing or scanout latency.
	virtual bool GetPresentationTargetTiming(double& leadMs,
		double& captureToTargetMs) const
	{
		leadMs = 0.0;
		captureToTargetMs = 0.0;
		return false;
	}
	// Human-readable reason when direct-present timing is not yet usable.
	// Empty means the renderer does not expose presentation timing.
	virtual bool GetPresentationTimingStatus(CString& status) const
	{
		status.Empty();
		return false;
	}

	// Rolling render cost, for judging whether a quality setting fits inside a
	// frame period on this machine. Renderers without per-frame instrumentation
	// return false so the OSD does not imply a measurement it does not have.
	virtual bool GetRenderLoad(RendererRenderLoad& load) const
	{
		load = {};
		return false;
	}

	// Supplies the display rate already validated for the renderer's target
	// monitor. Renderers with GPU load telemetry use this instead of inferring a
	// budget from swapchain frame-statistics counters, which can come from a
	// different output after a presentation-model transition.
	virtual void SetRenderLoadDisplayRefreshRate(double refreshRateHz)
	{
	}

	// Optional renderer-native OSD. The renderer must deep-copy the BGRA pixels
	// before returning; callers retain ownership of the supplied buffer.
	virtual bool SupportsNativeStatsOverlay() const { return false; }
	virtual bool SetNativeStatsOverlay(const uint8_t*, size_t, int, int, int)
	{
		return false;
	}
	// A separate high-priority test banner. Unlike the normal stats panel, this
	// is placed at the top-right of the active picture/scope rectangle.
	virtual bool SetNativeSweepOverlay(const uint8_t*, size_t, int, int, int)
	{
		return false;
	}
	// Brief profile-change banner placed at the top-left of the visible picture.
	virtual bool SetNativeProfileOverlay(const uint8_t*, size_t, int, int, int)
	{
		return false;
	}

	// Source-side whole-frame actions moved to a detected scene boundary.
	virtual uint64_t SceneAwareCorrectionDropCount() const { return 0; }
	virtual uint64_t SceneAwareCorrectionRepeatCount() const { return 0; }
	virtual uint64_t SceneAwareDetectedCount() const { return 0; }
	// Optional renderer-native detector lifecycle state. The UI falls back to
	// its existing configuration label when a renderer does not provide this.
	virtual bool GetSceneDetectionStatus(CString& status) const
	{
		status.Empty();
		return false;
	}
	virtual uint64_t SceneAwareLateCandidateCount() const { return 0; }
	// Successfully installed renderer-native shader chain, formatted for display
	// as entries such as "Pre: Debanding" or "Post: Adaptive sharpen".
	virtual std::vector<CString> ActiveShaders() const { return {}; }
	// Stable configuration section identities for the renderer-resolved shader
	// set. False means this backend cannot report an authoritative set; an empty
	// vector with true means a supported composable group has no active members.
	virtual bool GetActiveShaderSections(
		std::vector<CString>& sections) const
	{
		sections.clear();
		return false;
	}
	// Human-readable label for the shader rule selected for this renderer run.
	virtual CString ActiveShaderRule() const { return TEXT("None"); }
	// Live prediction of the next scene-aware whole-frame correction.  action is
	// +1 for a repeat, -1 for a drop, and 0 when no prediction is available.
	// planned becomes true once the delivery thread is actively seeking a safe
	// scene boundary within its correction window.
	virtual bool GetSceneTimingPrediction(double& secondsUntilCorrection,
		double& secondsUntilPlan, int& action, bool& planned) const
	{
		secondsUntilCorrection = 0.0;
		secondsUntilPlan = 0.0;
		action = 0;
		planned = false;
		return false;
	}
	// Most recent scene-boundary correction. secondsFromDeadline is positive
	// when applied early, negative when it was overdue.
	virtual bool GetSceneTimingLastCorrection(int& action,
		double& secondsFromDeadline, uint64_t& correctionTick) const
	{
		action = 0;
		secondsFromDeadline = 0.0;
		correctionTick = 0;
		return false;
	}
	virtual bool SceneTimingRatesCompatible() const { return false; }
	// Optional renderer-native timing lifecycle. This distinguishes a stable
	// display measurement from a correction forecast that is intentionally
	// suppressed because the measured mismatch is negligible.
	virtual bool GetSceneTimingStatus(CString& status) const
	{
		status.Empty();
		return false;
	}
	// Optional due-but-blocked detail. This is separate from the prediction so
	// a renderer can preserve fail-closed authorization while publishing the
	// exact gate currently withholding the predicted action.
	virtual bool GetSceneTimingDueStatus(int& action, CString& reason) const
	{
		action = 0;
		reason.Empty();
		return false;
	}

	// Get conversion performance metrics (if available from the video frame formatter)
	// Returns true if data is available, false if no conversion or no performance tracking
	// currentUs: Latest frame conversion time in microseconds
	// avg10s: Average conversion time over last 10 seconds (?s)
	// max10s: Maximum conversion time over last 10 seconds (?s)
	virtual bool GetConversionPerformance(double& currentUs, double& avg10s, double& max10s) const
	{
		currentUs = 0.0;
		avg10s = 0.0;
		max10s = 0.0;
		return false;  // No data available by default
	}
	
	// Get PPM correction information (if supported by the timing mode)
	// Returns true if PPM correction data is available, false if not supported
	// ppmValue: Current PPM correction value being applied (positive = faster, negative = slower)
	// hasCorrection: Whether a non-zero PPM correction is being applied
	// source: Source of the PPM correction ("VideoProcessor.cfg", "default", "N/A")
	virtual bool GetPPMCorrectionInfo(int& ppmValue, bool& hasCorrection, CString& source) const
	{
		ppmValue = 0;
		hasCorrection = false;
		source = TEXT("N/A");
		return false;  // No PPM correction support by default
	}

	// Get frame rate measurement and PPM deviation (for timing diagnostics)
	// Returns true if frame rate measurement data is available, false if not supported
	// measuredFps: Actual measured frame rate (Hz)
	// ppmDeviation: PPM deviation between theoretical and measured rates (parts per million)
	virtual bool GetFrameRateAndPPM(double& measuredFps, int& ppmDeviation) const
	{
		measuredFps = 0.0;
		ppmDeviation = 0;
		return false;  // No frame rate measurement by default
	}

	// Returns the renderer's own detected display refresh rate when available.
	// This is distinct from the capture/source frame rate. Renderers that do not
	// expose a presentation-timing query retain the DXGI/Windows fallback.
	virtual bool GetDetectedDisplayRefreshRate(double& refreshRateHz) const
	{
		refreshRateHz = 0.0;
		return false;
	}

	// Cycle renderer-local subtitle preview modes without changing or persisting
	// configuration. Unsupported renderers leave the mode unchanged.
	virtual bool CycleSubtitlePreviewMode(SubtitlePreviewMode&) { return false; }
	// CPU-only: restore normal subtitle handling even while a GPU reset is busy.
	virtual void ResetSubtitlePreviewMode() {}

    // Explicit Config Apply only. CPU-only publication; the render owner reloads
    // calibration resources at its next safe point. Other backends ignore it.
    virtual void RequestCalibrationLutReload() {}

	virtual bool GetDolbyVisionLuminanceStatus(DolbyVisionLuminanceStatus& status) const
	{
		status = {};
		return false;
	}

};
