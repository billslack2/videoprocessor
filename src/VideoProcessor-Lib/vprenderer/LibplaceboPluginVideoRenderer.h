#pragma once
#include <PlaybackCounters.h>

#include <IRenderer.h>
#include <StartupPresentationReadiness.h>
#include <ITimingClock.h>
#include <VideoConversionOverride.h>


enum class RefreshHandoffOp : uint32_t;

// Core-side proxy for the optional VideoProcessorLibplacebo.dll plugin. The
// main executable has no import from either the plugin or libplacebo itself.
class LibplaceboPluginVideoRenderer final : public IVideoRenderer
{
public:
	static bool IsAvailable();
	static void RefreshLoggingOptions();

	LibplaceboPluginVideoRenderer(
		IRendererCallback& callback,
		uint32_t rendererGeneration,
		HWND videoHwnd,
		ITimingClock* timingClock,
		bool useFrameQueue,
		size_t frameQueueMaxSize,
		VideoConversionOverride videoConversionOverride,
		bool sceneCorrection = false);
	~LibplaceboPluginVideoRenderer() override;

	size_t GetConvertedQueueSize() override;
	bool OnVideoState(VideoStateComPtr& videoState) override;
	bool SupportsDynamicVideoState() const override;
	void OnVideoFrame(VideoFrame& videoFrame) override;
	bool HasPresentedLiveFrame() const override;
	const char* PresentedLiveFrameEvidence() const override;
	StartupPresentation::QueryStatus GetStartupPresentationReadiness(
		StartupPresentation::SnapshotV1& snapshot) const;
	HRESULT OnWindowsEvent(LONG_PTR param1, LONG_PTR param2) override;
	void Build() override;
	void Start() override;
	void Stop() override;
	void StopWithIngressDrain(
		const std::function<void()>& drainAfterGraphStop) override;
	bool UsesScenePlugin(bool enabled) const { return m_scenePlugin == enabled; }
	bool PrepareRefreshHandoff(bool sceneCorrection);
	bool PrepareFixedRefreshHandoff(bool sceneCorrection);
	bool HasRefreshHandoff() const;
	bool TransferRefreshTo(LibplaceboPluginVideoRenderer& successor);
	void Retire() noexcept override;
	bool RetirementSucceeded() const override;
	bool FinalizeRetirementForShutdown() noexcept override;
	void Reset() override;
	void ResetLiveQueue() override;
	void OnSize() override;
	bool SetPreviewSuspended(bool suspended) override;
	void OnPaint() override;
	void OnDisplayChange() override;
	void SetFrameQueueMaxSize(size_t size) override;
	void SetQueueFramePolicy(size_t startupPrerollFrames,
		size_t steadyReserveFrames, bool hasSteadyReserveFrames) override;
	void SetActivePictureLookaheadFrames(size_t frames) override;
	void SetSceneAwareTimingCorrection(bool enabled) override;
	uint64_t SceneAwareCorrectionDropCount() const override;
	uint64_t SceneAwareCorrectionRepeatCount() const override;
	uint64_t SceneAwareDetectedCount() const override;
	bool GetSceneDetectionStatus(CString& status) const override;
	bool GetSceneTimingPrediction(double& secondsUntilCorrection,
		double& secondsUntilPlan, int& action, bool& planned) const override;
	bool GetSceneTimingLastCorrection(int& action,
		double& secondsFromDeadline, uint64_t& correctionTick) const override;
	bool SceneTimingRatesCompatible() const override;
	bool GetSceneTimingStatus(CString& status) const override;
	bool GetSceneTimingDueStatus(int& action, CString& reason) const override;
	bool SelectDisplayRule(const CString& ruleName, CString& activeRule,
		bool& rendererRestartRequired) override;
	bool SelectShaderRule(const CString& ruleName, CString& activeRule,
		bool& rendererRestartRequired) override;
	bool SelectShaderProfiles(
		const std::vector<std::string>& profileSections,
		CString& activeState, bool& rendererRestartRequired) override;
	bool GetRenderStallStatus(CString& status) const override;
	bool RefreshShaderRule(CString& activeRule,
		bool& rendererRestartRequired) override;
	std::vector<CString> ActiveShaders() const override;
	bool GetActiveShaderSections(
		std::vector<CString>& sections) const override;
	CString ActiveShaderRule() const override;
	bool ApplyApplicationState(const UnifiedProfileRuntime::Snapshot& snapshot,
		CString& activeState,
		bool& rendererRestartRequired,
		bool& liveResetRequired) override;
	bool CycleSubtitlePreviewMode(SubtitlePreviewMode& mode) override;
	void ResetSubtitlePreviewMode() override;
	void RequestCalibrationLutReload() override;
	size_t GetFrameQueueSize() override;
	double EntryLatencyMs() const override;
	double ExitLatencyMs() const override;
	uint64_t DroppedFrameCount() const override;
	bool GetRenderLoad(RendererRenderLoad& load) const override;
	void SetRenderLoadDisplayRefreshRate(double refreshRateHz) override;
	bool GetOutputModeInfo(CString& details) const override;
	bool GetOutputContractStatus(
		RendererOutputContract::Status& status) const override;
	bool RequestRenderedOutputCapture(CString& status) override;
	bool GetDisplayLutInfo(CString& details) const override;
	bool GetDetectedPictureAspect(DetectedPictureAspect& result) const override;
	bool GetVideoIngressInfo(CString& details) const override;
	bool GetDolbyVisionLuminanceStatus(DolbyVisionLuminanceStatus& status) const override;
	bool GetPresentationTargetTiming(double& leadMs,
		double& captureToTargetMs) const override;
	bool GetPresentationTimingStatus(CString& status) const override;
	bool SupportsNativeStatsOverlay() const override;
	bool SetNativeStatsOverlay(const uint8_t* pixels, size_t byteCount,
		int width, int height, int stride) override;
	bool SetNativeSweepOverlay(const uint8_t* pixels, size_t byteCount,
		int width, int height, int stride) override;
	bool SetNativeProfileOverlay(const uint8_t* pixels, size_t byteCount,
		int width, int height, int stride) override;
	bool GetConversionPerformance(
		double& currentUs, double& avg10s, double& max10s) const override;
	bool GetFrameRateAndPPM(double& measuredFps, int& ppmDeviation) const override;

	// HDR luminance for the stats OSD, through the plugin's optional export.
	// False when the plugin lacks it or has not rendered a frame yet.
	bool GetPlaybackCounters(PlaybackCountersV1& counts) const;
	bool GetObservedVideoDelay(ObservedVideoDelayV1& delay) const;
	bool GetObservedPresentation(ObservedPresentationV3& sample) const;
	bool QueryFullscreenQueue(double& totalMs, bool& reprime) const;
	bool GetDisplayCounters(DisplayCountersV2& counts, bool reset, bool liveStart = false,
        PresentationHeadroomV5* headroom = nullptr, DisplayCadenceV1* cadence = nullptr,
        bool* filmFiActive = nullptr) const;
	bool GetEstimatedPresentationDelay(double& leadMs, double& totalMs) const;
	bool GetHdrStatus(RendererHdrStatus& status) const;

private:
	bool (__cdecl *m_getEstimatedDelay)(const IVideoRenderer*, double*, double*) = nullptr;
	bool (__cdecl *m_getPlaybackCounters)(const IVideoRenderer*, PlaybackCountersV1*) = nullptr;
	bool (__cdecl *m_queryFullscreenQueue)(const IVideoRenderer*, double*, bool*) = nullptr;
	bool (__cdecl *m_getObservedPresentationV3)(const IVideoRenderer*, ObservedPresentationV3*) = nullptr;
	bool (__cdecl *m_getObservedPresentationV2)(const IVideoRenderer*, ObservedPresentationV2*) = nullptr;
	bool (__cdecl *m_getObservedPresentation)(const IVideoRenderer*, ObservedVideoDelayV1*) = nullptr;
	bool (__cdecl *m_getObservedDelay)(const IVideoRenderer*, ObservedVideoDelayV1*) = nullptr;
	bool (__cdecl *m_getDisplayCountersV5)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV2*) = nullptr;
	bool (__cdecl *m_getDisplayCountersV6)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV3*) = nullptr;
	bool (__cdecl *m_getDisplayCountersV7)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV4*) = nullptr;
	bool (__cdecl *m_getDisplayCountersV8)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV5*) = nullptr;
	bool (__cdecl *m_getDisplayCountersV9)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV5*, DisplayCadenceV1*) = nullptr;
	bool (__cdecl *m_getDisplayCountersV10)(const IVideoRenderer*, DisplayCountersV2*, bool, bool, PresentationHeadroomV5*, DisplayCadenceV1*, bool*) = nullptr;
	bool (__cdecl *m_refreshHandoff)(IVideoRenderer*, RefreshHandoffOp, IVideoRenderer*) = nullptr;
	bool m_scenePlugin = false;
	IVideoRenderer* m_renderer = nullptr;
	void (__cdecl *m_destroyRenderer)(IVideoRenderer*) = nullptr;
	uint32_t (__cdecl *m_startupReadiness)(IVideoRenderer*, StartupPresentation::SnapshotV1*) = nullptr;
	bool (__cdecl *m_getHdrStatus)(const IVideoRenderer*, RendererHdrStatus*) = nullptr;
};
