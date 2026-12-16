#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>

enum class AlphaPresentationEvidence
{
	Unavailable,
	Warming,
	Stable,
	Disjoint
};

// The evidence state answers whether timing can be used. This records why it
// cannot, so a supported swapchain that is still warming is never conflated
// with a timing API that is unavailable for the active presentation model.
enum class AlphaPresentationTimingStatus
{
	NoSwapchain,
	Available,
	Disjoint,
	FrameStatisticsUnavailable,
	FrameStatisticsFailed,
	UnverifiedOutput
};

enum class AlphaSourceReleaseReason
{
	Unknown,
	Submitted,
	RenderFailed,
	QueuePressure,
	GenerationReset
};

struct AlphaPreviewQueueState
{
	uint64_t headSource = 0;
	size_t depth = 0;
	size_t target = 0;
	bool startupPrefill = false;
	const char* depthGate = "unobserved";
	const char* conversionGate = "unobserved";
};

struct AlphaPreRenderTimings
{
	int64_t previewSlotReadyQpc = 0;
	double previewWaitMs = 0.0;
	uint64_t previewSource = 0;
	double previewLockMs = 0.0;
	double previewEligibilityMs = -1.0;
	double previewResumeMs = -1.0;
	AlphaPreviewQueueState previewWaitStart;
	AlphaPreviewQueueState previewWake;
	const char* previewReleaseEvent = nullptr;
	double dequeueWaitMs = 0.0;
	double lookaheadMs = 0.0;
    double lookaheadBudgetMs = 0.0;
    bool lookaheadPhaseKnown = false;
    bool lookaheadCompleted = false;
    size_t previewAvailable = 0;
    bool previewBacklog = false, lookaheadAttempted = false;
	double renderLockWaitMs = 0.0;
	double activeMs = 0.0;
    double activeAndLockCpuMs = -1.0;
};

struct AlphaPresentationRecord
{
	uint64_t generation = 0;
	uint64_t sourceSequence = 0;
	uint64_t sourceFrameNumber = 0;
    // Incoming sequence remains the cadence/debt key. These identify pixels
    // selected from temporal history and correlate them with this present ID.
    uint64_t selectedSourceSequence = 0, subtitleSourceSequence = 0, presentationEpoch = 0;
    double selectedSourcePts = 0.0, outputPts = 0.0;
    bool temporalActive = false;
	int64_t captureTimestamp = 0;
	// Raw hardware timestamp of the packet selected for this output.
	int64_t selectedCaptureTimestamp = -1;
	uint64_t timingEpoch = 0;
	int64_t swapEndQpc = 0;
	int64_t callbackQpc = 0;
	int64_t enqueueQpc = 0;
	int64_t dequeueQpc = 0;
	int64_t submitQpc = 0;
	uint32_t presentId = 0;
	uint32_t presentedRefresh = 0;
	int64_t presentedQpc = 0;
	size_t queueDepthAfterDequeue = 0;
	double oldestQueuedAgeMs = 0.0;
	double renderMs = 0.0;
	double conversionCpuMs = 0.0;
	double sourceUploadCpuMs = 0.0;
	bool nativeRgbUpload = false;
	double swapBlockMs = 0.0;
    double handoffWaitMs = 0.0;
	AlphaPreRenderTimings preRender;
	bool cadenceRepeat = false;
	bool frameStatsAvailable = false;
	bool frameStatsDisjoint = false;
	int32_t frameStatsResult = 0;
	uint32_t observedPresentCount = 0;
	uint32_t observedPresentRefreshCount = 0;
	uint32_t observedSyncRefreshCount = 0;
	int64_t observedSyncQpc = 0;
	AlphaSourceReleaseReason releaseReason = AlphaSourceReleaseReason::Unknown;
	bool presented = false;
};

struct AlphaDxgiPresentationSample
{
	uint64_t generation = 0;
	AlphaPresentationTimingStatus timingStatus =
		AlphaPresentationTimingStatus::NoSwapchain;
	int32_t frameStatisticsResult = 0;
	bool available = false;
	bool disjoint = false;
	uint32_t presentCount = 0;
	uint32_t presentRefreshCount = 0;
	uint32_t syncRefreshCount = 0;
	int64_t syncQpc = 0;
	int64_t qpcFrequency = 0;
	// Monitor-qualified rate supplied by the host. A nonzero value constrains
	// frame-statistics cadence so counters from another output fail closed.
	double expectedDisplayHz = 0.0;
};

struct AlphaDisplayedFrame
{
	int64_t captureTimestamp = -1;
	int64_t swapEndQpc = 0;
	int64_t displayQpc = 0;
	int64_t qpcFrequency = 0;
	uint32_t presentId = 0, refresh = 0;
	uint64_t selectedSource = 0;

	// Only adjacent, individually attributed presents resolve an interval.
	// Polling can skip IDs even when Windows displayed every one of them.
	uint32_t RefreshesSince(const AlphaDisplayedFrame& previous, int64_t nowQpc) const;
	bool DelayAt(int64_t hardwareNow, int64_t hardwareFrequency,
		int64_t beforeClockReadQpc, int64_t afterClockReadQpc,
		double& presentMs, double& totalMs) const;
	int64_t ValidUntilQpc() const;
};

// OSD-only model of successful submissions to one output. No displayed-frame
// counters or display-clock evidence are inferred from this estimate.
struct AlphaOsdDelayEstimate
{
	AlphaDisplayedFrame submission;
	uint64_t generation = 0, outputRevision = 0;
	uintptr_t monitor = 0;
    uintptr_t chain = 0;
    uint64_t viewport = 0;
	double refreshHz = 0.0, presentMs = 0.0;
	unsigned depth = 0;
	// A waitable slot is an estimate of queue pressure, never display evidence.
	int64_t lastWaitQpc = 0;
	uint64_t outputEpoch = 0;
	bool slotEstimate = false;
	// A flip may already have left the latency queue but still await scanout.
	// Use only advancing present IDs, never a shared desktop's refresh clock.
	unsigned pending = 0, lastPending = 0;
	uint32_t lastSampleId = 0;
	int64_t lastSampleQpc = 0, lastQueryQpc = 0;
	double probePeakMs = 0;
	bool probeDisabled = false;
	bool NeedsCount() const;
	void ObserveCount(uint32_t displayedId, double queryMs);

	void Submitted(const AlphaPresentationRecord& record, int64_t frequency,
		double targetHz, unsigned queueDepth, uint64_t revision, uintptr_t targetMonitor,
		int64_t slotReadyQpc = 0, double slotWaitMs = 0, uint64_t epoch = 0);
	bool DelayAt(int64_t hardwareNow, int64_t hardwareFrequency,
		int64_t beforeClockReadQpc, int64_t afterClockReadQpc,
		double& leadMs, double& totalMs) const;
};

struct AlphaPresentationSnapshot
{
	AlphaPresentationEvidence evidence = AlphaPresentationEvidence::Unavailable;
	AlphaPresentationTimingStatus timingStatus =
		AlphaPresentationTimingStatus::NoSwapchain;
	int32_t frameStatisticsResult = 0;
	uint64_t generation = 0;
	size_t retainedRecords = 0;
	uint64_t lastSubmittedSequence = 0;
	uint64_t lastPresentedSequence = 0;
	int64_t sourceToPresentDebt = 0; // -1 when displayed IDs cannot be attributed to this output.
	uint32_t lastPresentId = 0;
	uint32_t lastPresentRefresh = 0;
	// Current counter average for OSD only; does not grant stable evidence.
	double observedDisplayHz = 0.0;
	double measuredDisplayHz = 0.0;
	uint32_t cadenceSamples = 0;
};

class AlphaPresentationTelemetry
{
public:
	explicit AlphaPresentationTelemetry(size_t capacity = 256);

	void Reset(uint64_t generation);
	void RecordSubmission(const AlphaPresentationRecord& record);
	void Observe(const AlphaDxgiPresentationSample& sample);
	AlphaPresentationSnapshot Snapshot() const;
	const AlphaDisplayedFrame& DisplayedFrame() const { return m_displayedFrame; }
	const std::deque<AlphaPresentationRecord>& RecentRecords() const
	{
		return m_records;
	}
	const std::deque<AlphaPresentationRecord>& RecordsForTesting() const
	{
		return RecentRecords();
	}

private:
	void ResetCadence(AlphaPresentationEvidence evidence);

	AlphaDisplayedFrame m_displayedFrame;
	uint64_t m_timingEpoch = 0;
	size_t m_capacity;
	uint64_t m_generation = 0;
	std::deque<AlphaPresentationRecord> m_records;
	AlphaPresentationEvidence m_evidence =
		AlphaPresentationEvidence::Unavailable;
	AlphaPresentationTimingStatus m_timingStatus =
		AlphaPresentationTimingStatus::NoSwapchain;
	int32_t m_frameStatisticsResult = 0;
	uint64_t m_lastSubmittedSequence = 0;
	uint64_t m_lastPresentedSequence = 0;
	uint32_t m_lastPresentId = 0;
	uint32_t m_lastPresentRefresh = 0;
	AlphaDxgiPresentationSample m_lastObservedSample;
	bool m_hasLastObservation = false;
	uint32_t m_duplicateObservations = 0;
	uint32_t m_cadenceSamples = 0;
	uint32_t m_firstSyncRefresh = 0;
	uint32_t m_lastSyncRefresh = 0;
	int64_t m_firstSyncQpc = 0;
	int64_t m_lastSyncQpc = 0;
	int64_t m_qpcFrequency = 0;
	double m_measuredDisplayHz = 0.0;
};
