#pragma once

// A plugin section's "timing" key: a mode an Output display profile allows, for
// idle_format in place of the desktop mode, else the desktop mode and why. VP's only.

#include <ConfigFile.h>
#include <DisplayRefreshRatePolicy.h>

#include <cstdio>
#include <string>
#include <vector>

namespace SourcePluginStartTiming
{
	constexpr const char* Key = "timing";
	// "Same as the display", as is an absent key.
	constexpr const char* Display = "display";

	// Every Output display profile's allowed modes on the advanced policy, each once.
	inline std::vector<DisplayOutputMode> AllowedModes(const ConfigFile& config)
	{
		std::vector<DisplayOutputMode> modes;
		for (const std::string& section : config.GetSectionNames())
		{
			const std::string name = ConfigFile::NormalizeName(section);
			if (name != "output_display" && name.rfind("output_display.", 0) != 0)
				continue;
			std::string policy, list, error;
			if (!config.TryGetString(section, "mode_policy", policy) ||
				ConfigFile::NormalizeName(policy) != "advanced" ||
				!config.TryGetString(section, "allowed_modes", list))
				continue;
			std::vector<DisplayOutputMode> parsed;
			if (!ParseDisplayOutputModeList(list, parsed, error))
				continue;
			for (const DisplayOutputMode& mode : parsed)
			{
				bool listed = false;
				for (const DisplayOutputMode& known : modes)
					listed = listed || DisplayOutputModesExactlyEqual(known, mode);
				if (!listed)
					modes.push_back(mode);
			}
		}
		return modes;
	}

	// A listed mode keeps the desktop's sdr or pq; note says why a pick was not used.
	inline std::string Choose(const std::string& pick, const std::vector<DisplayOutputMode>& allowed,
		const std::string& desktop, std::string& note)
	{
		note.clear();
		if (pick.empty() || pick == Display)
			return desktop;
		DisplayOutputMode mode{};
		std::string error;
		if (!ParseDisplayOutputMode(pick, mode, error))
		{
			note = "timing '" + pick + "' is not a display mode (" + error + ")";
			return desktop;
		}
		bool listed = false;
		for (const DisplayOutputMode& known : allowed)
			listed = listed || DisplayOutputModesExactlyEqual(known, mode);
		if (!listed)
		{
			note = "timing " + FormatDisplayOutputMode(mode) +
				" is not in any Output display profile's Allowed display modes";
			return desktop;
		}
		const size_t space = desktop.rfind(' ');
		const std::string transfer = space == std::string::npos ? "sdr" : desktop.substr(space + 1);
		char format[64];
		sprintf_s(format, "%ux%u@%u/%u %s", mode.width, mode.height,
			mode.refreshRate.numerator, mode.refreshRate.denominator, transfer.c_str());
		return format;
	}
}
