/*
 * Copyright(C) 2025 Bill Slack <bslack@gmail.com>
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 3.
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License along with this program. If not, see < https://www.gnu.org/licenses/>.
 */

#pragma once

#include "DebugLogRetention.h"
#include "DebugLogAsync.h"

#include <fstream>
#include <sstream>
#include <iomanip>
#include <ctime>
#include <mutex>
#include <Windows.h>
#include <string>
#include <thread>
#include <atomic>
#include <cstdio>


/**
 * Async VP logger that writes to logs\vp.log beneath the executable
 * directory and creates that directory on first run
 * Thread-safe file logging with timestamps - non-blocking for caller
 * 
 * OPTIMIZATION: Keeps file open in writer thread and batches writes to reduce I/O overhead
 * BEHAVIOR: Archives the prior session and prunes only matching VP logs
 */
class DebugLog
{
public:
	using ExternalSink = void (__cdecl *)(const char* message);

	// A renderer plugin cannot share this header-only logger's module-local
	// queue. Let it forward complete messages to the host process instead.
	static void SetExternalSink(ExternalSink sink)
	{
		GetExternalSink().store(sink, std::memory_order_release);
	}

	/**
	 * Log a message to vp.log with timestamp (async, non-blocking)
	 * Thread-safe
	 */
	template<typename... Args>
	static void Log(const char* format, Args... args)
	{
		if (!IsLoggingRequested()) return;
		ExternalSink sink = GetExternalSink().load(std::memory_order_acquire);
		if (!sink && !GetLoggingEnabled().load(std::memory_order_acquire))
			return;
		// Preserve printf and plugin callback lifetimes: pointer arguments cannot
		// be deferred safely. Formatted output is capped at 4096 bytes; timestamp
		// formatting and every file operation belong to the writer thread.
		char buffer[4096];
		const int length = std::snprintf(buffer, sizeof(buffer), format, args...);
		buffer[sizeof(buffer) - 1] = '\0';
		if (length < 0) buffer[0] = '\0';
		if (sink)
		{
			sink(buffer);
			return;
		}
		QueueMessage(buffer, length >= static_cast<int>(sizeof(buffer)));
	}

	using Metrics = DebugLogAsync::Metrics;
	static Metrics GetMetrics() { return GetTransport().Snapshot(); }

	/**
	 * Get the full path to the log file for reference
	 */
	static std::string GetLogFilePath()
	{
		return GetSelectedLogPath();
	}

	static std::string GetExecutableLogFilePath()
	{
		char exePath[MAX_PATH];
		DWORD result = GetModuleFileNameA(NULL, exePath, MAX_PATH);
		if (result == 0)
			return "logs\\vp.log";

		std::string exePathStr(exePath);
		size_t lastSlash = exePathStr.find_last_of("\\/");
		if (lastSlash != std::string::npos)
			return exePathStr.substr(0, lastSlash + 1) +
				"logs\\vp.log";
		return "logs\\vp.log";
	}

	/**
	 * Initialize the async logger (call once at startup)
	 * This archives the prior session and applies the startup-only retention
	 * count before producer threads can enqueue normal diagnostics.
	 */
	static void Initialize(
		size_t retentionCount = DebugLogRetention::DEFAULT_COUNT,
		const std::string& retentionDiagnostic =
			"VP log retention: using default 10 total files",
		bool enhancedLogging = false)
	{
		std::lock_guard<std::mutex> lock(GetLifecycleMutex());
		if (!GetWriterThread().joinable())
		{
			GetLoggingEnabled().store(false, std::memory_order_release);
			// Allocate/initialize bounded storage during startup, before producers
			// can observe logging enabled and before any session file I/O.
			auto& transport = GetTransport();
			GetEnhancedLoggingEnabled().store(
				enhancedLogging, std::memory_order_release);
			std::vector<std::string> initializationDiagnostics;
			const std::string logPath = GetExecutableLogFilePath();
			GetSelectedLogPath() = logPath;
			if (!DebugLogRetention::EnsureParentDirectory(logPath, initializationDiagnostics))
				return;

			const auto rotation = DebugLogRetention::Rotate(logPath, retentionCount);
			initializationDiagnostics.insert(
				initializationDiagnostics.end(), rotation.diagnostics.begin(), rotation.diagnostics.end());
			if (!rotation.activeReady)
			{
				// Never redirect diagnostics into an unrelated working directory.
				GetLoggingEnabled().store(false, std::memory_order_release);
				return;
			}
			std::ofstream file(logPath, std::ios::app);
			if (file.is_open())
			{
				struct tm tm;
				auto now = std::time(nullptr);
				localtime_s(&tm, &now);
				file << std::put_time(&tm, "%Y-%m-%d %H:%M:%S") << " | === VP LOG SESSION START ===\n";
				file << std::put_time(&tm, "%Y-%m-%d %H:%M:%S") <<
					" | " << retentionDiagnostic << "\n";
				file << std::put_time(&tm, "%Y-%m-%d %H:%M:%S") <<
					" | VP log rotation: indexed archives use vp.log.0 (newest), vp.log.1, and so on\n";
				if (enhancedLogging)
					file << std::put_time(&tm, "%Y-%m-%d %H:%M:%S") <<
						" | Enhanced logging enabled: live telemetry files enabled\n";
				for (const std::string& diagnostic : initializationDiagnostics)
					file << std::put_time(&tm, "%Y-%m-%d %H:%M:%S") <<
						" | " << diagnostic << "\n";
				file.close();
			}
			else
				return;

			transport.Open();
			GetLoggingEnabled().store(true, std::memory_order_release);
			try
			{
				GetWriterThread() = std::thread(WriterThreadProc, retentionCount);
			}
			catch (...)
			{
				GetLoggingEnabled().store(false, std::memory_order_release);
				transport.Close();
				throw;
			}
		}
	}

	/**
	 * Shutdown the async logger (call once at cleanup)
	 */
	static void Shutdown()
	{
		// Lifecycle callers may wait for disk completion. Producers never take
		// this mutex, and closing admission guarantees every accepted record is
		// drained before the writer exits.
		std::lock_guard<std::mutex> lock(GetLifecycleMutex());
		GetLoggingEnabled().store(false, std::memory_order_release);
		GetTransport().Close();
		if (GetWriterThread().joinable()) GetWriterThread().join();
	}

	// Extra telemetry artifacts are intentionally opt-in. Normal logging writes
	// only vp.log and its bounded archives.
	static bool IsLoggingRequested() { return Requested().load(std::memory_order_acquire); }
	static void SetLoggingRequested(bool enabled) { Requested().store(enabled, std::memory_order_release); }

	static bool AlwaysShowCounter(bool startupDefault = false)
	{
		const int value = ForcedCounter().load(std::memory_order_acquire);
		return value < 0 ? startupDefault : value != 0;
	}
	static void SetAlwaysShowCounter(bool value) { ForcedCounter().store(value ? 1 : 0, std::memory_order_release); }

	static void SetEnhancedLoggingEnabled(bool enabled)
    {
        GetEnhancedLoggingEnabled().store(enabled, std::memory_order_release);
    }

    static bool IsEnhancedLoggingEnabled()
	{
		return IsLoggingRequested() && GetEnhancedLoggingEnabled().load(std::memory_order_acquire);
	}

private:
	static std::atomic<bool>& Requested()
	{
		static std::atomic<bool> requested{true};
		return requested;
	}
	// -1 permits a renderer loaded by an older host to use its startup config.
	static std::atomic<int>& ForcedCounter()
	{
		static std::atomic<int> forcedCounter{-1};
		return forcedCounter;
	}
	friend struct DebugLogTestAccess;
	using Transport = DebugLogAsync::Transport<>;

	static void QueueMessage(const char* message, bool truncated)
	{
		if (!GetLoggingEnabled().load(std::memory_order_acquire)) return;
		GetTransport().TryPublish(message, std::time(nullptr), truncated);
	}

	struct FileSink
	{
		std::ofstream& file;
		std::unique_ptr<char[]> buffer{std::make_unique<char[]>(Transport::WriterBufferBytes)};
		std::time_t cachedTimestamp = static_cast<std::time_t>(-1);
		char timestampText[32]{};
		bool haveTimestamp = false;
		const std::string path;
		const size_t retention;
		const uint64_t limit;
		uint64_t written = 0;
		uint64_t retryAt = 0;
		ULONGLONG nextReport = 0;
		Metrics previous{};

		explicit FileSink(std::ofstream& output, const std::string& activePath = {},
			size_t count = DebugLogRetention::DEFAULT_COUNT, uint64_t maxBytes = 20ull * 1024 * 1024)
			: file(output), path(activePath), retention(count), limit(maxBytes)
		{
			if (!path.empty()) written = static_cast<uint64_t>(file.tellp());
		}

		// Only the consumer touches the filesystem. Rotate between complete batches.
		void RotateIfNeeded(size_t bytes)
		{
			if (path.empty() || written + bytes <= limit || GetTickCount64() < retryAt) return;
			file.close();
			if (retention == 1)
				file.open(path, std::ios::binary | std::ios::trunc);
			else
			{
				DebugLogRetention::Rotate(path, retention);
				file.open(path, std::ios::binary | std::ios::app | std::ios::ate);
			}
			if (!file) file.open(path, std::ios::binary | std::ios::app | std::ios::ate);
			written = file ? static_cast<uint64_t>(file.tellp()) : limit;
			// A locked archive can prevent rotation. Preserve incoming diagnostics
			// and avoid retrying every batch while another process holds the file.
			retryAt = written ? GetTickCount64() + 60000 : 0;
		}
		size_t WriteBatch(const Transport::Record* records, size_t count)
		{
			size_t used = 0;
			for (size_t index = 0; index < count; ++index)
			{
				const auto& record = records[index];
				if (!haveTimestamp || record.timestamp != cachedTimestamp)
				{
					struct tm local{};
					localtime_s(&local, &record.timestamp);
					std::strftime(timestampText, sizeof(timestampText), "%Y-%m-%d %H:%M:%S", &local);
					cachedTimestamp = record.timestamp;
					haveTimestamp = true;
				}
				const size_t timestampLength = std::strlen(timestampText);
				std::memcpy(buffer.get() + used, timestampText, timestampLength);
				used += timestampLength;
				std::memcpy(buffer.get() + used, " | ", 3); used += 3;
				std::memcpy(buffer.get() + used, record.message, record.length); used += record.length;
				buffer[used++] = '\n';
			}
			RotateIfNeeded(used);
			file.write(buffer.get(), static_cast<std::streamsize>(used));
			if (file.good()) written += used;
			return file.good() ? used : 0;
		}
		void Flush() { file.flush(); }
		size_t Report(const Metrics& metrics)
		{
			const auto now = GetTickCount64();
			if (!IsEnhancedLoggingEnabled() && now < nextReport &&
				metrics.droppedFull == previous.droppedFull && metrics.truncated == previous.truncated &&
				metrics.writeFailures == previous.writeFailures) return 0;
			nextReport = now + 60000;
			previous = metrics;
			Transport::Record record;
			record.timestamp = std::time(nullptr);
			const int length = std::snprintf(record.message, sizeof(record.message),
				"VP async log telemetry: process=%lu transport=%p enqueued=%llu processed=%llu "
				"dropped_full=%llu dropped_contended=0 truncated=%llu queue=%llu high_water=%llu "
				"capacity=%llu memory_bytes=%llu pool_in_use=%llu pool_high_water=%llu "
				"write_calls=%llu write_bytes=%llu write_failures=%llu write_total_us=%llu write_peak_us=%llu "
				"flushes=%llu flush_total_us=%llu flush_peak_us=%llu overflow=drop_newest admission=atomic_pool batch=256 flush_interval_ms=250",
				GetCurrentProcessId(), static_cast<void*>(&GetTransport()),
				static_cast<unsigned long long>(metrics.enqueued),
				static_cast<unsigned long long>(metrics.processed),
				static_cast<unsigned long long>(metrics.droppedFull),
				static_cast<unsigned long long>(metrics.truncated),
				static_cast<unsigned long long>(metrics.queueDepth),
				static_cast<unsigned long long>(metrics.highWater),
				static_cast<unsigned long long>(metrics.capacity),
				static_cast<unsigned long long>(metrics.memoryBytes),
				static_cast<unsigned long long>(metrics.poolInUse),
				static_cast<unsigned long long>(metrics.poolHighWater),
				static_cast<unsigned long long>(metrics.writeCount),
				static_cast<unsigned long long>(metrics.writeBytes),
				static_cast<unsigned long long>(metrics.writeFailures),
				static_cast<unsigned long long>(metrics.writeTotalUs),
				static_cast<unsigned long long>(metrics.writePeakUs),
				static_cast<unsigned long long>(metrics.flushCount),
				static_cast<unsigned long long>(metrics.flushTotalUs),
				static_cast<unsigned long long>(metrics.flushPeakUs));
			record.length = length > 0 ? static_cast<uint32_t>((std::min)(length, static_cast<int>(sizeof(record.message) - 1))) : 0;
			return WriteBatch(&record, 1);
		}
	};

	static void WriterThreadProc(size_t retentionCount)
	{
		std::ofstream file(GetLogFilePath(), std::ios::binary | std::ios::app | std::ios::ate);
		if (!file.is_open())
		{
			GetLoggingEnabled().store(false, std::memory_order_release);
			GetTransport().Close();
			return;
		}
		FileSink sink{file, GetLogFilePath(), retentionCount};
		GetTransport().Run(sink, IsLoggingRequested);
		file.close(); // Also outside every producer bookkeeping section.
	}

	static Transport& GetTransport()
	{
		static Transport transport;
		return transport;
	}

	static std::mutex& GetLifecycleMutex()
	{
		static std::mutex mutex;
		return mutex;
	}

	static std::thread& GetWriterThread()
	{
		static std::thread writer;
		return writer;
	}

	static std::atomic<ExternalSink>& GetExternalSink()
	{
		static std::atomic<ExternalSink> s_externalSink(nullptr);
		return s_externalSink;
	}

	static std::string& GetSelectedLogPath()
	{
		static std::string s_selectedLogPath = GetExecutableLogFilePath();
		return s_selectedLogPath;
	}

	static std::atomic<bool>& GetLoggingEnabled()
	{
		static std::atomic<bool> s_loggingEnabled(false);
		return s_loggingEnabled;
	}

	static std::atomic<bool>& GetEnhancedLoggingEnabled()
	{
		static std::atomic<bool> s_enhancedLoggingEnabled(false);
		return s_enhancedLoggingEnabled;
	}
};


// Test the level before evaluating telemetry arguments or formatting plugin messages.
#define DEBUGLOG_ENHANCED(...) do { if (DebugLog::IsEnhancedLoggingEnabled()) DebugLog::Log(__VA_ARGS__); } while (false)

// Convenient macros for logging
#define DEBUGLOG(format, ...) DebugLog::Log(format, __VA_ARGS__)
#define DEBUGLOG_SIMPLE(msg) DebugLog::Log("%s", msg)
#define DEBUGLOG_PATH() DebugLog::GetLogFilePath()
#define DEBUGLOG_INIT(...) DebugLog::Initialize(__VA_ARGS__)
#define DEBUGLOG_SHUTDOWN() DebugLog::Shutdown()
