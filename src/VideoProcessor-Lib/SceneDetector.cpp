#include "pch.h"
#include "SceneDetector.h"

#include <algorithm>
#include <cstdlib>

SceneDetector::Difference SceneDetector::Compare(
	const Signature& a,
	const Signature& b,
	uint16_t threshold)
{
	Difference result;
	uint64_t totalDifference = 0;
	for (size_t i = 0; i < a.luma.size(); ++i)
	{
		const uint16_t difference = static_cast<uint16_t>(std::abs(
			static_cast<int>(a.luma[i]) - static_cast<int>(b.luma[i])));
		totalDifference += difference;
		if (difference >= threshold)
			++result.changedSampleCount;
	}
	result.averageLumaDifference =
		static_cast<uint32_t>(totalDifference / a.luma.size());

	uint64_t intersection = 0;
	uint64_t total = 0;
	for (size_t i = 0; i < a.histogram.size(); ++i)
	{
		intersection += std::min(a.histogram[i], b.histogram[i]);
		total += b.histogram[i];
	}
	if (total > 0)
		result.histogramDistance = static_cast<uint32_t>(1000 - (intersection * 1000) / total);
	return result;
}

// Only paired, contiguous outer rows that remain close to limited-range
// black can explain a jump between histogram bins 0 and 1. Never normalize
// the picture histogram or use these rows to nominate a cut.
size_t SceneDetector::QuietBarRows(const Signature& a, const Signature& b)
{
	if (!a.limitedMotionSequence || !b.limitedMotionSequence ||
		a.limitedMotionSequence != b.limitedMotionSequence + 1)
		return 0;
	for (size_t row = 0; row < Signature::ROWS / 4; ++row)
	{
		for (size_t i = row * Signature::COLUMNS; i < (row + 1) * Signature::COLUMNS; ++i)
		{
			for (size_t j : { i, a.luma.size() - 1 - i })
			{
				const int x = a.luma[j], y = b.luma[j];
				if (std::abs(x - 64) > 4 || std::abs(y - 64) > 4 || std::abs(x - y) > 4)
					return row;
			}
		}
	}
	return Signature::ROWS / 4;
}

size_t SceneDetector::MotionCutBarRows(const Signature& current) const
{
	const size_t rows = QuietBarRows(current, m_previous);
	if (!rows)
		return 0;
	// A pan can move almost every pixel without changing the distribution.
	// The two bins straddling black cannot supply this evidence.
	int histogramChange = 0;
	for (size_t i = 2; i < current.histogram.size(); ++i)
		histogramChange += std::abs(int(current.histogram[i]) - int(m_previous.histogram[i]));
	if (histogramChange * 10 < static_cast<int>(current.luma.size()))
		return 0;

	// A large central menu can also nominate a cut. Require independent
	// picture change along each edge just inside the quiet bars.
	auto changed = [&](size_t start, size_t stride, size_t count) {
		size_t n = 0;
		for (size_t i = start; i < start + stride * count; i += stride)
			if (std::abs(int(current.luma[i]) - int(m_previous.luma[i])) >= 32)
				++n;
		return n * 4 >= count;
	};
	const size_t w = Signature::COLUMNS, h = Signature::ROWS - 2 * rows;
	const size_t first = rows * w;
	return changed(first, 1, w) && changed(first + (h - 1) * w, 1, w) &&
		changed(first, w, h) && changed(first + w - 1, w, h) ? rows : 0;
}

bool SceneDetector::SettledExceptForBarNoise(const Signature& current, const Difference& settling) const
{
	// Recovery can only use an immediate confirmation outside cooldown.
	if (!m_pendingBarRows || m_pendingHardCutFrames != 0 || m_framesUntilNextEvent > 1 ||
		settling.averageLumaDifference > 4 || settling.changedSampleCount > current.luma.size() / 50)
		return false;
	const size_t rows = std::min(m_pendingBarRows, QuietBarRows(current, m_pendingHardCut));
	if (!rows)
		return false;
	// Bound every crossing outside the persistent bars, even when opposing
	// movements cancel in the histogram. Reject continuing picture changes.
	const size_t edge = rows * Signature::COLUMNS;
	const size_t end = current.luma.size() - edge;
	const int pictureSamples = static_cast<int>(end - edge);
	int crossings = 0, direction = 0, net = 0;
	for (size_t i = edge; i < end; ++i)
	{
		const int x = current.luma[i], y = m_pendingHardCut.luma[i];
		crossings += x / 64 != y / 64;
		direction += (x > y) - (x < y);
		net += x - y;
	}
	// A continuing fade can stay within a single bin. Require a balanced
	// noise pattern with less than half a code of overall brightness drift.
	return crossings <= pictureSamples / 20 && std::abs(direction) < pictureSamples / 8 &&
		std::abs(net) * 2 < pictureSamples;
}

void SceneDetector::Reset(uint64_t generation)
{
	m_previous = {};
	m_pendingHardCut = {};
	m_pendingBarRows = 0;
	m_pendingHardCutFrames = 0;
	m_pendingInitialAverageLumaDifference = 0;
	m_pendingInitialChangedSampleCount = 0;
	m_framesUntilNextEvent = 0;
	m_pendingHardCutValid = false;
	m_previousNearBlack = false;
	m_generation = generation;
}

SceneDetectorResult SceneDetector::Analyze(const SceneDetectorInput& input)
{
	SceneDetectorResult result;
	result.sourceSequence = input.sourceSequence;
	result.generation = input.generation;
	if (!input.enabled)
		return result;
	const AnalysisLumaSource* source = input.analysisSource;
	if (source && (!source->IsValid() || source->width != static_cast<int>(input.width) ||
		source->height != static_cast<int>(input.height)))
	{
		result.status = SceneDetectorStatus::Failed;
		return result;
	}
	if (!source && (!input.p010Luma || input.width == 0 || input.height == 0 ||
		input.strideBytes < input.width * sizeof(uint16_t)))
	{
		result.status = SceneDetectorStatus::Failed;
		return result;
	}
	if (m_generation != input.generation)
		Reset(input.generation);

	Signature current;
	if (input.motionCutRecovery && source && source->range == AnalysisLumaRange::Limited)
		current.limitedMotionSequence = input.sourceSequence;
	uint64_t totalLuma = 0;
	size_t darkSampleCount = 0;
	for (size_t row = 0; row < Signature::ROWS; ++row)
	{
		const size_t y = ((row * 2 + 1) * input.height) / (Signature::ROWS * 2);
		for (size_t column = 0; column < Signature::COLUMNS; ++column)
		{
			const size_t x = ((column * 2 + 1) * input.width) / (Signature::COLUMNS * 2);
			uint16_t luma = 0;
			if (source)
			{
				AnalysisLumaSample sample;
				if (!source->Sample(static_cast<int>(x), static_cast<int>(y), sample))
				{
					result.status = SceneDetectorStatus::Failed;
					return result;
				}
				luma = sample.luma;
			}
			else
			{
				const auto* line = reinterpret_cast<const uint16_t*>(
					reinterpret_cast<const uint8_t*>(input.p010Luma) + y * input.strideBytes);
				luma = static_cast<uint16_t>(line[x] >> 6);
			}
			const size_t index = row * Signature::COLUMNS + column;
			current.luma[index] = luma;
			current.histogram[std::min<size_t>(luma / 64, Signature::HISTOGRAM_BINS - 1)]++;
			totalLuma += luma;
			if (luma <= 112)
				++darkSampleCount;
		}
	}

	const size_t sampleCount = current.luma.size();
	result.sampleCount = static_cast<uint32_t>(sampleCount);
	current.averageLuma = static_cast<uint32_t>(totalLuma / sampleCount);
	current.valid = true;
	result.averageLuma = static_cast<uint16_t>(std::min<uint32_t>(1023, current.averageLuma));
	result.status = m_previous.valid ? SceneDetectorStatus::Active : SceneDetectorStatus::Warming;
	const bool nearBlack = current.averageLuma <= 96 && darkSampleCount >= sampleCount * 9 / 10;
	bool sceneEvent = false;

	if (m_previous.valid)
	{
		const Difference immediate = Compare(current, m_previous, 32);
		result.differenceEvaluated = true;
		result.immediateAverageLumaDifference = immediate.averageLumaDifference;
		result.changedSampleCount = immediate.changedSampleCount;
		result.histogramDistance = immediate.histogramDistance;
		result.hardCutCandidate = m_pendingHardCutValid;
		if (m_pendingHardCutValid)
		{
			const Difference settling = Compare(current, m_pendingHardCut, 24);
			const bool settled = settling.averageLumaDifference <= 64 &&
				settling.changedSampleCount <= sampleCount * 50 / 100 &&
				(settling.histogramDistance <= 140 ||
					(!nearBlack && SettledExceptForBarNoise(current, settling))) &&
				static_cast<uint64_t>(settling.averageLumaDifference) * 100 <=
					static_cast<uint64_t>(m_pendingInitialAverageLumaDifference) * 80 &&
				static_cast<uint64_t>(settling.changedSampleCount) * 100 <=
					static_cast<uint64_t>(m_pendingInitialChangedSampleCount) * 85;
			if (settled)
			{
				sceneEvent = true;
				result.hardCutConfirmed = true;
				result.eventFramesBack = static_cast<uint8_t>(m_pendingHardCutFrames + 1);
				m_pendingHardCutValid = false;
				m_pendingHardCutFrames = 0;
			}
			else if (++m_pendingHardCutFrames >= 4)
			{
				m_pendingHardCutValid = false;
				m_pendingHardCutFrames = 0;
				m_pendingInitialAverageLumaDifference = 0;
				m_pendingInitialChangedSampleCount = 0;
			}
		}
		const bool broadSpatialChange = immediate.averageLumaDifference >= 44 &&
			immediate.changedSampleCount >= sampleCount * 45 / 100;
		const bool hardSceneCut = broadSpatialChange &&
			(immediate.histogramDistance >= 55 || immediate.averageLumaDifference >= 64);
		result.hardCutCandidate = result.hardCutCandidate || hardSceneCut;
		if (hardSceneCut && !sceneEvent && !m_pendingHardCutValid)
		{
			// Require a strong cut independent of histogram evidence, with
			// the same quiet bars already present before the cut.
			m_pendingBarRows = current.limitedMotionSequence && immediate.averageLumaDifference >= 64
				? MotionCutBarRows(current) : 0;
			m_pendingHardCut = current;
			m_pendingHardCutValid = true;
			m_pendingHardCutFrames = 0;
			m_pendingInitialAverageLumaDifference = immediate.averageLumaDifference;
			m_pendingInitialChangedSampleCount = immediate.changedSampleCount;
		}
	}

	result.nearBlackEntry = nearBlack && !m_previousNearBlack;
	if (result.nearBlackEntry)
	{
		sceneEvent = true;
		m_pendingHardCutValid = false;
		m_pendingHardCutFrames = 0;
		m_pendingInitialAverageLumaDifference = 0;
		m_pendingInitialChangedSampleCount = 0;
	}
	m_previousNearBlack = nearBlack;
	if (m_framesUntilNextEvent > 0)
		--m_framesUntilNextEvent;
	if (sceneEvent && m_framesUntilNextEvent > 0)
		sceneEvent = false;
	m_previous = current;

	if (sceneEvent)
	{
		const uint64_t duration = std::max<uint64_t>(1, input.frameDuration);
		const uint64_t cooldown = (20000000ULL + duration - 1) / duration;
		m_framesUntilNextEvent = static_cast<uint32_t>(std::min<uint64_t>(cooldown, 300));
		result.safeBoundary = true;
		result.eventId = ++m_nextEventId;
	}
	return result;
}
