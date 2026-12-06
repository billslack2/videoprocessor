#pragma once

// "Crop exactly to the chart": while an aspect chart is up, the renderer's snapshot
// copy selects PATGEN's own Zoom profile, cropped to its ratio; nothing is saved.

#include <cstdint>
#include <string>
#include <vector>

namespace PatgenNoCrop
{
	// Never a stored profile name: those are lower-case (ConfigFile::NormalizeName).
	constexpr const char* SetAsideName = "PATGEN set aside";
	constexpr const char* Command = "exact_crop";
	constexpr const char* RatioCommand = "aspect_ratio";
	constexpr const char* AspectPrefix = "aspect_";
	// Sent when the generator's own input restarts; answered 0, VP keeps the
	// chart's crop and 1:1 for the next renderer.
	constexpr const char* KeepChartCommand = "keep_chart";

	// Shown 1:1 with Screen and Zoom set aside: their 1-pixel lines mean
	// nothing once resampled.
	inline bool IsOneToOneChart(const std::string& id)
	{
		return id == "resolution" || id == "focus";
	}
	template <typename Selections>
	void SetAside(Selections& selections)
	{
		selections["viewport"] = { SetAsideName };
		selections["zoom"] = { SetAsideName };
	}

	// Set in a Zoom profile: the renderer reads fixed_crop_aspect from no other.
	struct CropKey
	{
		const char* key;
		const char* value;    // nullptr: the chart's ratio
	};
	inline const std::vector<CropKey>& CropKeys()
	{
		static const std::vector<CropKey> keys = {
			{ "automatic_crop", "false" },
			{ "crop_narrower_content_to_fill_screen", "false" },
			{ "crop_wider_content_to_fill_screen", "false" },
			{ "fixed_crop_aspect", nullptr } };
		return keys;
	}

	// A named Zoom variant, never the root section, which is the user's.
	constexpr const char* ZoomProfileName = "patgen_exact_crop";
	inline std::string ZoomRoot(bool targetModel)
	{
		return targetModel ? "vprenderer.zoom" : "profiles.zoom";
	}

	// Added first in the copy's order: a Zoom group with no root section takes
	// its first variant as the baseline, so no key of the user's reaches the chart.
	template <typename Config, typename Selections>
	std::string CropExactly(Config& copy, bool targetModel, Selections& selections, const std::string& ratio)
	{
		const std::string root = ZoomRoot(targetModel);
		std::string name = ZoomProfileName;
		for (int suffix = 2; copy.HasSection(root + "." + name); ++suffix)
			name = std::string(ZoomProfileName) + "_" + std::to_string(suffix);
		const std::string section = root + "." + name;
		for (const CropKey& crop : CropKeys())
			copy.SetValueInMemory(section, crop.key, crop.value ? crop.value : ratio, true);
		selections["zoom"] = { name };
		return section;
	}

	inline bool ParseCommand(const std::string& command, bool& on)
	{
		const std::string prefix = std::string(Command) + " ";
		if (command.rfind(prefix, 0) != 0) return false;
		const std::string value = command.substr(prefix.size());
		if (value == "on") on = true;
		else if (value == "off") on = false;
		else return false;
		return true;
	}

	// "chart_clear" (the Patterns page rebuilt) counts as "chart off".
	inline bool ParseChart(const std::string& command, std::string& id)
	{
		if (command == "chart_clear")
		{
			id = "off";
			return true;
		}
		const std::string prefix = "chart ";
		if (command.rfind(prefix, 0) != 0) return false;
		id = command.substr(prefix.size());
		return true;
	}

	inline bool IsAspectChart(const std::string& id)
	{
		return id.rfind(AspectPrefix, 0) == 0;
	}

	inline std::string RatioQuery(const std::string& id)
	{
		return std::string(RatioCommand) + " " + id;
	}

	// The generator answers numerator << 16 | denominator; VP's fixed crop
	// takes ratios from 1 to 4.
	inline bool RatioText(int32_t answer, std::string& ratio)
	{
		if (answer <= 0) return false;
		const int numerator = answer >> 16, denominator = answer & 0xFFFF;
		if (numerator <= 0 || denominator <= 0 || numerator < denominator ||
			numerator > 4 * denominator)
			return false;
		ratio = std::to_string(numerator) + ":" + std::to_string(denominator);
		return true;
	}
}
