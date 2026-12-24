#pragma once

#include "RendererProfileConfig.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>


namespace ProfileChangeOverlay
{
	constexpr unsigned int DefaultDisplaySeconds = 5;
	constexpr unsigned int MaximumDisplaySeconds = 60;
	constexpr unsigned long long FadeMilliseconds = 875;

	struct Timing
	{
		unsigned long long totalMilliseconds = 0;
		unsigned long long holdMilliseconds = 0;
		unsigned long long fadeMilliseconds = 0;

		bool Enabled() const { return totalMilliseconds != 0; }
	};

	inline Timing ResolveTiming(unsigned int seconds)
	{
		const unsigned long long total =
			static_cast<unsigned long long>(seconds) * 1000;
		const unsigned long long fade = std::min(total, FadeMilliseconds);
		return { total, total - fade, fade };
	}

	struct Item
	{
		enum class Indicator { None, Off, On, Preparing };
		std::string group;
		std::string label;
		std::string value;
		Indicator indicator = Indicator::None;
	};

    // One shared banner owns profile selections and preparation status.
    inline std::vector<Item> WithShaderStatus(const std::vector<Item>& profiles,
        bool preparing, bool failed = false) {
        auto items = profiles;
        items.erase(std::remove_if(items.begin(), items.end(), [](const Item& item) {
            return item.group == "shader_preparation";
        }), items.end());
        if (preparing || failed) items.push_back({"shader_preparation", "Shaders",
            preparing ? "Preparing..." : "Unavailable",
            preparing ? Item::Indicator::Preparing : Item::Indicator::None});
        return items;
    }

	inline std::string GroupLabel(const std::string& group)
	{
		if (group == "display") return "Rendering";
		if (group == "color") return "Color / Output";
		if (group == "output") return "Output";
		if (group == "viewport") return "Screen";
		if (group == "input") return "Input";
		if (group == "scaling") return "Scaling";
		if (group == "queue") return "Queue";
		if (group == "lldv") return "LLDV";
		if (group == "nls") return "NLS";
		if (group == "standard_shaders") return "Standard shaders";
		if (group.empty()) return "Profile";
		std::string label = group;
		label[0] = static_cast<char>(std::toupper(
			static_cast<unsigned char>(label[0])));
		return label;
	}

	inline std::string ProfileLabel(const std::string& profile)
	{
		std::string expanded;
		expanded.reserve(profile.size());
		for (size_t index = 0; index < profile.size(); ++index)
		{
			if (profile[index] != '_')
			{
				expanded.push_back(profile[index]);
				continue;
			}
			if (index + 1 < profile.size() && profile[index + 1] == '_')
			{
				expanded.push_back('_');
				++index;
			}
			else
				expanded.push_back(' ');
		}

		std::string result;
		for (size_t start = 0; start < expanded.size();)
		{
			const size_t end = expanded.find(' ', start);
			std::string word = expanded.substr(start,
				end == std::string::npos ? std::string::npos : end - start);
			std::string normalized = word;
			std::transform(normalized.begin(), normalized.end(),
				normalized.begin(), [](unsigned char character)
				{
					return static_cast<char>(std::tolower(character));
				});
			if (normalized == "rec709") word = "Rec709";
			else if (normalized == "bt2020") word = "BT2020";
			else if (normalized == "tv") word = "TV";
			else if (normalized == "vp") word = "VP";
			else if (normalized == "lldv") word = "LLDV";
			else if (normalized == "hdr") word = "HDR";
			else if (normalized == "sdr") word = "SDR";
			else if (normalized == "pq") word = "PQ";
			else if (!word.empty())
				word[0] = static_cast<char>(std::toupper(
					static_cast<unsigned char>(word[0])));
			if (!result.empty()) result.push_back(' ');
			result += word;
			if (end == std::string::npos) break;
			start = end + 1;
		}
		return result.empty() ? profile : result;
	}

	inline bool HasConfiguredShaderFile(
		const RendererProfileConfig::Profile& profile)
	{
		for (const char* key : { "hlsl_file", "glsl_file" })
		{
			const auto file = profile.settings.find(key);
			if (file != profile.settings.end() &&
				!ConfigFile::Trim(file->second).empty())
				return true;
		}
		return false;
	}

	// OSD meaning is derived from configured files, never from an identifier or
	// label. Thus a profile named "Off" may enable a shader, while any profile
	// with both backend files blank is displayed as Off.
	inline std::string ShaderSelectionStatus(
		const RendererProfileConfig::Model& model,
		const std::string& groupName,
		const RendererProfileConfig::Selection& selection)
	{
		std::vector<std::string> labels;
		for (const std::string& name : selection)
		{
			const auto profile = model.profiles.find(groupName + "." + name);
			if (profile == model.profiles.end() ||
				!HasConfiguredShaderFile(profile->second))
				continue;
			std::string label = ConfigFile::Trim(profile->second.label);
			labels.push_back(label.empty() ? ProfileLabel(name) : label);
		}
		if (labels.empty()) return "off";
		std::string status = "on:";
		for (size_t index = 0; index < labels.size(); ++index)
		{
			if (index) status += " + ";
			status += labels[index];
		}
		return status;
	}

	inline const std::vector<std::string>& PreferredOrder()
	{
		static const std::vector<std::string> order = {
			"display", "color", "output", "viewport", "zoom", "subtitles", "input",
			"scaling", "queue", "lldv", "standard_shaders", "nls"
		};
		return order;
	}

	inline std::string ConfiguredLabel(const ConfigFile* config,
		const std::string& section, const std::string& fallback)
	{
		std::string label;
		if (config && config->TryGetString(section, "label", label) && !label.empty())
			return label;
		return fallback;
	}

	inline std::vector<Item> Collect(
		const std::set<std::string>& groups,
		const std::map<std::string, std::string>& current,
		const std::string& visibleScreenName = {}, const ConfigFile* config = nullptr)
	{
		std::set<std::string> remaining = groups;
		std::vector<std::string> ordered;
		for (const std::string& group : PreferredOrder())
			if (remaining.erase(group) != 0) ordered.push_back(group);
		ordered.insert(ordered.end(), remaining.begin(), remaining.end());

		std::vector<Item> items;
		for (const std::string& group : ordered)
		{
			const auto selection = current.find(group);
			if (selection == current.end()) continue;
			if (RendererProfileConfig::IsStateSection(group))
			{
				items.push_back({ group, ConfiguredLabel(config, group, group.substr(6)),
					ConfiguredLabel(config, group + "." + selection->second, selection->second) });
				continue;
			}
			Item item{ group, GroupLabel(group), ProfileLabel(selection->second) };
			if (group == "nls" || group == "standard_shaders")
			{
				constexpr const char* EnabledPrefix = "on:";
				if (selection->second.rfind(EnabledPrefix, 0) == 0)
				{
					item.value = selection->second.substr(3);
					item.indicator = Item::Indicator::On;
				}
				else
				{
					item.value = "Off";
					item.indicator = Item::Indicator::Off;
				}
			}
			else if (const auto* definition = config ? ProfileGroups::ForGroup(group) : nullptr)
			{
				// Keep IDs for change detection. Explicit labels bypass ID formatting.
				const auto section = ProfileSectionIdentity::Resolve(*config, definition->section, selection->second);
				item.value = ConfiguredLabel(config, section, item.value);
			}
			if (group == "viewport" && !visibleScreenName.empty())
				item.value = visibleScreenName;
			items.push_back(std::move(item));
		}
		return items;
	}

	inline std::vector<Item> CollectAll(
		const std::map<std::string, std::string>& current,
		const std::string& visibleScreenName = {}, const ConfigFile* config = nullptr)
	{
		std::set<std::string> groups;
		for (const auto& selection : current)
			groups.insert(selection.first);
		return Collect(groups, current, visibleScreenName, config);
	}

	inline std::map<std::string, std::string> FilterSingleOptionGroups(
		const std::map<std::string, std::string>& selections,
		const std::map<std::string, size_t>& optionCounts)
	{
		auto filtered = selections;
		for (const auto& count : optionCounts)
			if (count.second <= 1)
				filtered.erase(count.first);
		return filtered;
	}

	// Resolving operator-facing labels parses the optional renderer profile
	// configuration. Source facts such as hdr_metadata can change a runtime
	// snapshot without changing any selected profile; those updates do not need
	// to repeat that work. Explicit shader-state changes and configuration
	// publication may force a refresh through the same boundary.
	inline bool NeedsSelectionResolution(
		bool initialized,
		const RendererProfileConfig::Selections& previous,
		const RendererProfileConfig::Selections& current,
		bool force = false)
	{
		return force || !initialized || previous != current;
	}

	inline std::vector<Item> CollectChanges(
		const std::map<std::string, std::string>& previous,
		const std::map<std::string, std::string>& current,
		const std::string& visibleScreenName = {}, const ConfigFile* config = nullptr)
	{
		std::set<std::string> changed;
		auto displayCurrent = current;
		for (const auto& selection : current)
		{
			const auto old = previous.find(selection.first);
			if (old == previous.end() || old->second != selection.second)
				changed.insert(selection.first);
		}
		for (const auto& selection : previous)
			if (current.find(selection.first) == current.end())
			{
				changed.insert(selection.first);
				// Removing the final shader profile is an explicit transition to
				// unconfigured/Off, even though the group no longer exists in the
				// current selection map.
				if (selection.first == "nls" ||
					selection.first == "standard_shaders")
					displayCurrent[selection.first] = "off";
			}

		return Collect(changed, displayCurrent, visibleScreenName, config);
	}
}
