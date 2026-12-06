#pragma once

// Config's Patterns page asks whether its chart is still on screen; the plugin's
// VP_SOURCE_ERROR_STATE is refused with ColourSpaceHasScreen, and the page resets.

#include <cstdint>
#include <source_plugin/vp_source_plugin.h>

namespace PatgenChartShowing
{
	constexpr const char* Command = "chart_showing";
	constexpr const char* ColourSpaceHasScreen = "ColourSpace has the screen.";

	inline bool ColourSpaceHasTheScreen(int32_t answer)
	{
		return answer == VP_SOURCE_ERROR_STATE;
	}
}
