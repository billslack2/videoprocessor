/*
 * Copyright(C) 2025 Dennis Fleurbaaij <mail@dennisfleurbaaij.com>
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 3.
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License along with this program. If not, see < https://www.gnu.org/licenses/>.
 */

#pragma once

#include <Windows.h>
#include <atlstr.h>
#include <ProfileChangeOverlay.h>
#include <StatsOverlayLayout.h>
#include <RendererLiveness.h>
#include <CaptureDeliveryStats.h>
#include <mutex>
#include <vector>

#include <PlaybackCounters.h>

struct OsdCounters : PlaybackCountersV1
{
    uint64_t rendererCapturedFrames = 0;
    uint64_t capturedDroppedFrames = 0;
    uint64_t queueDroppedFrames = 0;
    uint64_t sceneDetectCorrectionDrops = 0;
    uint64_t sceneDetectCorrectionRepeats = 0;
    uint64_t sceneDetectDetected = 0;

    void Subtract(OsdCounters& baseline)
    {
        // A device can restart independently of the host. Never underflow.
        static constexpr uint64_t OsdCounters::* fields[] = {
            &OsdCounters::rendererCapturedFrames, &OsdCounters::capturedDroppedFrames,
            &OsdCounters::queueDroppedFrames, &OsdCounters::sceneDetectCorrectionDrops,
            &OsdCounters::sceneDetectCorrectionRepeats, &OsdCounters::sceneDetectDetected,
            &OsdCounters::overflowDrops, &OsdCounters::recoveryDrops,
            &OsdCounters::longSubmissions, &OsdCounters::twoRefresh, &OsdCounters::repeatPresents
        };
        for (auto field : fields)
        {
            if (this->*field < baseline.*field)
                baseline.*field = 0;
            this->*field -= baseline.*field;
        }
    }
};

// The manual counter baseline applies only to the displayed output rows.
// The session handles elapsed time independently of the observer cutoff.
class OsdOutputBaseline
{
    OsdCounters vp{};
    DisplayCountersV2 output{};
    DisplayCadenceV1 film{};

    static void Relative(uint64_t& value, uint64_t& start)
    {
        if (value < start) start = 0;
        value -= start;
    }
public:
    void Apply(OsdCounters& shown, DisplayCountersV2& d, bool reset, DisplayCadenceV1* cadence = nullptr)
    {
        if (reset) {
            vp = shown;
            output = d;
            film = cadence ? *cadence : DisplayCadenceV1{};
        }
        Relative(shown.queueDroppedFrames, vp.queueDroppedFrames);
        Relative(shown.repeatPresents, vp.repeatPresents);
        Relative(shown.sceneDetectCorrectionDrops, vp.sceneDetectCorrectionDrops);
        Relative(shown.sceneDetectCorrectionRepeats, vp.sceneDetectCorrectionRepeats);
        Relative(shown.overflowDrops, vp.overflowDrops);
        Relative(shown.recoveryDrops, vp.recoveryDrops);
        if (d.cutoff != output.cutoff) return;
        Relative(d.discarded, output.discarded);
        Relative(d.repeated, output.repeated);
        Relative(d.plannedRepeats, output.plannedRepeats);
        Relative(d.held, output.held);
        Relative(d.dxgiHeld, output.dxgiHeld);
        if (cadence) {
            Relative(cadence->intervals, film.intervals);
            Relative(cadence->extraRefreshes, film.extraRefreshes);
        }
    }
};

class OsdPlaybackSession
{
public:
    enum class Phase { WaitingForVideo, WarmingUp, Counting };

    static constexpr uint64_t WarmupSeconds = 5;

    void Restart() { m_phase = Phase::WaitingForVideo; }

    // UI thread, including the ordinary one-second update while the OSD is hidden.
    // True requests a snapshot of all raw counters for the new display baseline.
    bool Update(uint64_t now, bool inputActive, bool presentedLiveFrame,
        uint64_t signalGeneration, bool awaitingReveal = false)
    {
        if (!inputActive || signalGeneration != m_signalGeneration)
            Restart();
        m_signalGeneration = signalGeneration;
        if (!inputActive)
            return false;
        if (m_phase != Phase::Counting && (!presentedLiveFrame || awaitingReveal))
        {
            Restart();
            return false;
        }
        if (m_phase == Phase::WaitingForVideo)
        {
            m_phase = Phase::WarmingUp;
            m_started = now;
            return false;
        }
        if (m_phase == Phase::WarmingUp && now - m_started < WarmupSeconds * 1000)
            return false;
        if (m_phase == Phase::Counting)
            return false;
        m_phase = Phase::Counting;
        m_started = now;
        return true;
    }

    // A manual reset must never request a new observer snapshot or
    // shorten the warmup after HDMI reacquisition.
    void ResetElapsed(uint64_t now)
    {
        if (m_phase == Phase::Counting) m_started = now;
    }

    Phase CurrentPhase() const { return m_phase; }
    uint64_t ElapsedSeconds(uint64_t now) const
    {
        return m_phase == Phase::Counting ? (now - m_started) / 1000 : 0;
    }

private:
    Phase m_phase = Phase::WaitingForVideo;
    uint64_t m_started = 0;
    uint64_t m_signalGeneration = 0;
};

struct StatsData : OsdCounters
{
    bool hasPlaybackCounters = false;
    DisplayCountersV2 displayCounters;
    DisplayCadenceV1 filmCadence{};
    bool HasFilmIntervals() const;
    CString CadenceText() const;
    SceneAdjustment adjustment{};
    // UI samples only. Never change observer validity or the scheduler's inputs.
    static constexpr uint64_t BriefGapMs = 6000;
    struct TimingHistory {
        int64_t cutoff=0;
        uint64_t rateTick=0, clockTick=0, phaseTick=0, displayTick=0;
        double estimate=0, projection=0, seconds=0, displayHz=0;
        bool fromRates=false;
        CString interval, drift, correction, rate;
        DisplayCountersV2 counts{};
        uint64_t drops=0, repeats=0;
    };
    void UpdateTimingHistory(TimingHistory& saved, uint64_t now, bool recovering);
    CString DriftRateText() const;
    CString lastDriftRate;
    bool briefClockGap=false;
    PresentationHeadroomV5 headroom;
    bool filmFiActive = false;
    uint32_t observedPresentMode = 0;
    uint32_t lastObservedPresentMode = 0;
    CString lastObservedDrift, lastObservedCorrection;
    // A display-only copy of a completed five-second window. Keep the
    // actual headroom, display counters and playback decisions untouched.
    static constexpr uint64_t ObservationHistoryMs = 15000;
    struct FrameHistory {
        uint64_t tick=0;
        int64_t present=0, cutoff=0;
        double hz=0, average=0, peak=0;
    };
    CString frameHistoryText;
    void UpdateFrameHistory(FrameHistory& saved, uint64_t now, double hz);
    static const wchar_t* PresentModeName(uint32_t mode);
    const wchar_t* ObservedPresentName() const;
    void FormatClockRows(CString& drift, CString& correction) const;
    void SetObservedPresentMode(const ObservedVideoDelayV1& sample)
    {
        // The observer can reset or cross a mode boundary between UI reads.
        observedPresentMode = displayCounters.fresh && !displayCounters.error &&
            sample.counts.fresh && !sample.counts.error && sample.counts.cutoff &&
            sample.counts.cutoff == displayCounters.cutoff && sample.counts.gaps == displayCounters.gaps
            ? sample.mode : 0;
    }
    // Display-only. Never infer phase from a queue estimate or a reference
    // that predates the current observer cutoff.
    double observedHz = 0, projectedDifferenceHz = 0;
    double correctionOffsetMs = 0;
    bool haveCorrectionTarget = false;
    double estimatedDriftHz = 0, driftEvidenceSeconds = 0;
    bool driftFromRates = false;
    void SetObservedPresentation(const ObservedPresentationV2& sample, double projectionHz,
        double estimateHz=0, bool fromRates=false)
    {
        SetObservedPresentMode(sample);
        estimatedDriftHz = 0;
        driftFromRates = false;
        haveCorrectionTarget = false;
        observedHz = correctionOffsetMs = projectedDifferenceHz = 0;
        if (!observedPresentMode || !DisplayEventsUnchanged(sample.counts, displayCounters) ||
            !(sample.totalMs > 0 && sample.totalMs < 2000)) return;
        if (sample.presentMs > 0 && sample.presentMs <= sample.totalMs) {
            presentationTargetTimingKnown = true;
            presentationTargetTimingEstimated = false;
            captureToPresentationTargetMs = sample.totalMs;
            presentationTargetLeadMs = sample.presentMs;
        }
        if (observedPresentMode != 3 || !(sample.hz >= 10 && sample.hz <= 500)) return;
        projectedDifferenceHz = projectionHz;
        haveCorrectionTarget = sample.referenceMs > 0 && sample.referenceMs < 2000;
        if (!haveCorrectionTarget) return;
        observedHz = sample.hz;
        // Positive is late. Display the residual actually measured after
        // each correction, including any fractional overshoot.
        correctionOffsetMs = sample.totalMs - sample.referenceMs;
        estimatedDriftHz = estimateHz;
        driftFromRates = fromRates;
    }
    OutputBreakdown OutputByCause() const {
        return SplitOutput(queueDroppedFrames, repeatPresents, sceneDetectCorrectionDrops,
            sceneDetectCorrectionRepeats, displayCounters);
    }
    OutputTotals OutputFrames() const { return DisplayTotals(queueDroppedFrames, repeatPresents, displayCounters); }
    bool enhancedLogging = false;
    OsdPlaybackSession::Phase playbackPhase = OsdPlaybackSession::Phase::Counting;
    uint64_t playbackSeconds = 0;
	// Video format info
	CString resolution;        // e.g., "3840x2160"
	CString aspectRatio;       // VP Renderer detected active picture
	CString aspectName;
	double refreshRate = 0.0;  // Hz (legacy - still used for display)
	double displayRefreshRate = 0.0; // Measured or configured desktop/display refresh rate (Hz)
	bool displayRefreshRateOverridden = false;
	CString displayRefreshRateStatus; // warming, quarantined, or unavailable
	CString eotf;              // e.g., "PQ"
	CString colorspace;        // e.g., "BT.2020"
	static CStringW ProfileText(const std::string& text);
	static CString DtmDisplayName(CString identifier, CString label);
	CString dtmProfile;        // active Rendering / DTM profile, e.g., "Rich"
	CString hdr10;             // static metadata of the rendered frame, or "DV | M min-max"
	CString measuredHdr;       // libplacebo peak detection, e.g., "peak 612 / avg 38 nits",
	                           // then any scene values the frame carries ("| L1 900 / 120")
	CString pixelFormat;       // e.g., "P010"
	CString viewport;          // e.g., "cinema (2.35:1)"
	CString rendererName;      // selected presentation backend
	CString surfaceMode;       // actual presentation host: fullscreen or windowed

	// Frame rate measurement and PPM tracking (NEW)
	double theoreticalRefreshRate = 0.0;  // Expected refresh rate from display mode (Hz)
	double measuredRefreshRate = 0.0;     // Actual measured frame rate (Hz)
	int ppmDeviation = 0;                 // PPM deviation between theoretical and measured

	// Renderer settings
	CString method;            // e.g., "Rational-Rational"
	CString outputMode;        // negotiated RGB output plus optional adjustment/status
	// Non-empty only while the explicit active-output diagnostic is running.
	// This is rendered inside the native Alpha overlay as well as the legacy
	// desktop fallback, so a fullscreen test identifies its current contract.
	CString outputSweep;
	CString displayLut;        // Disabled, Active: name (N^3), or Rejected: reason
	int frameOffsetMs = 0;
	double hwLatencyMs = 0.0;  // Hardware latency

	// PPM Correction info (NEW)
	int ppmCorrection = 0;           // PPM value from VideoProcessor.cfg (e.g., 5, -3, 0)
	bool hasPPMCorrection = false;   // Whether PPM correction is being applied
	CString ppmSource;               // Source of PPM value (e.g., "VideoProcessor.cfg", "default")

	// Queue stats
	size_t rawQueueSize = 0;
	size_t convertedQueueSize = 0;
	size_t currentQueueSize = 0;
	size_t maxQueueSize = 0;
	bool isQueueFull = false;
	// Alpha/libplacebo owns one in-process FIFO.  Its queue target is a desired
	// depth, not the DirectShow raw/converted/total capacity tuple.
	bool isAlphaRenderer = false;

	// DirectShow's scheduled latency is VP's video delay relative to the shared
	// capture/audio clock baseline. Alpha's target value is diagnostic only
	// until it has a presentation-deadline scheduler.
	bool vpInternalLatencyKnown = false;
	bool scheduledLatencyKnown = false;
	double vpInternalLatencyMs = 0.0;
	double dsScheduleLeadMs = 0.0;
	double scheduledLatencyMs = 0.0;
	bool presentationTargetTimingKnown = false;
	bool presentationTargetTimingEstimated = false;
	CString presentationTimingStatus;
	double presentationTargetLeadMs = 0.0;
	double captureToPresentationTargetMs = 0.0;

	CString cadenceIntervalEstimate; // Smoothed capture/display rate mismatch interval.

	// Frame counts
	uint64_t capturedFrames = 0;
    bool captureDeliverySupported = false;
    CaptureDeliveryStats captureDelivery;
	CString sceneDetectMode;
	CString sceneTimingStatus;
	bool sceneCorrectionPredictionValid = false;
	bool sceneTimingRatesCompatible = false;
	int sceneCorrectionAction = 0; // +1 repeat, -1 drop
	bool sceneCorrectionPlanned = false;
	double sceneSecondsUntilCorrection = 0.0;
	double sceneSecondsUntilPlan = 0.0;
	bool sceneCorrectionDue = false;
	CString sceneCorrectionBlockReason;
	bool sceneLastCorrectionValid = false;
	int sceneLastCorrectionAction = 0; // +1 repeat, -1 drop
	double sceneLastCorrectionSecondsFromDeadline = 0.0;
	uint64_t sceneLastCorrectionTick = 0;
	uint64_t sceneTimingIntervals = 0;
	double sceneTimingElapsedSeconds = 0.0;
	bool sceneTimingReady = false;

	// Video info
	CString videoConversion;
	CString activeShaderRule;
	std::vector<CString> activeShaders;

	// Render cost over every successfully submitted frame, from the renderer's
	// own window rather than a periodic spot sample. `renderLoadGpuValid` stays false
	// until the GPU timer queries resolve, and `renderLoadSettling` is true
	// while warm-up frames are being discarded; the OSD must say so in both
	// cases rather than print a zero that reads as "free".
	bool renderLoadKnown = false;
    RendererProcessingPerformance processingPerformance;
	bool renderLoadGpuValid = false;
	bool renderLoadSettling = false;
	size_t renderLoadFrames = 0;
	double renderLoadFramePeriodMs = 0.0;
	// True only when the budget comes from a validated source/render cadence.
	bool renderLoadFramePeriodFromRenderCadence = false;
	double renderLoadWindowSeconds = 0.0;
	double renderLoadGpuLastMs = 0.0;
	double renderLoadGpuAvgMs = 0.0;
	double renderLoadGpuPeakMs = 0.0;
	bool renderLoadGpuPercentValid = false;
	double renderLoadGpuAvgPercent = 0.0;
	double renderLoadGpuPercent = 0.0;
	double renderLoadGpuWorstLoadMs = 0.0;
	size_t renderLoadGpuFrames = 0;
	double renderLoadRenderAvgMs = 0.0;
	double renderLoadRenderPeakMs = 0.0;
	double renderLoadSwapAvgMs = 0.0;
	// Worst frame of the session, warm-up excluded. Survives the backlog
	// recovery that clears the rolling window.
	bool renderLoadSessionPeakValid = false;
	uint64_t renderLoadSessionFrames = 0;
	uint64_t renderLoadSessionGpuFrames = 0;
	double renderLoadSessionGpuPeakMs = 0.0;
	bool renderLoadSessionGpuPercentValid = false;
	double renderLoadSessionGpuPercent = 0.0;
	double renderLoadSessionGpuWorstLoadMs = 0.0;

	// Rolling 10-second CPU usage actually charged to the process, as a share
	// of the whole machine. Not wall time around a call - see ProcessCpuUsageMeter.
	bool cpuUsageKnown = false;
	double cpuUsageAvgPercent = 0.0;
	double cpuUsagePeakPercent = 0.0;

	// Conversion performance (NEW - for V210?P010 etc.)
	double currentConversionTimeUs = 0.0;      // Latest conversion time in microseconds
	double avgConversionTime10s = 0.0;         // 10-second rolling average (?s)
	double maxConversionTime10s = 0.0;         // 10-second rolling maximum (?s)
	bool hasConversionData = false;            // Whether conversion performance data is available

	// Reset tracking - use simple types only
	uint64_t framesSinceReset = 0;
	double secondsSinceReset = 0.0;
	size_t maxQueueSizeSinceReset = 0;
	uint64_t capturedFramesAtReset = 0;
	ULONGLONG lastResetTickCount = 0;  // Use GetTickCount64() instead of chrono

	void OnReset()
	{
		lastResetTickCount = GetTickCount64();
		framesSinceReset = 0;
		maxQueueSizeSinceReset = currentQueueSize;
		capturedFramesAtReset = 0;
	}

	void UpdateTimeSinceReset()
	{
		if (lastResetTickCount > 0)
		{
			ULONGLONG elapsed = GetTickCount64() - lastResetTickCount;
			secondsSinceReset = elapsed / 1000.0;
		}
	}

	void UpdateMaxQueueSize()
	{
		if (currentQueueSize > maxQueueSizeSinceReset)
			maxQueueSizeSinceReset = currentQueueSize;
	}
};

enum class SweepBannerState
{
	Testing,
	Passed,
	Expected,
	Measure,
	Failed,
};

enum class SweepResultState
{
	Passed,
	Expected,
	Measure,
	Failed,
};

struct SweepSummaryItem
{
	CString label;
	CString detail;
	SweepResultState state = SweepResultState::Failed;
};

class StatsOverlayWindow
{
public:
	StatsOverlayWindow();
	~StatsOverlayWindow();

	// One row list is the source of truth for native drawing and bitmap height.
	static std::vector<StatsOverlayLayout::Row> BuildStatsRows(const StatsData& stats);

	// Resources for renderer-owned bitmap presentation; no overlay HWND.
	void Destroy();

	// Data update
	void UpdateStats(const StatsData& stats);
	void UpdateAspectRatio(const CString& ratio, const CString& name);
	bool RenderBgra(std::vector<uint8_t>& pixels, int& width,
		int& height, int& stride);
	bool RenderSweepBannerBgra(const CString& status, SweepBannerState state,
		std::vector<uint8_t>& pixels, int& width, int& height, int& stride);
	bool RenderSweepSummaryBgra(const std::vector<SweepSummaryItem>& items,
		size_t page, size_t itemsPerPage, std::vector<uint8_t>& pixels,
		int& width, int& height, int& stride);
	bool RenderProfileChangesBgra(
		const std::vector<ProfileChangeOverlay::Item>& items,
		uint8_t opacity, std::vector<uint8_t>& pixels,
		int& width, int& height, int& stride, unsigned long long animationTick = 0);

private:
	bool Initialize();

	// Drawing
	void DrawStats(HDC hdc, const std::vector<StatsOverlayLayout::Row>& rows,
		bool alphaRenderer);

	// Fonts
	HFONT m_font;
	HFONT m_alphaFont;

	// Stats data with mutex protection
	std::mutex m_statsMutex;
	StatsData m_stats;

	static constexpr int WINDOW_WIDTH = StatsOverlayLayout::Width;
	static constexpr int PADDING = StatsOverlayLayout::Padding;
	static constexpr int LINE_HEIGHT = StatsOverlayLayout::LineHeight;
	static constexpr int ALPHA_LINE_HEIGHT = StatsOverlayLayout::LineHeight;

	// Colors - MadVR style with 15% darker background and bright white text
	static const COLORREF BACKGROUND_COLOR = RGB(43, 43, 43);  // 15% darker than RGB(50,50,50)
	static const COLORREF TEXT_COLOR = RGB(255, 255, 255);     // Bright white for better visibility
	static const COLORREF HIGHLIGHT_COLOR = RGB(255, 255, 255); // Bright white for highlights
};
