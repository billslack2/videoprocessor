#include <pch.h>

#include "AlphaPresentationTelemetry.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
	constexpr uint32_t MIN_STABLE_SAMPLES = 8;
	constexpr uint32_t MAX_DUPLICATE_OBSERVATIONS = 16;
	constexpr double MIN_STABLE_SECONDS = 0.25;
	constexpr double MAX_EXPECTED_RATE_RELATIVE_ERROR = 0.01;

	bool MatchesExpectedDisplayRate(double observed, double expected)
	{
		if (expected < 10.0 || expected > 500.0)
			return true;
		return std::isfinite(observed) && observed >= 10.0 &&
			observed <= 500.0 &&
			std::abs(observed - expected) / expected <=
				MAX_EXPECTED_RATE_RELATIVE_ERROR;
	}
}

uint32_t AlphaDisplayedFrame::RefreshesSince(const AlphaDisplayedFrame& previous, int64_t nowQpc) const
{
	if (!previous.presentId || !presentId || presentId != previous.presentId + 1 ||
		!previous.refresh || refresh <= previous.refresh ||
		qpcFrequency != previous.qpcFrequency || previous.displayQpc <= 0 ||
		displayQpc <= previous.displayQpc || displayQpc > nowQpc ||
		displayQpc > previous.ValidUntilQpc() || nowQpc > ValidUntilQpc())
		return 0;
	return refresh - previous.refresh;
}

int64_t AlphaDisplayedFrame::ValidUntilQpc() const
{
	// The OSD shows a recent flip, including between source submissions.
	return displayQpc > 0 && qpcFrequency > 0 &&
		displayQpc <= (std::numeric_limits<int64_t>::max)() - qpcFrequency / 4
		? displayQpc + qpcFrequency / 4 : 0;
}

bool AlphaDisplayedFrame::DelayAt(int64_t hardwareNow, int64_t hardwareFrequency,
	int64_t beforeClockReadQpc, int64_t afterClockReadQpc,
	double& presentMs, double& totalMs) const
{
	if (captureTimestamp < 0 || hardwareNow < captureTimestamp || hardwareFrequency <= 0 ||
		swapEndQpc <= 0 || displayQpc <= 0 || qpcFrequency <= 0 ||
		beforeClockReadQpc < displayQpc || beforeClockReadQpc < swapEndQpc ||
		afterClockReadQpc < beforeClockReadQpc ||
		afterClockReadQpc > ValidUntilQpc() ||
		afterClockReadQpc - beforeClockReadQpc > qpcFrequency / 500)
		return false;

	// The capture clock can have a different origin and frequency from QPC.
	// Bound clock-pair uncertainty to 1 ms either side of the midpoint.
	const int64_t midpoint = beforeClockReadQpc + (afterClockReadQpc - beforeClockReadQpc) / 2;
	const double captureAgeMs = (hardwareNow - captureTimestamp) * 1000.0 / hardwareFrequency;
	totalMs = captureAgeMs - (midpoint - displayQpc) * 1000.0 / qpcFrequency;
	presentMs = (std::max)(int64_t{0}, displayQpc - swapEndQpc) * 1000.0 / qpcFrequency;
	return totalMs >= presentMs;
}

void AlphaOsdDelayEstimate::Submitted(const AlphaPresentationRecord& record,
	int64_t frequency, double targetHz, unsigned queueDepth, uint64_t revision,
	uintptr_t targetMonitor, int64_t slotReadyQpc, double slotWaitMs, uint64_t epoch)
{
	if (!targetMonitor || !std::isfinite(targetHz) || targetHz < 10.0 || targetHz > 500.0 ||
		record.selectedCaptureTimestamp < 0 || record.swapEndQpc <= 0 || frequency <= 0)
	{
		*this = {};
		return;
	}

	const double periodMs = 1000.0 / targetHz;
	const unsigned capacity = (std::max)(1u, queueDepth);
	// Without display phase the average wait to the next refresh is half a period.
	double leadMs = 0.5 * periodMs;
	const bool continuous = monitor == targetMonitor && generation == record.generation &&
		outputRevision == revision && outputEpoch == epoch && !record.frameStatsDisjoint &&
		submission.qpcFrequency == frequency && depth == capacity &&
		std::abs(targetHz - refreshHz) <= targetHz * 0.001 &&
		record.swapEndQpc > submission.swapEndQpc && record.swapEndQpc <= submission.ValidUntilQpc();
	if (continuous)
	{
		// Each submitted buffer consumes a refresh. Elapsed time drains the
		// modeled queue, and the negotiated queue capacity bounds its lead.
		const double elapsedMs = (record.swapEndQpc - submission.swapEndQpc) * 1000.0 / frequency;
		const double queuedMs = (std::min)(presentMs + periodMs - elapsedMs, capacity * periodMs);
		leadMs = (std::max)(leadMs, queuedMs);
	}
	if (!continuous)
	{
		probeDisabled = false;
		probePeakMs = 0;
		lastQueryQpc = 0;
	}
	// A steady one-in/one-out FIFO can be full indefinitely without a burst.
	// Two successive waits a refresh apart suggest that each newly freed
	// slot replaces one of capacity pending presents. A free slot at startup,
	// an expired wait or a source stall cannot establish this phase.
	const bool waited = queueDepth && !record.frameStatsDisjoint &&
		slotReadyQpc > 0 && slotReadyQpc <= record.submitQpc && record.submitQpc <= record.swapEndQpc &&
		slotWaitMs >= periodMs * 0.125 && slotWaitMs <= periodMs * 1.25 &&
		(!continuous || slotReadyQpc > submission.swapEndQpc);
	const double workMs = waited ? (record.swapEndQpc - slotReadyQpc) * 1000.0 / frequency : 0.0;
	const bool usableSlot = waited && workMs < periodMs;
	slotEstimate = false;
	if (continuous && usableSlot && lastWaitQpc > 0 && slotReadyQpc > lastWaitQpc)
	{
		const double spacingMs = (slotReadyQpc - lastWaitQpc) * 1000.0 / frequency;
		if (std::abs(spacingMs - periodMs) <= periodMs * 0.25)
		{
			// Count from the slot wake, subtracting all time through Present
			// exactly once. Never add queue capacity to the prior estimate.
			leadMs = capacity * periodMs - workMs;
			slotEstimate = true;
		}
	}
	// A source stall, new chain, skipped submission or missed slot ends
	// the run of consecutive presents on which the count was based.
	if (!slotEstimate || !record.presentId || !submission.presentId ||
		record.presentId != submission.presentId + 1 ||
		record.swapEndQpc - lastSampleQpc > frequency)
	{
		pending = lastPending = lastSampleId = 0;
		lastSampleQpc = 0;
	}
	if (slotEstimate && pending)
		leadMs += (static_cast<double>(pending) - capacity) * periodMs;
	lastWaitQpc = usableSlot ? slotReadyQpc : 0;
	outputEpoch = epoch;
	// Reuse the clock-pair conversion at the measured end of Present. Add
	// the unobserved wait separately so a prediction is never a DXGI timestamp.
	submission = {record.selectedCaptureTimestamp, record.swapEndQpc, record.swapEndQpc, frequency};
	submission.selectedSource = record.selectedSourceSequence;
	submission.presentId = record.presentId;
	generation = record.generation;
	outputRevision = revision;
	monitor = targetMonitor;
	refreshHz = targetHz;
	depth = capacity;
	presentMs = leadMs;
}

bool AlphaOsdDelayEstimate::NeedsCount() const
{
	return slotEstimate && submission.presentId && !probeDisabled &&
		(!lastQueryQpc || submission.swapEndQpc - lastQueryQpc >= submission.qpcFrequency / 4);
}

void AlphaOsdDelayEstimate::ObserveCount(uint32_t displayedId, double queryMs)
{
	if (!NeedsCount()) return;
	probePeakMs = (std::max)(probePeakMs, queryMs);
	probeDisabled = !std::isfinite(queryMs) || queryMs < 0 || queryMs > 0.5;
	const uint32_t id = submission.presentId;
	const unsigned count = id - displayedId;
	const bool valid = !probeDisabled && displayedId && displayedId < id &&
		count >= depth && count <= depth + 1;
	// Require two samples with identical occupancy and forward progress.
	// Absence, disagreement and stale counts revert to the waitable estimate.
	const unsigned next = valid && lastPending == count && id > lastSampleId ? count : 0;
	presentMs += (static_cast<double>(next ? next : depth) -
		(pending ? pending : depth)) * 1000.0 / refreshHz;
	pending = next;
	lastPending = valid ? count : 0;
	lastQueryQpc = lastSampleQpc = submission.swapEndQpc;
	lastSampleId = id;
}

bool AlphaOsdDelayEstimate::DelayAt(int64_t hardwareNow, int64_t hardwareFrequency,
	int64_t beforeClockReadQpc, int64_t afterClockReadQpc, double& leadMs, double& totalMs) const
{
	double unused = 0.0, captureToSubmitMs = 0.0;
	if (!submission.DelayAt(hardwareNow, hardwareFrequency, beforeClockReadQpc,
		afterClockReadQpc, unused, captureToSubmitMs))
		return false;
	leadMs = presentMs;
	totalMs = captureToSubmitMs + leadMs;
	return true;
}

AlphaPresentationTelemetry::AlphaPresentationTelemetry(size_t capacity)
	: m_capacity(std::max<size_t>(1, capacity))
{
}

void AlphaPresentationTelemetry::Reset(uint64_t generation)
{
	m_generation = generation;
	m_records.clear();
	m_lastSubmittedSequence = 0;
	m_lastPresentedSequence = 0;
	m_lastPresentId = 0;
	m_lastPresentRefresh = 0;
	m_hasLastObservation = false;
	m_duplicateObservations = 0;
	m_timingStatus = AlphaPresentationTimingStatus::NoSwapchain;
	m_frameStatisticsResult = 0;
	ResetCadence(AlphaPresentationEvidence::Unavailable);
}

void AlphaPresentationTelemetry::RecordSubmission(
	const AlphaPresentationRecord& record)
{
	if (record.generation != m_generation)
		Reset(record.generation);

	m_records.push_back(record);
	m_records.back().timingEpoch = m_timingEpoch;
	while (m_records.size() > m_capacity)
		m_records.pop_front();
	m_lastSubmittedSequence = record.sourceSequence;
	if (m_evidence == AlphaPresentationEvidence::Unavailable)
		m_evidence = AlphaPresentationEvidence::Warming;
}

void AlphaPresentationTelemetry::Observe(
	const AlphaDxgiPresentationSample& sample)
{
	if (sample.generation != m_generation)
		Reset(sample.generation);
	m_timingStatus = sample.timingStatus;
	m_frameStatisticsResult = sample.frameStatisticsResult;
	if (sample.disjoint)
	{
		ResetCadence(AlphaPresentationEvidence::Disjoint);
		m_hasLastObservation = false;
		m_duplicateObservations = 0;
		return;
	}
	if (!sample.available || sample.qpcFrequency <= 0 || sample.syncQpc <= 0)
	{
		ResetCadence(AlphaPresentationEvidence::Unavailable);
		m_hasLastObservation = false;
		m_duplicateObservations = 0;
		return;
	}
	// GetFrameStatistics can return the same latest displayed frame on several
	// submissions. It supplies no new cadence interval, but is not a disjoint.
	if (m_hasLastObservation &&
		sample.presentCount == m_lastObservedSample.presentCount &&
		sample.presentRefreshCount == m_lastObservedSample.presentRefreshCount &&
		sample.syncRefreshCount == m_lastObservedSample.syncRefreshCount &&
		sample.syncQpc == m_lastObservedSample.syncQpc &&
		sample.qpcFrequency == m_lastObservedSample.qpcFrequency &&
		sample.expectedDisplayHz == m_lastObservedSample.expectedDisplayHz)
	{
		if (m_duplicateObservations < MAX_DUPLICATE_OBSERVATIONS)
			++m_duplicateObservations;
		if (m_duplicateObservations >= MAX_DUPLICATE_OBSERVATIONS)
			ResetCadence(AlphaPresentationEvidence::Unavailable);
		return;
	}
	m_duplicateObservations = 0;

	if (m_hasLastObservation &&
		(sample.syncRefreshCount <= m_lastObservedSample.syncRefreshCount ||
			sample.syncQpc <= m_lastObservedSample.syncQpc ||
			sample.presentCount < m_lastObservedSample.presentCount ||
			sample.presentRefreshCount <
				m_lastObservedSample.presentRefreshCount))
	{
		ResetCadence(AlphaPresentationEvidence::Disjoint);
		m_hasLastObservation = false;
		return;
	}
	m_lastPresentId = sample.presentCount;
	if (m_cadenceSamples != 0 && sample.expectedDisplayHz >= 10.0)
	{
		const uint32_t intervalRefreshes =
			sample.syncRefreshCount - m_lastSyncRefresh;
		const int64_t intervalQpc = sample.syncQpc - m_lastSyncQpc;
		if (intervalRefreshes > 0 && intervalQpc > 0)
		{
			const double intervalSeconds = static_cast<double>(intervalQpc) /
				static_cast<double>(sample.qpcFrequency);
			const double intervalHz =
				static_cast<double>(intervalRefreshes) / intervalSeconds;
			if (!MatchesExpectedDisplayRate(
				intervalHz, sample.expectedDisplayHz))
			{
				ResetCadence(AlphaPresentationEvidence::Disjoint);
				m_hasLastObservation = false;
				return;
			}
		}
	}

	const AlphaPresentationRecord* exact = nullptr;
	bool ambiguousId = false;
	for (AlphaPresentationRecord& record : m_records)
	{
		if (sample.presentCount != 0 && record.presentId == sample.presentCount)
		{
			ambiguousId = exact != nullptr;
			exact = &record;
		}
		if (!record.presented && record.presentId != 0 &&
			record.presentId <= sample.presentCount)
		{
			record.presented = true;
			record.presentedRefresh = sample.presentRefreshCount;
			record.presentedQpc = sample.syncQpc;
			m_lastPresentedSequence =
				std::max(m_lastPresentedSequence, record.sourceSequence);
			m_lastPresentRefresh = sample.presentRefreshCount;
		}
	}

	if (m_cadenceSamples == 0)
	{
		m_firstSyncRefresh = sample.syncRefreshCount;
		m_firstSyncQpc = sample.syncQpc;
		m_qpcFrequency = sample.qpcFrequency;
	}
	m_lastSyncRefresh = sample.syncRefreshCount;
	m_lastSyncQpc = sample.syncQpc;
	++m_cadenceSamples;
	m_evidence = AlphaPresentationEvidence::Warming;

	const uint32_t refreshDelta = m_lastSyncRefresh - m_firstSyncRefresh;
	const int64_t qpcDelta = m_lastSyncQpc - m_firstSyncQpc;
	const double elapsedSeconds =
		static_cast<double>(qpcDelta) / static_cast<double>(m_qpcFrequency);
	if (m_cadenceSamples >= MIN_STABLE_SAMPLES &&
		refreshDelta > 0 && elapsedSeconds >= MIN_STABLE_SECONDS)
	{
		const double measured =
			static_cast<double>(refreshDelta) / elapsedSeconds;
		if (MatchesExpectedDisplayRate(measured, sample.expectedDisplayHz))
		{
			m_measuredDisplayHz = measured;
			m_evidence = AlphaPresentationEvidence::Stable;
		}
		else
		{
			ResetCadence(AlphaPresentationEvidence::Disjoint);
			m_hasLastObservation = false;
		}
	}
	// DXGI names only the last displayed present. Earlier IDs crossed by its
	// high-water mark have no individual display timestamp.
	m_displayedFrame = {};
	if (exact && !ambiguousId && m_evidence == AlphaPresentationEvidence::Stable &&
		exact->timingEpoch == m_timingEpoch && exact->selectedCaptureTimestamp >= 0 && exact->submitQpc > 0 &&
		exact->swapEndQpc >= exact->submitQpc && m_qpcFrequency == sample.qpcFrequency &&
		m_measuredDisplayHz >= 10.0 && m_measuredDisplayHz <= 500.0)
	{
		const int64_t refreshDelta = static_cast<int64_t>(sample.presentRefreshCount) - sample.syncRefreshCount;
		const double offsetSeconds = refreshDelta / m_measuredDisplayHz;
		if (std::abs(offsetSeconds) <= 0.25)
		{
			const int64_t offset = std::llround(offsetSeconds * m_qpcFrequency);
			if (offset <= 0 || sample.syncQpc <= (std::numeric_limits<int64_t>::max)() - offset)
			{
				const int64_t displayQpc = sample.syncQpc + offset;
				if (displayQpc >= exact->submitQpc)
					m_displayedFrame = {exact->selectedCaptureTimestamp, exact->swapEndQpc,
						displayQpc, m_qpcFrequency, exact->presentId, sample.presentRefreshCount,
						exact->selectedSourceSequence};
			}
		}
	}

	if (m_evidence != AlphaPresentationEvidence::Disjoint)
	{
		m_lastObservedSample = sample;
		m_hasLastObservation = true;
	}
}

AlphaPresentationSnapshot AlphaPresentationTelemetry::Snapshot() const
{
	AlphaPresentationSnapshot snapshot;
	if (m_lastSyncQpc > m_firstSyncQpc && m_qpcFrequency > 0 &&
		m_lastSyncRefresh > m_firstSyncRefresh)
		snapshot.observedDisplayHz = static_cast<double>(m_lastSyncRefresh -
			m_firstSyncRefresh) * static_cast<double>(m_qpcFrequency) /
			static_cast<double>(m_lastSyncQpc - m_firstSyncQpc);
	snapshot.evidence = m_evidence;
	snapshot.timingStatus = m_timingStatus;
	snapshot.frameStatisticsResult = m_frameStatisticsResult;
	snapshot.generation = m_generation;
	snapshot.retainedRecords = m_records.size();
	snapshot.lastSubmittedSequence = m_lastSubmittedSequence;
	snapshot.lastPresentedSequence = m_lastPresentedSequence;
	snapshot.sourceToPresentDebt = m_timingStatus == AlphaPresentationTimingStatus::UnverifiedOutput ? -1 : std::count_if(
		m_records.begin(), m_records.end(),
		[](const AlphaPresentationRecord& record)
		{
			return !record.presented;
		});
	snapshot.lastPresentId = m_lastPresentId;
	snapshot.lastPresentRefresh = m_lastPresentRefresh;
	snapshot.measuredDisplayHz = m_measuredDisplayHz;
	snapshot.cadenceSamples = m_cadenceSamples;
	return snapshot;
}

void AlphaPresentationTelemetry::ResetCadence(
	AlphaPresentationEvidence evidence)
{
	++m_timingEpoch;
	m_displayedFrame = {};
	m_evidence = evidence;
	m_cadenceSamples = 0;
	m_firstSyncRefresh = 0;
	m_lastSyncRefresh = 0;
	m_firstSyncQpc = 0;
	m_lastSyncQpc = 0;
	m_qpcFrequency = 0;
	m_measuredDisplayHz = 0.0;
}
