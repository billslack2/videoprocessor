#pragma once

// A source plugin's present waits: the plugin's thread asks, the render
// thread answers. One broker per DLL, so a wait outlives a renderer restart.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>

#include <source_plugin/vp_source_plugin.h>

class SourcePresentBroker
{
public:
	// The plugin's thread. Waits for a present, made after this call began,
	// of a frame whose counter is at least sourceFrame.
	int32_t WaitPresented(uint64_t sourceFrame, uint32_t timeoutMs, vp_source_presented& out)
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		const uint64_t after = m_presentSerial;
		const bool seen = m_changed.wait_for(lock, std::chrono::milliseconds(timeoutMs),
			[&] { return m_presentSerial > after && m_presented.source_frame >= sourceFrame; });
		if (!seen)
			return VP_SOURCE_ERROR_TIMEOUT;
		const uint32_t size = out.struct_size;
		std::memcpy(&out, &m_presented, size < sizeof(m_presented) ? size : sizeof(m_presented));
		out.struct_size = size;
		return VP_SOURCE_OK;
	}

	// The render thread, after every successful present.
	void Presented(const vp_source_presented& presented)
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_presented = presented;
			++m_presentSerial;
		}
		m_changed.notify_all();
	}

private:
	std::mutex m_mutex;
	std::condition_variable m_changed;
	uint64_t m_presentSerial = 0;
	vp_source_presented m_presented = {};
};
