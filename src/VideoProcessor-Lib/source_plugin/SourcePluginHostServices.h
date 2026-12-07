#pragma once

// What a source plugin's host calls reach: VP's main window, registered here for
// its life. Every call comes on a plugin's own thread and may block.

#include <atomic>
#include <cstdint>

#include <source_plugin/vp_source_plugin.h>

class ISourcePluginHostServices
{
public:
	virtual ~ISourcePluginHostServices() = default;

	virtual int32_t WaitPresented(uint64_t sourceFrame, uint32_t timeoutMs,
		vp_source_presented& out) = 0;
};

namespace SourcePluginHostServices
{
	inline std::atomic<ISourcePluginHostServices*>& Slot()
	{
		static std::atomic<ISourcePluginHostServices*> services{ nullptr };
		return services;
	}

	// nullptr only once the capture input is removed: no plugin thread still calls.
	inline void Set(ISourcePluginHostServices* services)
	{
		Slot().store(services, std::memory_order_release);
	}

	inline ISourcePluginHostServices* Get()
	{
		return Slot().load(std::memory_order_acquire);
	}
}
