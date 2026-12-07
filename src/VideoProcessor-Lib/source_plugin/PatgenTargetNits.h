#pragma once

// VP's target nits, the active Rendering profile's sdr_target_nits resolved as the
// renderer does, sent as "target_nits <cd/m2>" with the SDR gamma.

#include "ConfigFile.h"
#include "HdrTargetLuminance.h"
#include "RendererConfigView.h"

#include <cstdio>
#include <string>

namespace PatgenTargetNits
{
	// The renderer's default, PL_COLOR_SDR_WHITE.
	constexpr double BuiltIn = 203.0;

	// renderingSection: empty for no active rule.
	inline double Resolve(const ConfigFile& config, const std::string& renderingSection)
	{
		double nits = BuiltIn;
		std::string raw;
		double parsed = 0.0;
		if (RendererConfigView(config).TryGetDisplayString("sdr_target_nits", raw) &&
			HdrTargetLuminance::ParseWhite(ConfigFile::Trim(raw), parsed))
			nits = parsed;
		if (!renderingSection.empty() && config.TryGetString(renderingSection, "sdr_target_nits", raw) &&
			HdrTargetLuminance::ParseWhite(ConfigFile::Trim(raw), parsed))
			nits = parsed;
		return nits;
	}

	inline std::string Word(double nits)
	{
		char text[32];
		std::snprintf(text, sizeof text, "%g", nits);
		return text;
	}
}
