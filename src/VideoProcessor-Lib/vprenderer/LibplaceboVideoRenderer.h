struct AnalysisDiagnosticRecordV1;
#pragma once
#include <PlaybackCounters.h>
#include <vprenderer/AlphaQueuePolicy.h>
#include "PreparedPictureEvidence.h"
#include "PreparedCropHandoff.h"
#include "PreparedOutwardWindow.h"

#include <IRenderer.h>
#include <StartupPresentationReadiness.h>
#include <AnalysisFrame.h>
#include <vprenderer/OptionalAnalysisWorker.h>
#include <vprenderer/PreparedSubtitleBars.h>
#include <ITimingClock.h>
#include <VideoConversionOverride.h>
#include <ActivePictureDecisionTimeline.h>
#include <SubtitleBoxLookahead.h>
#include <CropDiagnosticThrottle.h>
#include <RememberedEdgeReturn.h>
#include <vprenderer/BufferedPictureExpansion.h>
#include <vprenderer/AsyncOutwardWindow.h>
#include <vprenderer/AlphaConversionTimingWindow.h>
#include <video_frame_formatter/IVideoFrameFormatter.h>

#include <array>
#include <atomic>
#include <vprenderer/FrameQueueSignal.h>
#include <deque>
#include <memory>
#include <map>
#include <mutex>
#include <thread>
#include <string>
#include <vector>


class ConfigFile;

// In-process D3D11 renderer. HDR input is color-managed and tone-mapped to
// an SDR Rec.709 swapchain; this backend deliberately does not emit HDR.
class LibplaceboVideoRenderer final : public IVideoRenderer
{
public:
	LibplaceboVideoRenderer(
		IRendererCallback& callback,
		uint32_t rendererGeneration,
		HWND videoHwnd,
		ITimingClock* timingClock,
		bool useFrameQueue,
		size_t frameQueueMaxSize,
		VideoConversionOverride videoConversionOverride);
	~LibplaceboVideoRenderer() override;

	size_t GetConvertedQueueSize() override;
	bool OnVideoState(VideoStateComPtr& videoState) override;
	bool SupportsDynamicVideoState() const override { return true; }
	void OnVideoFrame(VideoFrame& videoFrame) override;
	bool HasPresentedLiveFrame() const override
	{
		return m_hasPresentedLiveFrame.load(std::memory_order_acquire);
	}
	const char* PresentedLiveFrameEvidence() const override
	{
		return "swapchain-submitted";
	}
	// Optional export only; deliberately not part of IVideoRenderer's vtable.
	bool GetStartupPresentationReadiness(StartupPresentation::SnapshotV1& snapshot) const;
	HRESULT OnWindowsEvent(LONG_PTR param1, LONG_PTR param2) override;
	void Build() override;
	void Start() override;
	void Stop() override;
	void StopWithIngressDrain(
		const std::function<void()>& drainAfterGraphStop) override;
	void PrepareRefreshHandoff() noexcept { m_keepRefreshOnRetire = true; }
    bool PrepareFixedRefreshHandoff() noexcept;
	bool HasRefreshHandoff() const noexcept { return m_heldRefresh != nullptr; }
	bool TransferRefreshTo(LibplaceboVideoRenderer& next) noexcept;
	void Retire() noexcept override;
	bool RetirementSucceeded() const override
	{
		return m_retirementSucceeded.load(std::memory_order_acquire);
	}
	bool FinalizeRetirementForShutdown() noexcept override;
	void Reset() override;
	void ResetLiveQueue() override;
	void SetPostStallResetTelemetrySuppressedUntil(
		uint64_t tick) override;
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
	bool GetRenderLoad(RendererRenderLoad& load) const override;
	// Reached through the plugin's HDR status export, not IRenderer.
	bool GetPlaybackCounters(PlaybackCountersV1& counts) const;
	bool GetObservedVideoDelay(ObservedVideoDelayV1& delay, bool allowPendingMode = false,
        ObservedPresentationV2* presentation = nullptr, ObservedPresentationV3* detail = nullptr,
        const char** failure = nullptr) const;
	bool QueryFullscreenQueue(double& totalMs, bool& reprime) const;
	bool GetDisplayCounters(DisplayCountersV2& counts, bool reset, bool liveStart = false,
        PresentationHeadroomV5* headroom = nullptr, DisplayCadenceV1* cadence = nullptr,
        bool* filmFiActive = nullptr) const;
	bool GetEstimatedPresentationDelay(double& leadMs, double& totalMs) const;
	bool GetHdrStatus(RendererHdrStatus& status) const;
	void SetRenderLoadDisplayRefreshRate(double refreshRateHz) override;
	bool SupportsNativeStatsOverlay() const override { return true; }
	bool SetNativeStatsOverlay(const uint8_t* pixels, size_t byteCount,
		int width, int height, int stride) override;
	bool SetNativeSweepOverlay(const uint8_t* pixels, size_t byteCount,
		int width, int height, int stride) override;
	bool SetNativeProfileOverlay(const uint8_t* pixels, size_t byteCount,
		int width, int height, int stride) override;
	bool GetConversionPerformance(double& currentUs, double& avg10s, double& max10s) const override;
	bool GetFrameRateAndPPM(double& measuredFps, int& ppmDeviation) const override;

private:
	struct Impl;
	struct QueuedFrame
	{
		struct ConvertedPayload
		{
			std::vector<BYTE> pixels;
			VideoFrameFormatterOutputContract contract;
			DolbyVisionTunnelFrameMetadata dolby;
			double conversionCpuMs = 0.0;
			int64_t completedQpc = 0;
		};
        struct LookaheadMeasurement {
            AnalysisLumaSource source;
            ActivePictureFrameIdentity identity;
            uint64_t domainKey=0;
            ActivePictureEvidence evidence;
            ActivePictureArDarknessEvidence darkness;
        };
        using LookaheadWorker = OptionalAnalysisWorker<LookaheadMeasurement>;
        using OutwardWindowResult = PreparedOutwardWindowResult;
        using OutwardWindowWorker = OptionalAnalysisWorker<OutwardWindowResult, 4>;
        struct AnalysisPayload
        {
            std::shared_ptr<SubtitleBarWorker::Slot> bars = std::make_shared<SubtitleBarWorker::Slot>();
            std::shared_ptr<LookaheadWorker::Slot> lookahead = std::make_shared<LookaheadWorker::Slot>();
            std::shared_ptr<OutwardWindowWorker::Slot> outwardWindow;
            AlphaSourceCrop::AsyncOutwardWindowContext outwardContext;
            bool outwardRequested=false;
            PreparedPictureEvidenceCache pictureProof;
            // Only the render loop accesses the handle. The CPU job owns its slot.
            std::shared_ptr<PreparedCropHandoff::Worker::Slot> prospectiveCrop;
            std::atomic<uint32_t> subtitleTraceVisits{0};
            std::mutex mutex;
            std::shared_ptr<const void> nativeOwner;
            PreparedAnalysisFrame live;
            PreparedAnalysisFrame queued;
            bool liveNative = false;
            bool live422 = false;
        };
        std::shared_ptr<AnalysisPayload> analysis = std::make_shared<AnalysisPayload>();
		VideoFrame frame;
		VideoStateComPtr state;
		uint64_t generation = 0;
		uint64_t sourceSequence = 0;
		ActivePictureFrameIdentity activePictureIdentity;
		bool activePicturePreviewAnalyzed = false;
        uint64_t activePicturePreviewDomainKey = 0;
		bool activePicturePreviewDecisionAvailable = false;
		ActivePictureFrameDecision activePicturePreviewDecision;
		ActivePictureEvidence activePicturePreviewEvidence;
		bool activePicturePreviewNearBlackEvaluated = false;
		bool activePicturePreviewNearBlack = false;
        SubtitleBoxObservation subtitleBoxObservation;
        SubtitleBoxPreview subtitleBoxPreview;
		AlphaSourceCrop::BufferedPictureExpansionProof bufferedPictureExpansion;
        GuardedRememberedEdgeReturnCertificate guardedRememberedReturn;
		int64_t callbackQpc = 0;
		int64_t enqueueQpc = 0;
		std::shared_ptr<const ConvertedPayload> converted;
		bool conversionInProgress = false;
		bool conversionFailed = false;
		bool cadenceRepeat = false;
		uint64_t cadenceActionId = 0;
		uint64_t cadencePolicyGeneration = 0;
		uint64_t cadenceDetectorGeneration = 0;
		uint64_t cadencePresentationDebt = 0;
		uint32_t cadencePresentId = 0;
		double cadenceDeadlineSeconds = 0.0;
	};

	void RenderLoop();
    struct TransferSnapshot;
    bool PlanarTransferEligible() const;
    void TryEarlyHdr(std::unique_lock<std::mutex>& queue, double& elapsedMs,
        double& cpuMs, double& idleMs, int64_t waitStart);
    void SnapshotPlanarTransferLocked(TransferSnapshot& snapshot);
    bool AdvancePlanarTransfer(TransferSnapshot& snapshot, bool afterSlot);
    struct CaptureHandoff {
        uint64_t generation = 0, epoch = 0;
        size_t reserve = 0;
    };
    bool WaitForRenderedHandoff(std::unique_lock<std::mutex>& renderGuard, int64_t deadline,
        uint64_t generation, uint64_t epoch, uint64_t revision);
    void RecoverStartupFlipLocked();
    bool WaitForDisplaySlot(std::unique_lock<std::mutex>& renderGuard, uint64_t sourceGeneration,
        CaptureHandoff* handoff = nullptr, TransferSnapshot* retry = nullptr);
	void ConversionLoop();
	size_t ConversionWindowLocked() const;
	bool HasConversionWorkLocked() const;
	std::shared_ptr<QueuedFrame::ConvertedPayload> AcquireConversionPayload();
	void StopInternal(const std::function<void()>& drainAfterGraphStop);
    template<class Frames>
    void PrimeSubtitleMeasurements(const Frames& frames,
        uint64_t policyGeneration, uint64_t continuityGeneration, bool reconstructionOnly=false);
    void PrimePictureProofMeasurements(const std::vector<QueuedFrame>& frames,
        uint64_t policyGeneration, uint64_t continuityGeneration);
    void PrimeActivePictureMeasurements(const std::vector<QueuedFrame>& frames,
        uint64_t policyGeneration, uint64_t continuityGeneration, uint64_t headSequence);
    void PrimeBufferedOutwardWindow(const std::vector<QueuedFrame>& futureFrames,
        uint64_t policyGeneration, uint64_t continuityGeneration,
        size_t& gateIndex, size_t& gateContributor, AnalysisDiagnosticRecordV1& gateTrace);
	bool AnalyzeActivePictureLookahead(
		std::vector<QueuedFrame>& previewFrames,
		size_t queuedFutureFrames,
		uint64_t lookaheadPolicyGeneration,
		uint64_t continuityGeneration, int64_t deadlineQpc, bool repeatSurplus);
	void ClearQueue(const char* reason = "queue clear");
	void BeginQueueGeneration(const char* reason, bool clearStopRequest = false, bool liveReset = false);
    bool RefillReadyLocked() const;
    void WaitForRefillLocked(std::unique_lock<std::mutex>& lock);
	void ClearQueueLocked(const char* reason);
	size_t PrefillTargetLocked() const;
	size_t QueueAdmissionDepthLocked(bool* freshStart = nullptr) const;
	bool MatchedFlipSlotLocked() const;
	bool CanDequeueLocked() const;
	void ObservePreviewEligibilityLocked(const char* event);
	// Only armed while the render thread is waiting. Protected by m_queueMutex.
	bool m_previewWaiting = false;
	uint64_t m_previewEligibleSource = 0;
	int64_t m_previewEligibleNs = 0;
	const char* m_previewEligibleEvent = nullptr;
	void SetState(RendererState state);
	void ApplyViewportTarget(bool configured, double aspect,
		const char* reason);
	void UpdateFrameRateAndPPM(timingclocktime_t frameTimestamp);
	void ResetFrameRateAndPPM();
	void ApplyPendingShaderSelectionLocked();
	bool FormatOutputModeInfoLocked(CString& details) const;
	void RefreshOsdCacheLocked();
	IRendererCallback& m_callback;
	const uint32_t m_callbackGeneration;
	HWND m_videoHwnd = nullptr;
	const bool m_embeddedPreview;
	ITimingClock* m_timingClock = nullptr;
	bool m_useFrameQueue = true;
	VideoConversionOverride m_videoConversionOverride =
		VideoConversionOverride::VIDEOCONVERSION_NONE;

	mutable std::mutex m_stateMutex;
	VideoStateComPtr m_videoState;
	std::atomic<RendererState> m_state{RendererState::RENDERSTATE_UNKNOWN};
	std::atomic_bool m_retirementSucceeded{true};
	std::string m_requestedShaderSelector;
	std::mutex m_pendingShaderMutex;
	std::string m_pendingShaderSelector;
	std::vector<std::string> m_activeShaderSections;
	bool m_activeShaderSectionsAvailable = false;
	uint64_t m_shaderRendererGeneration = 0;
	mutable uint64_t m_lastReportedShaderStatusSerial = 0;

	mutable std::mutex m_queueMutex;
	FrameQueueSignal m_queueChanged;
	std::deque<QueuedFrame> m_frameQueue;
	ActivePictureDecisionTimeline m_activePictureTimeline;
	size_t m_frameQueueDesiredDepth = 1;
	size_t m_sourcePreroll = 0;
	size_t m_transferStock = 0;
	AlphaQueuePolicy::ReserveSettlement m_reserveSettlement; // m_queueMutex
    // A prior-generation snapshot can be invalid before the first new
    // submission. Publish the bounded cover separately from that snapshot.
    std::atomic<uint64_t> m_reserveCoverUntil{0};
	size_t m_frameQueueMaxSize = 1;
	uint64_t m_queueGeneration = 0;
	uint64_t m_overflowLoggedGeneration = 0;
	bool m_startupPrefillPending = false;
#if defined(VP_SCENE_CORRECTION)
    uint64_t m_sceneCutReadySource = 0; // under m_queueMutex, never carried over a reset
#endif
    bool m_reprimeLiveOutput = false; // sampled under m_queueMutex at generation start
	int64_t m_queueDepthWindowStartNs = 0;
	size_t m_queueDepthWindowMin = 0;
	size_t m_queueDepthWindowMax = 0;
	uint64_t m_queueDepthWindowDequeues = 0;
	bool m_queueDepthWindowHasSamples = false;
	bool m_stopRequested = false;
	// Protected by m_queueMutex, including the capture admission boundary.
	bool m_previewSuspended = false;
	uint64_t m_suppressedPreviewFrames = 0;
    std::atomic_bool m_captureMmcss{false};
    std::atomic_bool m_captureMmcssLogged{false};
	std::thread m_renderThread;
	std::thread m_conversionThread;
	std::mutex m_conversionPoolMutex;
	std::vector<std::vector<BYTE>> m_conversionBufferPool;
	mutable std::mutex m_conversionTimingMutex;
	AlphaConversionTimingWindow m_conversionTiming;
	std::thread m_stopWorker;
	std::atomic_bool m_stopWorkerStarted{false};

	struct RefreshOwner;
	std::unique_ptr<RefreshOwner> m_heldRefresh;
	bool m_keepRefreshOnRetire = false;
	std::unique_ptr<Impl> m_impl;
	std::shared_ptr<const ConfigFile> m_rendererConfiguration;
	std::shared_ptr<const ConfigFile> m_applicationConfiguration;
	std::shared_ptr<const ConfigFile> m_buildConfiguration;
	VideoStateComPtr m_buildVideoState;
	std::string m_buildManualRule;
	std::map<std::string, std::string> m_buildManualUnifiedProfiles;
	std::atomic_bool m_implInitialized{false};
	std::atomic<double> m_entryLatencyMs{0.0};
	std::atomic<double> m_exitLatencyMs{0.0};
	// Published together under m_queueMutex for the current source generation.
	int64_t m_presentationTimingValidUntilQpc = 0;
	double m_presentationTargetLeadMs = 0.0;
	double m_captureToPresentationTargetMs = 0.0;
	std::atomic<uint64_t> m_droppedFrames{0};
	std::atomic<uint64_t> m_queueCapacityDrops{0};
	std::atomic<uint64_t> m_recoveryDrops{0};
	std::atomic<uint64_t> m_conversionFailures{0};
	std::atomic<size_t> m_activePictureLookaheadFrames{0};
	uint64_t m_activePictureLookaheadLoggedGeneration = 0;
	size_t m_activePictureLookaheadLoggedAvailable = 0xff;
    CropDiagnosticThrottle m_picturePreviewDiagnostics;
    AlphaSourceCrop::BufferedExpansionShadowTrace m_fitLookaheadShadow;
	std::atomic<uint64_t> m_missingFrameStateDrops{0};
	std::atomic<uint64_t> m_renderFailureDrops{0};
	std::atomic_bool m_sceneDetectionEnabled{false};
	std::atomic<uint64_t> m_sceneDetectorGeneration{1};
	std::atomic<uint64_t> m_sceneDetectedCount{0};
	std::atomic<uint64_t> m_sceneCorrectionDropCount{0};
	std::atomic<uint64_t> m_sceneCorrectionRepeatCount{0};
	std::atomic_bool m_sceneTimingRatesCompatible{false};
	std::atomic<int> m_scenePredictedAction{0};
	std::atomic_bool m_sceneCorrectionPlanned{false};
	std::atomic<double> m_sceneSecondsUntilCorrection{0.0};
	std::atomic<double> m_sceneSecondsUntilPlan{0.0};
	std::atomic<int> m_sceneLastCorrectionAction{0};
	std::atomic<double> m_sceneLastCorrectionSecondsFromDeadline{0.0};
	std::atomic<uint64_t> m_sceneLastCorrectionTick{0};
	std::atomic<int> m_sceneTimingStatus{0};
	std::atomic<uint32_t> m_sceneTimingRateSamples{0};
	std::atomic<double> m_sceneTimingMismatchPpm{0.0};
	// One coherent due/action/reason snapshot: low two bits encode action
	// (1=drop, 2=repeat), remaining bits encode AlphaCadenceBlockReason.
	std::atomic<uint32_t> m_sceneCorrectionDueState{0};
	std::atomic<int> m_sceneDetectionStatus{0};
	std::atomic<uint64_t> m_frameCounter{0};
	std::atomic<uint64_t> m_sourceSequence{0};
	std::atomic_bool m_hasPresentedLiveFrame{false};
	// Capture-timestamp cadence diagnostics.  This intentionally mirrors the
	// DirectShow renderer measurement but is diagnostic-only: the optional
	// renderer does not feed or alter source PPM correction.
	std::atomic<timingclocktime_t> m_firstPpmFrameTimestamp{0};
	std::atomic<timingclocktime_t> m_lastPpmFrameTimestamp{0};
	std::atomic<timingclocktime_t> m_lastPpmPublishTimestamp{0};
	std::atomic<timingclocktime_t> m_expectedPpmFrameTicks{0};
	std::atomic<uint64_t> m_ppmFrameCount{0};
	std::atomic<double> m_measuredFrameRate{0.0};
	std::atomic<int> m_ppmDeviation{0};
	std::atomic_bool m_hasPpmData{false};
	std::atomic<bool> m_configuredScreenActive{false};
	std::atomic<uint64_t> m_viewportRequestSerial{0};
	std::atomic<int64_t> m_viewportRequestNs{0};
	// The automatic [display_rules] selection that built the current renderer.
	// A change requests a normal renderer rebuild so output settings cannot change
	// underneath queued frames.
	std::string m_activeDisplayRule;
	// A shortcut-selected profile.  It takes precedence over [display_rules]
	// and persists across renderer reconstruction until another profile (or
	// automatic mode) is selected.
	std::string m_manualDisplayRule;
	// One manual selection per independent unified profile group. This state is
	// copied into rebuilt renderer instances only after the selection is accepted.
	std::map<std::string, std::string> m_manualUnifiedProfiles;
};
