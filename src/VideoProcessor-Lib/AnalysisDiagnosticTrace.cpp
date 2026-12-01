#include <pch.h>

#include "AnalysisDiagnosticTrace.h"
#include <DebugLog.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <Windows.h>

namespace
{
	std::atomic<AnalysisDiagnosticTrace::RecordSink> g_recordSink{ nullptr };
	std::atomic<AnalysisDiagnosticTrace::FrameSink> g_frameSink{ nullptr };
	std::atomic<AnalysisDiagnosticTrace::FrameCaptureActiveCallback> g_activeCallback{ nullptr };
	std::atomic<void*> g_sinkContext{ nullptr };
	std::atomic<AnalysisDiagnosticTrace::DolbyBodySink> g_dolbyBodySink{ nullptr };
	std::atomic<uint64_t> g_directorySequence{ 0 };

	void WriteJsonString(std::ostream& output, const char* value)
	{
		output << '"';
		if (value != nullptr)
		{
			for (const unsigned char* current =
				reinterpret_cast<const unsigned char*>(value); *current != 0; ++current)
			{
				switch (*current)
				{
				case '"': output << "\\\""; break;
				case '\\': output << "\\\\"; break;
				case '\b': output << "\\b"; break;
				case '\f': output << "\\f"; break;
				case '\n': output << "\\n"; break;
				case '\r': output << "\\r"; break;
				case '\t': output << "\\t"; break;
				default:
					if (*current < 0x20)
						output << "\\u00" << std::hex << std::setw(2) <<
							std::setfill('0') << static_cast<unsigned>(*current) <<
							std::dec << std::setfill(' ');
					else
						output << static_cast<char>(*current);
					break;
				}
			}
		}
		output << '"';
	}

	std::string DefaultOutputRoot()
	{
		char exePath[MAX_PATH] = {};
		const DWORD length = GetModuleFileNameA(nullptr, exePath, MAX_PATH);
		if (length == 0 || length >= MAX_PATH)
			return "logs";
		std::string path(exePath, length);
		const size_t lastSlash = path.find_last_of("\\/");
		if (lastSlash != std::string::npos)
			return path.substr(0, lastSlash + 1) + "logs";
		return "logs";
	}

	// Called only by the background writer. The output directory may not yet
	// exist, so check its nearest existing ancestor without creating anything.
	bool TryGetCaptureFreeBytes(std::string directory, uint64_t& available) noexcept
	{
		try {
			while (!directory.empty()) {
				const DWORD attrs = GetFileAttributesA(directory.c_str());
				if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
					ULARGE_INTEGER bytes{};
					if (!GetDiskFreeSpaceExA(directory.c_str(), &bytes, nullptr, nullptr)) return false;
					available = bytes.QuadPart;
					return true;
				}
				const size_t slash = directory.find_last_of("\\/");
				if (slash == std::string::npos || slash == 0) return false;
				const std::string parent = slash == 2 && directory.size() > 2 && directory[1] == ':'
					? directory.substr(0, 3) : directory.substr(0, slash);
				if (parent == directory) return false;
				directory = parent;
			}
		} catch (...) {}
		return false;
	}

	std::string ToUtf8(const std::string& value)
	{
		const int wideLength = MultiByteToWideChar(
			CP_ACP, 0, value.c_str(), -1, nullptr, 0);
		if (wideLength <= 0 || wideLength > MAX_PATH * 4)
			return {};
		wchar_t wide[MAX_PATH * 4] = {};
		if (MultiByteToWideChar(
			CP_ACP, 0, value.c_str(), -1, wide, wideLength) <= 0)
			return {};
		const int utf8Length = WideCharToMultiByte(
			CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
		if (utf8Length <= 0 || utf8Length > MAX_PATH * 8)
			return {};
		char utf8[MAX_PATH * 8] = {};
		if (WideCharToMultiByte(
			CP_UTF8, 0, wide, -1, utf8, utf8Length, nullptr, nullptr) <= 0)
			return {};
		return utf8;
	}

	bool EnsureDirectoryTree(const std::string& directory)
	{
		if (directory.empty())
			return false;
		const DWORD attributes = GetFileAttributesA(directory.c_str());
		if (attributes != INVALID_FILE_ATTRIBUTES)
			return (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

		if (directory.size() == 2 && directory[1] == ':')
			return true;
		const size_t separator = directory.find_last_of("\\/");
		if (separator != std::string::npos)
		{
			std::string parent = directory.substr(0, separator);
			if (parent.size() == 2 && parent[1] == ':')
				parent.push_back('\\');
			if (!parent.empty() && parent != directory &&
				!EnsureDirectoryTree(parent))
				return false;
		}
		if (CreateDirectoryA(directory.c_str(), nullptr))
			return true;
		const DWORD error = GetLastError();
		const DWORD retryAttributes = GetFileAttributesA(directory.c_str());
		return error == ERROR_ALREADY_EXISTS &&
			retryAttributes != INVALID_FILE_ATTRIBUTES &&
			(retryAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	}
}

AnalysisDiagnosticTrace::AnalysisDiagnosticTrace()
	: AnalysisDiagnosticTrace(AnalysisDiagnosticTraceOptions{})
{
}

AnalysisDiagnosticTrace::AnalysisDiagnosticTrace(
	const AnalysisDiagnosticTraceOptions& options)
	: m_options(options),
	m_captureRecordLimit(options.maxCaptureRecords > MAX_CAPTURE_RECORDS ?
		MAX_CAPTURE_RECORDS : options.maxCaptureRecords),
	m_preRollMs(options.preRollMs),
	m_captureMs(options.captureMs)
{
	if (m_preRollMs > 60000)
		m_preRollMs = 60000;
	if (m_captureMs == 0)
		m_captureMs = 1;
	if (m_captureMs > 120000)
		m_captureMs = 120000;

	m_writer = std::thread(&AnalysisDiagnosticTrace::WriterThreadProc, this);
	std::unique_lock<std::mutex> lock(m_mutex);
	m_changed.wait(lock, [this]() {
		return m_writerReady.load(std::memory_order_acquire);
	});
}

AnalysisDiagnosticTrace::~AnalysisDiagnosticTrace()
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_recording.exchange(false, std::memory_order_acq_rel))
			m_captureStopSequence = m_nextSequence;
		m_shutdownRequested = true;
	}
	m_changed.notify_all();
	if (m_writer.joinable())
		m_writer.join();

	for (;;)
	{
		QueuedFrame frame;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_frameCount == 0)
				break;
			frame = m_frameQueue[m_frameHead];
			m_frameHead = (m_frameHead + 1) % FRAME_QUEUE_CAPACITY;
			--m_frameCount;
		}
		if (frame.retainedOwner != nullptr && frame.releaseOwner != nullptr)
			frame.releaseOwner(frame.retainedOwner);
	}
}

AnalysisDiagnosticTrace& AnalysisDiagnosticTrace::Instance()
{
	static AnalysisDiagnosticTrace trace;
	return trace;
}

void AnalysisDiagnosticTrace::SetDolbyBodySink(DolbyBodySink sink) noexcept
{
	g_dolbyBodySink.store(sink, std::memory_order_release);
}

void AnalysisDiagnosticTrace::SampleDolbyBody(uint64_t sourceFrame, const uint8_t* body, size_t length) noexcept
{
	if (auto sink = g_dolbyBodySink.load(std::memory_order_acquire))
		sink(sourceFrame, body, length);
}

void AnalysisDiagnosticTrace::TrySampleDolbyBody(uint64_t sourceFrame, const uint8_t* body, size_t length) noexcept
{
	if (!m_dolbySamplePending.load(std::memory_order_acquire) || !body || !length || length > m_dolbyBody.size())
		return;
	std::unique_lock<std::mutex> lock(m_mutex, std::try_to_lock);
	if (!lock || !m_dolbySamplePending.load(std::memory_order_relaxed) || !IsRecording())
		return;
	std::copy_n(body, length, m_dolbyBody.begin());
	m_dolbyBodyLength = length;
	m_dolbySourceFrame = sourceFrame;
	m_dolbySamplePending.store(false, std::memory_order_release);
}

void AnalysisDiagnosticTrace::SetExternalSinks(
	void* context,
	RecordSink recordSink,
	FrameSink frameSink,
	FrameCaptureActiveCallback activeCallback) noexcept
{
	g_sinkContext.store(context, std::memory_order_release);
	g_frameSink.store(frameSink, std::memory_order_release);
	g_activeCallback.store(activeCallback, std::memory_order_release);
	g_recordSink.store(recordSink, std::memory_order_release);
}

void AnalysisDiagnosticTrace::ClearExternalSinks() noexcept
{
	g_dolbyBodySink.store(nullptr, std::memory_order_release);
	g_recordSink.store(nullptr, std::memory_order_release);
	g_frameSink.store(nullptr, std::memory_order_release);
	g_activeCallback.store(nullptr, std::memory_order_release);
	g_sinkContext.store(nullptr, std::memory_order_release);
}

void AnalysisDiagnosticTrace::Emit(
	const AnalysisDiagnosticRecordV1& record) noexcept
{
	const RecordSink sink = g_recordSink.load(std::memory_order_acquire);
	if (sink == nullptr)
		return;
	try
	{
		sink(g_sinkContext.load(std::memory_order_acquire), &record);
	}
	catch (...)
	{
	}
}

void AnalysisDiagnosticTrace::EmitFrame(
	const AnalysisDiagnosticFramePacketV1& frame) noexcept
{
	if (!FramesActive())
		return;
	const FrameSink sink = g_frameSink.load(std::memory_order_acquire);
	if (sink == nullptr)
		return;
	try
	{
		sink(g_sinkContext.load(std::memory_order_acquire), &frame);
	}
	catch (...)
	{
	}
}

bool AnalysisDiagnosticTrace::FramesActive() noexcept
{
	const FrameCaptureActiveCallback active =
		g_activeCallback.load(std::memory_order_acquire);
	if (active == nullptr)
		return false;
	try
	{
		return active(g_sinkContext.load(std::memory_order_acquire));
	}
	catch (...)
	{
		return false;
	}
}

void AnalysisDiagnosticTrace::SetProducerAvailable(
	bool connected,
	bool frameCaptureSupported) noexcept
{
	m_frameCaptureSupported.store(
		connected && frameCaptureSupported, std::memory_order_release);
	m_producerConnected.store(connected, std::memory_order_release);
}

void AnalysisDiagnosticTrace::Submit(
	const AnalysisDiagnosticRecordV1& input) noexcept
{
	if ((input.schemaVersion != 0 &&
		input.schemaVersion != RECORD_SCHEMA_VERSION) ||
		(input.structSize != 0 &&
			input.structSize < sizeof(AnalysisDiagnosticRecordV1)))
	{
		m_droppedRecords.fetch_add(1, std::memory_order_relaxed);
		return;
	}

	const bool autoFraming = m_autoFramingCapture.load(std::memory_order_acquire) &&
		std::strncmp(input.stage, "possible-framing-incident", sizeof(input.stage)) == 0;
	std::unique_lock<std::mutex> lock(m_mutex, std::try_to_lock);
	if (!lock.owns_lock())
	{
		m_droppedRecords.fetch_add(1, std::memory_order_relaxed);
		if (autoFraming) {
			if (!m_autoFramingDroppedIdentityLock.test_and_set(std::memory_order_acquire)) {
				m_autoFramingDroppedIdentity = input;
				m_autoFramingDroppedIdentityValid = true;
				m_autoFramingDroppedIdentityLock.clear(std::memory_order_release);
			}
			m_autoFramingDropped.fetch_add(1, std::memory_order_release);
			m_changed.notify_one();
		}
		return;
	}
	if (m_recording.load(std::memory_order_acquire) &&
		NowMs() >= m_captureDeadlineMs.load(std::memory_order_acquire))
	{
		m_recording.store(false, std::memory_order_release);
		m_captureStopSequence = m_nextSequence;
	}

	AnalysisDiagnosticRecordV1 record = input;
	record.structSize = sizeof(record);
	record.schemaVersion = RECORD_SCHEMA_VERSION;
	record.recordSequence = ++m_nextSequence;
	if (record.timestampNs == 0)
	{
		record.timestampNs = static_cast<uint64_t>(
			std::chrono::duration_cast<std::chrono::nanoseconds>(
				std::chrono::steady_clock::now().time_since_epoch()).count());
	}
	record.stage[sizeof(record.stage) - 1] = '\0';
	record.detail[sizeof(record.detail) - 1] = '\0';
	record.reason[sizeof(record.reason) - 1] = '\0';

	const bool recording = m_recording.load(std::memory_order_acquire);
	const bool captureEligible = recording &&
		m_captureAcceptedRecords < m_captureSessionRecordLimit;
	if (recording)
	{
		if (captureEligible)
			++m_captureAcceptedRecords;
		else
			m_droppedRecords.fetch_add(1, std::memory_order_relaxed);
	}

	if (autoFraming) {
		++m_autoFramingTriggered;
		const bool wantFrames = m_autoFramingIncludeFrames.load(std::memory_order_acquire);
		if (m_autoFramingPending) {
			++m_autoFramingCoalesced;
			m_autoFramingLastSuppressed = record;
			m_autoFramingLastSuppressedReason = "coalesced-pending";
			m_autoFramingReportPending = true;
		} else if (m_recording.load(std::memory_order_acquire) || m_captureRequested) {
			// Keep the current capture, attaching at most its first incident.
			++m_autoFramingBusy;
			if (!m_captureAutoFraming) {
				m_captureAutoFraming = true;
				m_captureAutoFramingTrigger = record;
				m_captureAutoFramingFramesRequested = wantFrames;
				if (wantFrames && !m_includeFrames.load(std::memory_order_acquire))
					m_captureAutoFramingFrameFallback = "existing-capture-metadata-only";
				m_autoFramingLastMs = NowMs();
				++m_autoFramingCount;
			} else ++m_autoFramingCoalesced;
			m_autoFramingLastSuppressed = record;
			m_autoFramingLastSuppressedReason = "existing-capture";
			m_autoFramingReportPending = true;
		} else if (m_captureInProgress.load(std::memory_order_acquire)) {
			++m_autoFramingBusy;
			m_autoFramingLastSuppressed = record;
			m_autoFramingLastSuppressedReason = "writer-busy";
			m_autoFramingReportPending = true;
		} else if (m_options.maxAutoFramingCaptures &&
			m_autoFramingCount >= m_options.maxAutoFramingCaptures) {
			++m_autoFramingLimit;
			m_autoFramingLastSuppressed = record;
			m_autoFramingLastSuppressedReason = "session-limit";
			m_autoFramingReportPending = true;
		} else if (m_autoFramingLastMs &&
			NowMs() - m_autoFramingLastMs < m_options.autoFramingCooldownMs) {
			++m_autoFramingCooldown;
			m_autoFramingLastSuppressed = record;
			m_autoFramingLastSuppressedReason = "cooldown";
			m_autoFramingReportPending = true;
		} else {
			m_autoFramingPending = true;
			m_autoFramingPendingTrigger = record;
			m_autoFramingPendingFrames = wantFrames;
		}
	}
	// A framing request accepted into the pending slot or attached to an
	// active capture can coalesce overlapping raster work. Records remain
	// best-effort and bounded. Do not clear legacy work for a suppressed event.
	if (autoFraming && AnalysisDiagnosticScheduling::ShouldCoalesceLegacyRaster(
		m_autoRasterPending, m_autoFramingPending,
		m_recording.load(std::memory_order_acquire), m_captureRequested))
		m_autoRasterPending = false;
	const size_t historyCapacity = std::min(
		m_options.maxRecordHistory, RECORD_HISTORY_CAPACITY);
	if (historyCapacity == 0)
	{
		m_droppedRecords.fetch_add(1, std::memory_order_relaxed);
		lock.unlock();
		m_changed.notify_one();
		return;
	}
	if (record.recordSequence > historyCapacity)
		++m_historyOverwrites;
	StoredRecord& slot = m_history[(record.recordSequence - 1) % historyCapacity];
	slot.record = record;
	slot.receivedMs = NowMs();
	slot.captureEligible = captureEligible;

	if (m_autoRasterCapture.load(std::memory_order_acquire) &&
		strcmp(record.stage, "auto-raster-incident") == 0 &&
		AnalysisDiagnosticScheduling::MayQueueLegacyRaster(
			m_autoFramingPending, m_captureRequested, m_captureAutoFraming,
			m_recording.load(std::memory_order_acquire),
			m_captureInProgress.load(std::memory_order_acquire)) &&
		m_autoRasterCount < 3 &&
		(m_autoRasterLastMs == 0 || NowMs() - m_autoRasterLastMs >= 60000))
		m_autoRasterPending = true;
	lock.unlock();
	m_changed.notify_one();
}

void AnalysisDiagnosticTrace::SubmitFrame(
	const AnalysisDiagnosticFramePacketV1& input) noexcept
{
	if ((input.schemaVersion != 0 &&
		input.schemaVersion != FRAME_SCHEMA_VERSION) ||
		(input.structSize != 0 &&
			input.structSize < sizeof(AnalysisDiagnosticFramePacketV1)) ||
		input.data == nullptr || input.dataBytes == 0 ||
		input.ownerContext == nullptr || input.retainOwner == nullptr ||
		input.releaseOwner == nullptr)
	{
		m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
		return;
	}

	std::unique_lock<std::mutex> lock(m_mutex, std::try_to_lock);
	if (!lock.owns_lock())
	{
		m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	if (!m_recording.load(std::memory_order_acquire) ||
		NowMs() >= m_captureDeadlineMs.load(std::memory_order_acquire) ||
		!m_includeFrames.load(std::memory_order_acquire) ||
		!m_producerConnected.load(std::memory_order_acquire) ||
		!m_frameCaptureSupported.load(std::memory_order_acquire))
	{
		m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
		return;
	}

	const uint64_t maxPacketBytes = std::min(m_options.maxFrameBytes, MAX_FRAME_BYTES);
	const uint64_t maxCaptureBytes = std::min(
		m_options.maxCaptureFrameBytes, MAX_CAPTURE_FRAME_BYTES);
	const size_t maxOutstanding = std::min(
		m_options.maxOutstandingFrames, FRAME_QUEUE_CAPACITY);
	const uint64_t autoFrameLimit = m_options.maxAutoFramingFrames;
	const uint64_t autoByteLimit = std::min(m_options.maxAutoFramingFrameBytes, maxCaptureBytes);
	const uint64_t lifetimeAutoLimit = m_options.maxAutoFramingLifetimeFrameBytes;
	const bool lifetimeAutoExceeded = m_captureAutoFramingOwned &&
		(m_autoFramingLifetimeFrameBudgetExhausted || input.dataBytes > lifetimeAutoLimit ||
		 m_autoFramingFrameBytes > lifetimeAutoLimit - input.dataBytes);
	const bool autoCaptureLimitExceeded = m_captureAutoFramingOwned &&
		(m_captureFrameIndex >= autoFrameLimit || input.dataBytes > autoByteLimit ||
		 m_captureFrameBytes > autoByteLimit - input.dataBytes);
	if (autoCaptureLimitExceeded) m_captureAutoFrameLimitHit = true;
	if ((m_captureAutoFramingOwned && (autoCaptureLimitExceeded || lifetimeAutoExceeded)) ||
		input.dataBytes > maxPacketBytes ||
		input.dataBytes > maxCaptureBytes ||
		m_captureFrameBytes > maxCaptureBytes - input.dataBytes ||
		m_outstandingFrames >= maxOutstanding ||
		m_frameCount >= FRAME_QUEUE_CAPACITY)
	{
		m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
		if (lifetimeAutoExceeded && !m_captureAutoFrameBudgetNoted) {
			m_autoFramingLifetimeFrameBudgetExhausted = true;
			m_captureAutoFrameBudgetNoted = true;
			++m_autoFramingFrameBudgetExhausted;
			m_autoFramingReportPending = true;
		}
		return;
	}

	void* retainedOwner = nullptr;
	try
	{
		retainedOwner = input.retainOwner(input.ownerContext);
	}
	catch (...)
	{
		retainedOwner = nullptr;
	}
	if (retainedOwner == nullptr)
	{
		m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
		return;
	}

	QueuedFrame queued;
	queued.metadata = input;
	queued.metadata.structSize = sizeof(queued.metadata);
	queued.metadata.schemaVersion = FRAME_SCHEMA_VERSION;
	queued.metadata.ownerContext = nullptr;
	queued.metadata.retainOwner = nullptr;
	queued.metadata.releaseOwner = nullptr;
	queued.retainedOwner = retainedOwner;
	queued.releaseOwner = input.releaseOwner;
	queued.captureIndex = ++m_captureFrameIndex;

	const size_t tail = (m_frameHead + m_frameCount) % FRAME_QUEUE_CAPACITY;
	m_frameQueue[tail] = queued;
	++m_frameCount;
	++m_outstandingFrames;
	m_captureFrameBytes += input.dataBytes;
	if (m_captureAutoFramingOwned) {
		if (m_captureFrameIndex >= autoFrameLimit || m_captureFrameBytes >= autoByteLimit)
			m_captureAutoFrameLimitHit = true;
		m_autoFramingFrameBytes += input.dataBytes;
		if (m_autoFramingFrameBytes >= lifetimeAutoLimit)
			m_autoFramingLifetimeFrameBudgetExhausted = true;
	}
	lock.unlock();
	m_changed.notify_one();
}

bool AnalysisDiagnosticTrace::IsFrameCaptureActive() const noexcept
{
	return m_recording.load(std::memory_order_acquire) &&
		NowMs() < m_captureDeadlineMs.load(std::memory_order_acquire) &&
		m_includeFrames.load(std::memory_order_acquire) &&
		m_producerConnected.load(std::memory_order_acquire) &&
		m_frameCaptureSupported.load(std::memory_order_acquire);
}

bool AnalysisDiagnosticTrace::IsRecording() const noexcept
{
	return m_recording.load(std::memory_order_acquire) &&
		NowMs() < m_captureDeadlineMs.load(std::memory_order_acquire);
}

AnalysisDiagnosticCaptureResult AnalysisDiagnosticTrace::StartCapture(
	bool includeFrames, bool sampleDolbyBody, bool automaticFraming)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	const uint64_t now = NowMs();
	if (m_recording.load(std::memory_order_acquire) &&
		now >= m_captureDeadlineMs.load(std::memory_order_acquire))
	{
		m_recording.store(false, std::memory_order_release);
		m_captureStopSequence = m_nextSequence;
	}
	if (m_recording.load(std::memory_order_acquire) || m_captureRequested)
		return AnalysisDiagnosticCaptureResult::AlreadyRecording;
	if (m_captureInProgress.load(std::memory_order_acquire))
		return AnalysisDiagnosticCaptureResult::Busy;
	if (!m_writerReady.load(std::memory_order_acquire) || m_shutdownRequested)
		return AnalysisDiagnosticCaptureResult::Busy;
	if (!m_producerConnected.load(std::memory_order_acquire))
		return AnalysisDiagnosticCaptureResult::NoProducer;
	if (includeFrames &&
		!m_frameCaptureSupported.load(std::memory_order_acquire))
		return AnalysisDiagnosticCaptureResult::FrameCaptureUnavailable;

	const uint64_t oldestAllowed = now > m_preRollMs ? now - m_preRollMs : 0;
	m_preRoll.clear();
	const size_t historyCapacity = std::min(
		m_options.maxRecordHistory, RECORD_HISTORY_CAPACITY);
	const uint64_t firstSequence = m_nextSequence > historyCapacity ?
		m_nextSequence - historyCapacity + 1 : 1;
	for (uint64_t sequence = firstSequence;
		sequence <= m_nextSequence && historyCapacity != 0; ++sequence)
	{
		const StoredRecord& slot = m_history[(sequence - 1) % historyCapacity];
		if (slot.record.recordSequence == sequence &&
			slot.receivedMs >= oldestAllowed)
			m_preRoll.push_back(slot.record);
	}

	// Reserve at least half of an automatic capture's budget for records
	// after the trigger. The trigger itself is independently in the summary.
	const size_t sessionRecordLimit = automaticFraming ?
		std::min(m_captureRecordLimit, m_options.maxAutoFramingRecords) : m_captureRecordLimit;
	const size_t preRollLimit = automaticFraming ? sessionRecordLimit / 2 : sessionRecordLimit;
	if (m_preRoll.size() > preRollLimit)
	{
		const size_t removeCount = m_preRoll.size() - preRollLimit;
		m_preRoll.erase(m_preRoll.begin(), m_preRoll.begin() + removeCount);
		m_droppedRecords.fetch_add(removeCount, std::memory_order_relaxed);
	}

	m_dolbyBodyLength = 0;
	m_dolbySamplePending.store(sampleDolbyBody, std::memory_order_release);
	m_captureDirectory = MakeCaptureDirectory();
	m_captureStartSequence = m_nextSequence + 1;
	m_captureStopSequence = 0;
	m_captureDeadlineMs.store(now + m_captureMs, std::memory_order_release);
	m_captureAcceptedRecords = m_preRoll.size();
	m_captureSessionRecordLimit = sessionRecordLimit;
	m_captureFrameBytes = 0;
	m_captureFrameIndex = 0;
	m_captureBeginDroppedFrames = m_droppedFrames.load(std::memory_order_relaxed);
	m_captureAutoFraming = false;
	m_captureAutoFramingOwned = automaticFraming;
	m_captureAutoFrameBudgetNoted = false;
	m_captureAutoFrameLimitHit = false;
	m_captureAutoFramingFramesRequested = false;
	m_captureAutoFramingFrameFallback = "none";
	m_captureAutoFramingTrigger = {};
	// If a manual capture won the race, associate the waiting incident with it.
	if (m_autoFramingPending) {
		m_captureAutoFraming = true;
		m_captureAutoFramingTrigger = m_autoFramingPendingTrigger;
		m_captureAutoFramingFramesRequested = m_autoFramingPendingFrames;
		if (!automaticFraming && m_autoFramingPendingFrames && !includeFrames)
			m_captureAutoFramingFrameFallback = "existing-capture-metadata-only";
		m_autoFramingPending = false;
		if (!automaticFraming) ++m_autoFramingCoalesced;
		m_autoFramingLastMs = now;
		++m_autoFramingCount;
	}
	m_recordsWritten = 0;
	m_framesWritten = 0;
	m_frameBytesWritten = 0;
	m_includeFrames.store(includeFrames, std::memory_order_release);
	m_recording.store(true, std::memory_order_release);
	m_captureRequested = true;
	m_changed.notify_one();
	return AnalysisDiagnosticCaptureResult::Started;
}

void AnalysisDiagnosticTrace::StopCapture() noexcept
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_recording.exchange(false, std::memory_order_acq_rel))
			m_captureStopSequence = m_nextSequence;
	}
	m_changed.notify_all();
}

AnalysisDiagnosticTraceStatus AnalysisDiagnosticTrace::Status() const
{
	AnalysisDiagnosticTraceStatus status;
	std::lock_guard<std::mutex> lock(m_mutex);
	status.recording = m_recording.load(std::memory_order_acquire) &&
		NowMs() < m_captureDeadlineMs.load(std::memory_order_acquire);
	status.includeFrames = m_includeFrames.load(std::memory_order_acquire);
	status.producerConnected = m_producerConnected.load(std::memory_order_acquire);
	status.frameCaptureSupported =
		m_frameCaptureSupported.load(std::memory_order_acquire);
	status.writerReady = m_writerReady.load(std::memory_order_acquire);
	status.captureWriting = m_captureInProgress.load(std::memory_order_acquire) ||
		m_captureRequested;
	status.recordsWritten = m_recordsWritten;
	status.framesWritten = m_framesWritten;
	status.frameBytesWritten = m_frameBytesWritten;
	status.droppedRecords = m_droppedRecords.load(std::memory_order_relaxed);
	status.droppedFrames = m_droppedFrames.load(std::memory_order_relaxed);
	status.historyOverwrites = m_historyOverwrites;
	status.writeFailures = m_writeFailures;
	status.autoFramingTriggered = m_autoFramingTriggered;
	status.autoFramingCoalesced = m_autoFramingCoalesced;
	status.autoFramingBusy = m_autoFramingBusy;
	status.autoFramingCooldown = m_autoFramingCooldown;
	status.autoFramingLimit = m_autoFramingLimit;
	status.autoFramingStartFailures = m_autoFramingStartFailures;
	status.autoFramingDropped = m_autoFramingDropped.load(std::memory_order_relaxed);
	status.autoFramingFrameBudgetExhausted = m_autoFramingFrameBudgetExhausted;
	status.autoFramingFrameBytes = m_autoFramingFrameBytes;
	status.autoFramingLifetimeFrameBudgetExhausted = m_autoFramingLifetimeFrameBudgetExhausted;
	status.autoFramingDiskGuardFailures = m_autoFramingDiskGuardFailures;

	if (!m_captureDirectory.empty())
	{
		const std::string utf8Path = ToUtf8(m_captureDirectory);
		if (!utf8Path.empty() && utf8Path.size() < sizeof(status.outputPath))
			std::copy(utf8Path.begin(), utf8Path.end(), status.outputPath);
	}
	return status;
}

void AnalysisDiagnosticTrace::WriterThreadProc()
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_writerReady.store(true, std::memory_order_release);
	}
	m_changed.notify_all();

	for (;;)
	{
		std::string directory;
		std::vector<AnalysisDiagnosticRecordV1> preRoll;
		uint64_t firstSequence = 0;
		uint64_t deadlineMs = 0;
		bool includeFrames = false;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			m_changed.wait(lock, [this]() {
				return m_captureRequested || m_autoRasterPending || m_autoFramingPending ||
					m_autoFramingReportPending || m_autoFramingDropped.load(std::memory_order_relaxed) != m_autoFramingReportedDropped || m_shutdownRequested;
			});
			if (m_shutdownRequested && !m_captureRequested)
				break;
			if (m_autoFramingPending && !m_captureRequested) {
				const AnalysisDiagnosticRecordV1 trigger = m_autoFramingPendingTrigger;
				const bool requestedFrames = m_autoFramingPendingFrames;
				const bool frameBudgetExhausted = requestedFrames &&
					(m_autoFramingLifetimeFrameBudgetExhausted ||
					 m_autoFramingFrameBytes >= m_options.maxAutoFramingLifetimeFrameBytes);
				if (frameBudgetExhausted) {
					++m_autoFramingFrameBudgetExhausted;
					m_autoFramingReportPending = true;
				}
				// Leave pending set until StartCapture atomically consumes it. A
				// concurrent manual capture can then attach this exact trigger.
				lock.unlock();
				uint64_t freeBytes = 0;
				const std::string outputRoot = m_options.outputRoot.empty() ? DefaultOutputRoot() : m_options.outputRoot;
				const bool freeKnown = TryGetCaptureFreeBytes(outputRoot, freeBytes);
				const uint64_t floor = m_options.minAutoFramingFreeBytes;
				const uint64_t metadataReserve = m_options.autoFramingMetadataReserveBytes;
				const bool metadataFits = freeKnown && freeBytes >= floor && freeBytes - floor >= metadataReserve;
				if (!metadataFits) {
					lock.lock();
					if (m_captureAutoFraming && m_captureAutoFramingTrigger.recordSequence == trigger.recordSequence &&
						(m_recording.load(std::memory_order_acquire) || m_captureRequested)) {
						DebugLog::Log("Automatic framing diagnostic: coalesced path=%s record=%llu source=%llu",
							m_captureDirectory.c_str(), trigger.recordSequence, trigger.acceptedSequence);
					} else {
						m_autoFramingPending = false;
						++m_autoFramingDiskGuardFailures;
						++m_autoFramingStartFailures;
						m_autoFramingLastSuppressed = trigger;
						m_autoFramingLastSuppressedReason = freeKnown ? "disk-insufficient" : "disk-unknown";
						m_autoFramingReportPending = true;
						DebugLog::Log("Automatic framing diagnostic: disk_guard_failed known=%d free_bytes=%llu floor=%llu reserve=%llu record=%llu generation=%llu source=%llu",
							freeKnown ? 1 : 0, freeBytes, floor, metadataReserve, trigger.recordSequence, trigger.transportGeneration, trigger.acceptedSequence);
					}
					continue;
				}
				const bool framesFit = freeBytes - floor - metadataReserve >= m_options.maxAutoFramingFrameBytes;
				bool actualFrames = requestedFrames && !frameBudgetExhausted && framesFit;
				const char* fallback = !requestedFrames ? "not-requested" :
					(frameBudgetExhausted ? "process-frame-budget" : (!framesFit ? "insufficient-disk-reserve" : "none"));
				auto result = StartCapture(actualFrames, false, true);
				if (result == AnalysisDiagnosticCaptureResult::FrameCaptureUnavailable) {
					fallback = "producer-frame-unavailable";
					actualFrames = false;
					result = StartCapture(false, false, true);
				}
				lock.lock();
				if (result == AnalysisDiagnosticCaptureResult::Started) {
					m_captureAutoFramingFrameFallback = fallback;
					DebugLog::Log("Automatic framing diagnostic: started path=%s record=%llu generation=%llu source=%llu source_frame=%llu requested_frames=%d actual_frames=%d frame_fallback=%s trigger_frame=not_prebuffered",
						m_captureDirectory.c_str(), trigger.recordSequence, trigger.transportGeneration,
						trigger.acceptedSequence, trigger.sourceFrameNumber, requestedFrames ? 1 : 0, actualFrames ? 1 : 0, fallback);
				} else if (m_captureAutoFraming &&
					m_captureAutoFramingTrigger.recordSequence == trigger.recordSequence &&
					(m_recording.load(std::memory_order_acquire) || m_captureRequested)) {
					DebugLog::Log("Automatic framing diagnostic: coalesced path=%s record=%llu generation=%llu source=%llu",
						m_captureDirectory.c_str(), trigger.recordSequence, trigger.transportGeneration, trigger.acceptedSequence);
				} else {
					m_autoFramingPending = false;
					++m_autoFramingStartFailures;
					DebugLog::Log("Automatic framing diagnostic: start_failed=%u record=%llu generation=%llu source=%llu",
						static_cast<unsigned>(result), trigger.recordSequence, trigger.transportGeneration, trigger.acceptedSequence);
				}
				continue;
			}
			if (!m_captureRequested && (m_autoFramingReportPending ||
				m_autoFramingDropped.load(std::memory_order_relaxed) != m_autoFramingReportedDropped)) {
				m_autoFramingReportPending = false;
				m_autoFramingReportedDropped = m_autoFramingDropped.load(std::memory_order_acquire);
				AnalysisDiagnosticRecordV1 droppedIdentity{};
				bool hasDroppedIdentity = false;
				if (!m_autoFramingDroppedIdentityLock.test_and_set(std::memory_order_acquire)) {
					hasDroppedIdentity = m_autoFramingDroppedIdentityValid;
					if (hasDroppedIdentity) droppedIdentity = m_autoFramingDroppedIdentity;
					m_autoFramingDroppedIdentityValid = false;
					m_autoFramingDroppedIdentityLock.clear(std::memory_order_release);
				}
				DebugLog::Log("Automatic framing diagnostic: suppression_totals coalesced=%llu busy=%llu cooldown=%llu limit=%llu dropped=%llu frame_budget_exhausted=%llu frame_bytes=%llu last_reason=%s last_record=%llu last_generation=%llu last_source=%llu last_frame=%llu most_recent_capture_path=%s path_association=unverified dropped_identity=%d dropped_generation=%llu dropped_source=%llu dropped_frame=%llu",
					m_autoFramingCoalesced,m_autoFramingBusy,m_autoFramingCooldown,m_autoFramingLimit,m_autoFramingReportedDropped,
					m_autoFramingFrameBudgetExhausted,m_autoFramingFrameBytes,m_autoFramingLastSuppressedReason,
					m_autoFramingLastSuppressed.recordSequence,m_autoFramingLastSuppressed.transportGeneration,
					m_autoFramingLastSuppressed.acceptedSequence,m_autoFramingLastSuppressed.sourceFrameNumber,
					m_captureDirectory.c_str(),hasDroppedIdentity ? 1 : 0,droppedIdentity.transportGeneration,
					droppedIdentity.acceptedSequence,droppedIdentity.sourceFrameNumber);
				continue;
			}
			if (m_autoRasterPending && !m_captureRequested) {
				m_autoRasterPending = false;
				lock.unlock();
				const auto result = StartCapture(false);
				lock.lock();
				if (result == AnalysisDiagnosticCaptureResult::Started) {
					m_autoRasterLastMs = NowMs(); ++m_autoRasterCount;
					DebugLog::Log("Automatic raster diagnostic: started metadata_only=1 path=%s count=%u", m_captureDirectory.c_str(), m_autoRasterCount);
				} else {
					DebugLog::Log("Automatic raster diagnostic: start_failed=%u", static_cast<unsigned>(result));
				}
				continue;
			}
			m_captureRequested = false;
			directory = m_captureDirectory;
			preRoll.swap(m_preRoll);
			firstSequence = m_captureStartSequence;
			deadlineMs = m_captureDeadlineMs.load(std::memory_order_acquire);
			includeFrames = m_includeFrames.load(std::memory_order_acquire);
			m_captureInProgress.store(true, std::memory_order_release);
		}
		WriteCapture(directory, preRoll, firstSequence, deadlineMs, includeFrames);
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_captureInProgress.store(false, std::memory_order_release);
			if (m_shutdownRequested)
				break;
		}
	}
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_writerReady.store(false, std::memory_order_release);
	}
}

void AnalysisDiagnosticTrace::WriteCapture(
	const std::string& directory,
	const std::vector<AnalysisDiagnosticRecordV1>& preRoll,
	uint64_t firstSequence,
	uint64_t deadlineMs,
	bool includeFrames)
{
	std::ofstream records;
	std::ofstream frameMetadata;
	try
	{
		if (!EnsureDirectoryTree(directory))
			throw std::runtime_error("cannot create analysis trace directory");
		records.open((directory + "\\analysis.jsonl").c_str(),
			std::ios::out | std::ios::binary | std::ios::trunc);
		if (includeFrames)
			frameMetadata.open((directory + "\\frames.jsonl").c_str(),
				std::ios::out | std::ios::binary | std::ios::trunc);
	}
	catch (...)
	{
	}
	if (!records.is_open() || (includeFrames && !frameMetadata.is_open()))
	{
		std::array<QueuedFrame, FRAME_QUEUE_CAPACITY> dropped{};
		size_t droppedCount = 0;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			++m_writeFailures;
			m_recording.store(false, std::memory_order_release);
			m_captureStopSequence = m_nextSequence;
			while (m_frameCount != 0)
			{
				dropped[droppedCount++] = m_frameQueue[m_frameHead];
				m_frameHead = (m_frameHead + 1) % FRAME_QUEUE_CAPACITY;
				--m_frameCount;
				if (m_outstandingFrames != 0)
					--m_outstandingFrames;
			}
		}
		for (size_t index = 0; index < droppedCount; ++index)
		{
			if (dropped[index].retainedOwner != nullptr &&
				dropped[index].releaseOwner != nullptr)
				dropped[index].releaseOwner(dropped[index].retainedOwner);
		}
		if (records.is_open())
			records.close();
		if (frameMetadata.is_open())
			frameMetadata.close();
		WriteCaptureSummary(directory, includeFrames);
		return;
	}

	for (const AnalysisDiagnosticRecordV1& record : preRoll)
	{
		WriteRecord(records, record);
		if (!records.good())
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			++m_writeFailures;
			m_recording.store(false, std::memory_order_release);
			m_captureStopSequence = m_nextSequence;
			break;
		}
		std::lock_guard<std::mutex> lock(m_mutex);
		++m_recordsWritten;
	}

	uint64_t nextSequence = firstSequence;
	for (;;)
	{
		QueuedFrame frame;
		bool hasFrame = false;
		AnalysisDiagnosticRecordV1 record;
		bool hasRecord = false;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			if (m_recording.load(std::memory_order_acquire) && NowMs() >= deadlineMs)
			{
				m_recording.store(false, std::memory_order_release);
				m_captureStopSequence = m_nextSequence;
			}

			const uint64_t finalSequence =
				m_recording.load(std::memory_order_acquire) ?
				m_nextSequence : m_captureStopSequence;
			const uint64_t historyCapacity = std::min(
				m_options.maxRecordHistory, RECORD_HISTORY_CAPACITY);
			if (nextSequence <= finalSequence && historyCapacity != 0)
			{
				const uint64_t earliestAvailable = finalSequence > historyCapacity ?
					finalSequence - historyCapacity + 1 : 1;
				if (nextSequence < earliestAvailable)
				{
					m_droppedRecords.fetch_add(
						earliestAvailable - nextSequence, std::memory_order_relaxed);
					nextSequence = earliestAvailable;
				}
				const StoredRecord& slot =
					m_history[(nextSequence - 1) % historyCapacity];
				if (slot.record.recordSequence == nextSequence)
				{
					record = slot.record;
					hasRecord = slot.captureEligible;
				}
				else
				{
					m_droppedRecords.fetch_add(1, std::memory_order_relaxed);
				}
				++nextSequence;
			}
			else if (m_frameCount != 0)
			{
				frame = m_frameQueue[m_frameHead];
				m_frameHead = (m_frameHead + 1) % FRAME_QUEUE_CAPACITY;
				--m_frameCount;
				hasFrame = true;
			}
			else if (!m_recording.load(std::memory_order_acquire) &&
				nextSequence > m_captureStopSequence && m_outstandingFrames == 0)
			{
				break;
			}
			else
			{
				m_changed.wait_for(lock, std::chrono::milliseconds(25));
			}
		}

		if (hasRecord)
		{
			WriteRecord(records, record);
			if (!records.good())
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				++m_writeFailures;
				m_recording.store(false, std::memory_order_release);
				m_captureStopSequence = m_nextSequence;
			}
			else
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				++m_recordsWritten;
			}
		}
		if (hasFrame)
		{
			WriteFrame(frameMetadata, directory, frame);
			if (frame.retainedOwner != nullptr && frame.releaseOwner != nullptr)
				frame.releaseOwner(frame.retainedOwner);
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				if (m_outstandingFrames != 0)
					--m_outstandingFrames;
			}
		}
	}

	records.flush();
	if (includeFrames)
		frameMetadata.flush();
	bool writeFailed = !records.good() ||
		(includeFrames && !frameMetadata.good());
	if (records.is_open())
	{
		records.close();
		writeFailed = writeFailed || records.fail();
	}
	if (frameMetadata.is_open())
	{
		frameMetadata.close();
		writeFailed = writeFailed || frameMetadata.fail();
	}
	if (writeFailed)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		++m_writeFailures;
	}
	WriteCaptureSummary(directory, includeFrames);
}

void AnalysisDiagnosticTrace::WriteCaptureSummary(
	const std::string& directory,
	bool includeFrames) noexcept
{
	uint64_t sessionAcceptedRecords = 0;
	uint64_t sessionRecordsWritten = 0;
	uint64_t sessionFramesWritten = 0;
	uint64_t sessionFrameBytesWritten = 0;
	uint64_t lifetimeHistoryOverwrites = 0;
	uint64_t lifetimeWriteFailures = 0;
	uint64_t sessionDroppedFrames = 0;
	size_t sessionRecordLimit = 0;
	bool autoFraming = false, framesRequested = false, autoOwned = false, autoBudgetNoted = false, autoLifetimeExhausted = false, autoCaptureLimitHit = false;
	const char* frameFallback = "none";
	uint64_t autoLifetimeBytes = 0;
	AnalysisDiagnosticRecordV1 trigger{};
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_dolbySamplePending.store(false, std::memory_order_release);
		sessionAcceptedRecords = m_captureAcceptedRecords;
		sessionRecordsWritten = m_recordsWritten;
		sessionFramesWritten = m_framesWritten;
		sessionFrameBytesWritten = m_frameBytesWritten;
		lifetimeHistoryOverwrites = m_historyOverwrites;
		lifetimeWriteFailures = m_writeFailures;
		sessionDroppedFrames = m_droppedFrames.load(std::memory_order_relaxed) - m_captureBeginDroppedFrames;
		sessionRecordLimit = m_captureSessionRecordLimit;
		autoFraming = m_captureAutoFraming;
		framesRequested = m_captureAutoFramingFramesRequested;
		frameFallback = m_captureAutoFramingFrameFallback;
		autoOwned = m_captureAutoFramingOwned;
		autoBudgetNoted = m_captureAutoFrameBudgetNoted;
		autoCaptureLimitHit = m_captureAutoFrameLimitHit;
		autoLifetimeExhausted = m_autoFramingLifetimeFrameBudgetExhausted;
		autoLifetimeBytes = m_autoFramingFrameBytes;
		trigger = m_captureAutoFramingTrigger;
	}
	const uint64_t lifetimeDroppedRecords =
		m_droppedRecords.load(std::memory_order_relaxed);
	const uint64_t lifetimeDroppedFrames =
		m_droppedFrames.load(std::memory_order_relaxed);
	const size_t recordHistoryCapacity = std::min(
		m_options.maxRecordHistory, RECORD_HISTORY_CAPACITY);
	const uint64_t maxFrameBytes = std::min(
		m_options.maxFrameBytes, MAX_FRAME_BYTES);
	const uint64_t maxCaptureFrameBytes = std::min(
		m_options.maxCaptureFrameBytes, MAX_CAPTURE_FRAME_BYTES);
	const size_t maxOutstandingFrames = std::min(
		m_options.maxOutstandingFrames, FRAME_QUEUE_CAPACITY);

	try
	{
		std::ofstream summary(
			(directory + "\\capture-summary.json").c_str(),
			std::ios::out | std::ios::binary | std::ios::trunc);
		if (!summary.is_open())
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			++m_writeFailures;
			return;
		}
		summary << "{";
		if (m_dolbyBodyLength)
		{
			summary << "\"dolbyVisionDm\":{\"sourceFrameCounter\":" << m_dolbySourceFrame
				<< ",\"declaredBytes\":" << m_dolbyBodyLength << ",\"bodyHex\":\"";
			const char digits[] = "0123456789abcdef";
			for (size_t i = 0; i < m_dolbyBodyLength; ++i)
				summary << digits[m_dolbyBody[i] >> 4] << digits[m_dolbyBody[i] & 15];
			summary << "\"},";
		}
		if (autoFraming) {
			summary << "\"autoFramingTrigger\":{\"recordSequence\":" << trigger.recordSequence
				<< ",\"transportGeneration\":" << trigger.transportGeneration
				<< ",\"acceptedSequence\":" << trigger.acceptedSequence
				<< ",\"sourceFrameNumber\":" << trigger.sourceFrameNumber
				<< ",\"captureTimestamp\":" << trigger.captureTimestamp
				<< ",\"viewportGeneration\":" << trigger.viewportGeneration
				<< ",\"policyGeneration\":" << trigger.policyGeneration
				<< ",\"continuityGeneration\":" << trigger.continuityGeneration
				<< ",\"rendererInstanceKey\":" << trigger.rendererInstanceKey
				<< ",\"rendererGeneration\":" << trigger.rendererGeneration
				<< ",\"sourceFormatGeneration\":" << trigger.sourceFormatGeneration
				<< ",\"analysisDomainKey\":" << trigger.analysisDomainKey
				<< ",\"eventTimestampNs\":" << trigger.timestampNs
				<< ",\"currentSourceSequence\":" << trigger.counters[0]
				<< ",\"currentIdentityValid\":" << ((trigger.flags & 256u) ? "true" : "false")
				<< ",\"reasonBits\":" << trigger.resultCode
				<< ",\"flags\":" << trigger.flags
				<< ",\"latestObservationAvailable\":" << ((trigger.flags & 512u) ? "true" : "false")
				<< ",\"latestObservationSequence\":" << trigger.counters[5]
				<< ",\"selectedIdentityValid\":" << ((trigger.flags & 64u) ? "true" : "false")
				<< ",\"selectedSequence\":" << trigger.counters[1]
				<< ",\"previousSelectedSequence\":" << trigger.counters[2]
				<< ",\"selectedSourceFrameNumber\":" << trigger.counters[3]
				<< ",\"selectedCaptureTimestamp\":" << trigger.counters[4]
				<< ",\"automaticCapture\":" << (autoOwned ? "true" : "false")
				<< ",\"autoFrameLimitsApply\":" << (autoOwned ? "true" : "false")
				<< ",\"autoFrameCaptureLimitHit\":" << (autoCaptureLimitHit ? "true" : "false")
				<< ",\"autoFrameBudgetReached\":" << ((autoBudgetNoted || (framesRequested && !includeFrames && autoOwned && (autoLifetimeExhausted || autoLifetimeBytes >= m_options.maxAutoFramingLifetimeFrameBytes))) ? "true" : "false")
				<< ",\"autoFrameBytesThisProcess\":" << autoLifetimeBytes
				<< ",\"framesRequested\":" << (framesRequested ? "true" : "false")
				<< ",\"framesIncluded\":" << (includeFrames ? "true" : "false")
				<< ",\"frameFallback\":";
			WriteJsonString(summary,frameFallback);
			summary << ",\"triggerFramePrebuffered\":false,\"frameCoverage\":\"post-start-best-effort\",\"baselineSource\":[";
			for (int i=0;i<4;++i) { if (i) summary << ','; summary << trigger.previous[i]; }
			summary << "],\"displayed\":[";
			for (int i=0;i<4;++i) { if (i) summary << ','; summary << trigger.displayed[i]; }
			summary << "],\"baselineNative\":[";
			for (int i=0;i<4;++i) { if (i) summary << ','; summary << trigger.candidate[i]; }
			summary << "],\"currentNative\":[";
			for (int i=0;i<4;++i) { if (i) summary << ','; summary << trigger.published[i]; }
			summary << "],\"latestObservation\":[";
			for (int i=0;i<4;++i) { if (i) summary << ','; summary << trigger.measured[i]; }
			summary << "],\"baselineTarget\":[";
			for (int i=0;i<4;++i) { if (i) summary << ','; if (std::isfinite(trigger.metrics[i])) summary << std::setprecision(17) << trigger.metrics[i]; else summary << "null"; }
			summary << "],\"submittedTarget\":[";
			for (int i=4;i<8;++i) { if (i>4) summary << ','; if (std::isfinite(trigger.metrics[i])) summary << std::setprecision(17) << trigger.metrics[i]; else summary << "null"; }
			summary << "],\"sourcePts\":";
			if (std::isfinite(trigger.metrics[8])) summary << std::setprecision(17) << trigger.metrics[8]; else summary << "null";
			summary << ",\"outputPts\":";
			if (std::isfinite(trigger.metrics[9])) summary << std::setprecision(17) << trigger.metrics[9]; else summary << "null";
			summary << ",\"selectedPts\":";
			if (std::isfinite(trigger.metrics[10])) summary << std::setprecision(17) << trigger.metrics[10]; else summary << "null";
			if ((static_cast<uint32_t>(trigger.resultCode) & 8u) != 0) {
				summary << ",\"oscillationSamples\":";
				if (std::isfinite(trigger.metrics[11])) summary << std::setprecision(17) << trigger.metrics[11]; else summary << "null";
				summary << ",\"oscillationEdges\":";
				if (std::isfinite(trigger.metrics[20]) && trigger.metrics[20] >= 0 && trigger.metrics[20] <= 15 && std::floor(trigger.metrics[20]) == trigger.metrics[20]) summary << static_cast<uint32_t>(trigger.metrics[20]); else summary << "null";
				summary << ",\"oscillationInitialSource\":[";
				for (int i=12;i<16;++i) { if (i>12) summary << ','; if (std::isfinite(trigger.metrics[i])) summary << std::setprecision(17) << trigger.metrics[i]; else summary << "null"; }
				summary << "],\"oscillationInitialTarget\":[";
				for (int i=16;i<20;++i) { if (i>16) summary << ','; if (std::isfinite(trigger.metrics[i])) summary << std::setprecision(17) << trigger.metrics[i]; else summary << "null"; }
				summary << ']';
			}
			summary << ",\"reason\":";
			WriteJsonString(summary,trigger.reason);
			summary << "},";
		}
		summary << "\"schemaVersion\":1,\"includeFrames\":"
			<< (includeFrames ? "true" : "false")
			<< ",\"session\":{\"acceptedRecords\":"
			<< sessionAcceptedRecords
			<< ",\"recordsWritten\":" << sessionRecordsWritten
			<< ",\"framesWritten\":" << sessionFramesWritten
			<< ",\"frameBytesWritten\":" << sessionFrameBytesWritten
			<< ",\"droppedFrames\":" << sessionDroppedFrames
			<< "},\"lifetime\":{\"droppedRecords\":"
			<< lifetimeDroppedRecords
			<< ",\"droppedFrames\":" << lifetimeDroppedFrames
			<< ",\"historyOverwrites\":" << lifetimeHistoryOverwrites
			<< ",\"writeFailures\":" << lifetimeWriteFailures
			<< "},\"limits\":{\"preRollMs\":" << m_preRollMs
			<< ",\"captureMs\":" << m_captureMs
			<< ",\"recordHistoryCapacity\":" << recordHistoryCapacity
			<< ",\"maxCaptureRecords\":" << sessionRecordLimit
			<< ",\"maxFrameBytes\":" << maxFrameBytes
			<< ",\"maxCaptureFrameBytes\":" << maxCaptureFrameBytes
			<< ",\"maxAutoFramingFrames\":" << m_options.maxAutoFramingFrames
			<< ",\"maxAutoFramingFrameBytes\":" << std::min(m_options.maxAutoFramingFrameBytes, maxCaptureFrameBytes)
			<< ",\"maxAutoFramingLifetimeFrameBytes\":" << m_options.maxAutoFramingLifetimeFrameBytes
			<< ",\"maxOutstandingFrames\":" << maxOutstandingFrames
			<< "},\"lifetimeCounterMeaning\":";
		WriteJsonString(summary,
			"Lifetime counters are cumulative since recorder construction and may "
			"include events outside this capture.");
		summary << "}\n";
		summary.flush();
		bool writeFailed = !summary.good();
		summary.close();
		writeFailed = writeFailed || summary.fail();
		if (writeFailed)
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			++m_writeFailures;
		}
	}
	catch (...)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		++m_writeFailures;
	}
}

void AnalysisDiagnosticTrace::WriteRecord(
	std::ostream& output,
	const AnalysisDiagnosticRecordV1& record)
{
	output << "{\"schema\":" << record.schemaVersion
		<< ",\"kind\":" << static_cast<uint32_t>(record.kind)
		<< ",\"sequence\":" << record.recordSequence
		<< ",\"timestampNs\":" << record.timestampNs
		<< ",\"frameIdentity\":" << record.frameIdentity
		<< ",\"rendererInstanceKey\":" << record.rendererInstanceKey
		<< ",\"acceptedSequence\":" << record.acceptedSequence
		<< ",\"transportGeneration\":" << record.transportGeneration
		<< ",\"sourceFrameNumber\":" << record.sourceFrameNumber
		<< ",\"captureTimestamp\":" << record.captureTimestamp
		<< ",\"continuityGeneration\":" << record.continuityGeneration
		<< ",\"analysisDomainKey\":" << record.analysisDomainKey
		<< ",\"sourceFormat\":" << record.sourceFormat
		<< ",\"sourceFormatGeneration\":" << record.sourceFormatGeneration
		<< ",\"analysisFormat\":" << record.analysisFormat
		<< ",\"viewportGeneration\":" << record.viewportGeneration
		<< ",\"rendererGeneration\":" << record.rendererGeneration
		<< ",\"policyGeneration\":" << record.policyGeneration
		<< ",\"nearBarDistance\":" << record.nearBarDistance
		<< ",\"optimizationMode\":" << record.optimizationMode
		<< ",\"frameDuration100ns\":" << record.frameDuration100ns
		<< ",\"scriptHint\":" << record.scriptHint
		<< ",\"discontinuity\":" << record.discontinuity
		<< ",\"cadenceRepeat\":" << record.cadenceRepeat
		<< ",\"rgbBitAlignment\":" << record.rgbBitAlignment
		<< ",\"sourceWidth\":" << record.sourceWidth
		<< ",\"sourceHeight\":" << record.sourceHeight
		<< ",\"analysisWidth\":" << record.analysisWidth
		<< ",\"analysisHeight\":" << record.analysisHeight
		<< ",\"viewport\":[" << record.viewportLeft << ','
		<< record.viewportTop << ',' << record.viewportRight << ','
		<< record.viewportBottom << "],\"previous\":[";
	for (size_t index = 0; index < 4; ++index)
		output << (index == 0 ? "" : ",") << record.previous[index];
	output << "],\"measured\":[";
	for (size_t index = 0; index < 4; ++index)
		output << (index == 0 ? "" : ",") << record.measured[index];
	output << "],\"candidate\":[";
	for (size_t index = 0; index < 4; ++index)
		output << (index == 0 ? "" : ",") << record.candidate[index];
	output << "],\"published\":[";
	for (size_t index = 0; index < 4; ++index)
		output << (index == 0 ? "" : ",") << record.published[index];
	output << "],\"displayed\":[";
	for (size_t index = 0; index < 4; ++index)
		output << (index == 0 ? "" : ",") << record.displayed[index];
	output << "],\"subtitle\":[";
	for (size_t index = 0; index < 4; ++index)
		output << (index == 0 ? "" : ",") << record.subtitle[index];
	output << "],\"counters\":[";
	for (size_t index = 0; index < 8; ++index)
		output << (index == 0 ? "" : ",") << record.counters[index];
	output << "],\"metrics\":[";
	for (size_t index = 0; index < 24; ++index)
	{
		if (index != 0)
			output << ',';
		if (std::isfinite(record.metrics[index]))
			output << std::setprecision(17) << record.metrics[index];
		else
			output << "null";
	}
	output << "],\"fullScans\":" << record.fullScans
		<< ",\"requestMisses\":" << record.requestMisses
		<< ",\"pendingFrames\":" << record.pendingFrames
		<< ",\"acceptedSeeds\":" << record.acceptedSeeds
		<< ",\"flags\":" << record.flags << ",\"resultCode\":"
		<< record.resultCode << ",\"stage\":";
	WriteJsonString(output, record.stage);
	output << ",\"detail\":";
	WriteJsonString(output, record.detail);
	output << ",\"reason\":";
	WriteJsonString(output, record.reason);
	output << "}\n";
}

void AnalysisDiagnosticTrace::WriteFrame(
	std::ostream& metadata,
	const std::string& directory,
	QueuedFrame& frame)
{
	bool success = false;
	std::string filename;
	try
	{
		std::ostringstream name;
		name << "frame-" << std::setw(6) << std::setfill('0')
			<< frame.captureIndex << ".bin";
		filename = name.str();
		const std::string framePath = directory + "\\" + filename;
		std::ofstream pixels(framePath.c_str(),
			std::ios::out | std::ios::binary | std::ios::trunc);
		if (pixels.is_open())
		{
			pixels.write(reinterpret_cast<const char*>(frame.metadata.data),
				static_cast<std::streamsize>(frame.metadata.dataBytes));
			pixels.flush();
			success = pixels.good();
			pixels.close();
		}
		if (success)
		{
			const std::string sidecarPath = directory + "\\" +
				filename.substr(0, filename.size() - 4) + ".txt";
			std::ofstream sidecar(sidecarPath.c_str(),
				std::ios::out | std::ios::binary | std::ios::trunc);
			if (sidecar.is_open())
			{
				sidecar << frame.metadata.width << ' ' << frame.metadata.height << ' '
					<< frame.metadata.stride0 << ' ' << frame.metadata.stride1 << ' '
					<< frame.metadata.format << ' ' << frame.metadata.encoding << ' '
					<< frame.metadata.colorspace << ' ' << frame.metadata.top << ' '
					<< frame.metadata.bottom << ' ' << frame.metadata.scriptHint << ' '
                    << frame.metadata.analysisSampleRange << '\n'
					<< "identity_v1 " << frame.metadata.transportGeneration << ' '
					<< frame.metadata.acceptedSequence << ' '
					<< frame.metadata.sourceFrameNumber << ' '
					<< frame.metadata.captureTimestamp << ' '
					<< frame.metadata.sourceFormatGeneration << ' '
					<< frame.metadata.viewportGeneration << ' '
					<< frame.metadata.rendererGeneration << ' '
					<< frame.metadata.analysisDomainKey << ' '
					<< frame.metadata.policyGeneration << ' '
					<< frame.metadata.continuityGeneration << ' '
					<< frame.metadata.nearBarDistance << ' '
					<< frame.metadata.optimizationMode << ' '
					<< frame.metadata.frameDuration100ns << ' '
					<< frame.metadata.discontinuity << ' '
					<< frame.metadata.cadenceRepeat << ' '
					<< frame.metadata.rgbBitAlignment << '\n';
				sidecar.flush();
				success = sidecar.good();
			}
			else
				success = false;
		}
		if (success)
		{
			metadata << "{\"index\":" << frame.captureIndex << ",\"file\":";
			WriteJsonString(metadata, filename.c_str());
			metadata << ",\"bytes\":" << frame.metadata.dataBytes
				<< ",\"width\":" << frame.metadata.width
				<< ",\"height\":" << frame.metadata.height
				<< ",\"acceptedSequence\":" << frame.metadata.acceptedSequence
				<< ",\"sourceFrameNumber\":" << frame.metadata.sourceFrameNumber
				<< ",\"analysisDomainKey\":" << frame.metadata.analysisDomainKey
				<< "}\n";
			success = metadata.good();
		}
	}
	catch (...)
	{
		success = false;
	}

	std::lock_guard<std::mutex> lock(m_mutex);
	if (success)
	{
		++m_framesWritten;
		m_frameBytesWritten += frame.metadata.dataBytes;
	}
	else
	{
		++m_writeFailures;
		m_droppedFrames.fetch_add(1, std::memory_order_relaxed);
	}
}

std::string AnalysisDiagnosticTrace::MakeCaptureDirectory() const
{
	const std::string root = m_options.outputRoot.empty() ?
		DefaultOutputRoot() : m_options.outputRoot;
	SYSTEMTIME now = {};
	GetLocalTime(&now);
	const uint64_t sequence =
		g_directorySequence.fetch_add(1, std::memory_order_relaxed) + 1;
	std::ostringstream name;
	name << "analysis-" << std::setfill('0') << std::setw(4) << now.wYear
		<< std::setw(2) << now.wMonth << std::setw(2) << now.wDay << '-'
		<< std::setw(2) << now.wHour << std::setw(2) << now.wMinute
		<< std::setw(2) << now.wSecond << '-' << GetCurrentProcessId() << '-'
		<< sequence;
	return root + "\\" + name.str();
}

uint64_t AnalysisDiagnosticTrace::NowMs() const noexcept
{
	return GetTickCount64();
}
