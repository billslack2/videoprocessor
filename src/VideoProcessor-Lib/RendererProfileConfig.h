#pragma once
#include "ProfileSectionIdentity.h"
#include "ProfileGroups.h"
#include "SubtitleDetectionOptimization.h"
#include "SubtitleGeneratedGrayStyle.h"

#include "ConfigFile.h"
#include "ColorOutputProfileMigration.h"
#include "CalibrationProfileMigration.h"
#include "ConfigSchema.h"
#include "MainConfigSchema.h"
#include "PresentationConfig.h"
#include "RendererConfigView.h"
#include "DisplayRuleExpression.h"
#include "AspectRatio.h"
#include "HdrTargetLuminance.h"
#include "ToneMappingTuning.h"
#include "MotionConfig.h"
#include "DisplayRefreshRatePolicy.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// Parsed representation of the VP-0028 renderer-profile configuration.  This
// deliberately has no renderer, GUI, or Windows dependency so startup
// validation and selection can be tested before a renderer is created.
namespace RendererProfileConfig
{
	constexpr unsigned DEFAULT_AR_OSCILLATION_PROTECTION_MS = 2000;
	constexpr unsigned MAX_AR_OSCILLATION_PROTECTION_SECONDS = 20;

	inline bool ParseArOscillationProtection(const std::string& text, unsigned& milliseconds)
	{
		double seconds = 0.0;
		if (!DisplayRuleExpression::ParseNumber(ConfigFile::Trim(text), seconds) ||
			!std::isfinite(seconds) || seconds < 0.0 || seconds > MAX_AR_OSCILLATION_PROTECTION_SECONDS)
			return false;
		milliseconds = static_cast<unsigned>(std::llround(seconds * 1000.0));
		return true;
	}

	inline bool ReadArOscillationProtection(const std::map<std::string, std::string>& settings,
		unsigned& milliseconds)
	{
		const auto value = settings.find("ar_oscillation_protection_seconds");
		return value == settings.end() || ParseArOscillationProtection(value->second, milliseconds);
	}

	// Subtitle analysis is intentionally sampled every third rendered frame and
	// may take up to roughly 125 ms to reaffirm a cue. A shorter hold is retained
	// safely by the renderer for compatibility, but is too easy to misconfigure
	// and makes cue release needlessly sensitive to individual samples.
	constexpr double MIN_SUBTITLE_HOLD_SECONDS = 0.25;
	constexpr double MAX_SUBTITLE_HOLD_SECONDS = 30.0;
	// Defaults for the independent Classic subtitle profile; explicit zero remains valid.
	constexpr uint64_t DEFAULT_CLASSIC_SUBTITLE_HOLD_MS = 2000;
    constexpr uint64_t DEFAULT_OFF_ZOOM_HOLD_MS = 2000;
	constexpr uint64_t DEFAULT_CLASSIC_SUBTITLE_ENGAGE_DRIFT_MS = 500;
	constexpr uint64_t DEFAULT_CLASSIC_SUBTITLE_RELEASE_DRIFT_MS = 2000;
	constexpr int DEFAULT_CLASSIC_SUBTITLE_PADDING_PIXELS = 20;
	constexpr int DEFAULT_SUBTITLE_TARGET_BUFFER_PIXELS = 10;
	constexpr int MAX_SUBTITLE_TARGET_BUFFER_PIXELS = 50;
	constexpr int DEFAULT_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT = 75;
	constexpr int MIN_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT = 10;
	constexpr int MAX_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT = 100;
	constexpr const char* DEFAULT_HDR_PEAK_ANALYSIS_POSITION = "top";

	inline bool OwnsSection(const std::string& section)
	{
		return RendererConfigView::OwnsSection(section) ||
            ColorOutputProfileMigration::IsArchive(section) || CalibrationProfileMigration::IsArchive(section) ||
			section == "general" ||
			section == "profile_groups" ||
			section == "profiles.input" ||
			section == "profiles.scaling" ||
			section == "profiles.display" ||
			section == "profiles.viewport" ||
			section == "output_display" ||
			section.rfind("output_display.", 0) == 0 ||
			section == "event_actions" ||
			section == "display_rules" ||
			section == "refresh_rate_commands" ||
			section.rfind("profile_groups.", 0) == 0 ||
			section.rfind("profiles.", 0) == 0 ||
			section.rfind("event_actions.", 0) == 0 ||
			section.rfind("actions.", 0) == 0 ||
			section.rfind("display_rules.", 0) == 0;
	}

    // Shared by application startup and Config Save/Apply. Keep this check in
    // one place so an editor-accepted migration cannot fail only at startup.
    inline bool ValidateOwnedSections(const ConfigFile& config, std::string& error)
    {
        error.clear();
        for (const auto& section : config.GetSectionNames())
            if (!MainConfigSchema::OwnsSection(section) && !OwnsSection(section))
            {
                error = "unknown configuration section [" + section + "]";
                return false;
            }
        return true;
    }

	inline std::string StatePath(const ConfigFile& config)
	{
		std::string path = config.GetLoadedPath();
		if (path.empty())
			path = ConfigFile::DEFAULT_FILENAME;
		const size_t separator = path.find_last_of("\\/");
		const size_t extension = path.find_last_of('.');
		if (extension != std::string::npos &&
			(separator == std::string::npos || extension > separator))
			path.resize(extension);
		return path + ".state";
	}

	using Selection = std::vector<std::string>;
	using Selections = std::map<std::string, Selection>;

	// Multi-member choices are typed throughout the resolver. Encoding exists
	// only at the durable state and legacy renderer-selector boundaries.
	inline Selection ParseSelection(const std::string& value)
	{
		std::vector<std::string> selections;
		std::istringstream input(value);
		std::string selection;
		while (std::getline(input, selection, '|'))
			if (!selection.empty()) selections.push_back(selection);
		return selections;
	}

	inline std::string FormatSelection(const Selection& selections)
	{
		std::ostringstream output;
		for (size_t index = 0; index < selections.size(); ++index)
		{
			if (index) output << '|';
			output << selections[index];
		}
		return output.str();
	}

	inline std::map<std::string, std::string> FormatSelections(
		const Selections& selections)
	{
		std::map<std::string, std::string> formatted;
		for (const auto& selection : selections)
			formatted.emplace(selection.first, FormatSelection(selection.second));
		return formatted;
	}

	struct Profile
	{
		std::string group;
		std::string name;
		// Operator-facing name, currently configured for Screen Config profiles.
		std::string label;
		// An optional chord that advances through matching profiles in this group.
		std::string cycleShortcut;
		std::string when;
		DisplayRuleExpression::Expression whenExpression;
		int priority = 0;
		std::map<std::string, std::string> settings;
	};

	struct Group
	{
		std::string name;
		std::vector<std::string> profiles;
		std::string defaultSelection;
		// Shader groups use a section namespace rather than inheriting settings
		// into a renderer configuration.  Standard shaders are intentionally
		// composable; every matching member is selected in file order.
		bool multiSelection = false;
		std::string resetWhen;
		DisplayRuleExpression::Expression resetExpression;
		bool persistSelection = true;
		bool stateOnly = false;
		std::string label;
	};

	struct Model
	{
		PresentationConfig::DelayOptions delayDefaults;
		bool persistSelection = true;
		std::vector<std::string> warnings;
		std::vector<Group> groups;
		std::map<std::string, Profile> profiles;
		// Populated only for application-owned Rendering rules that use selections.
		std::set<std::string> displayRuleInputs;
		int eventActionDelaySeconds = 5;
		struct EventAction
		{
			std::string name;
			std::vector<std::string> events;
			std::string when;
			DisplayRuleExpression::Expression whenExpression;
			std::string program;
			std::string arguments;
			std::string workingDirectory;
			// Actions with the same non-empty role share one pending debounce
			// slot. This lets mutually exclusive actions (for example Rec709 and
			// BT2020 state writers) use newest-trigger-wins semantics.
			std::string coalesceRole;
			// The built-in renderer is identified by backend. A named target is
			// resolved through [renderer_alias] to this one-based UI selector
			// index; zero is reserved for the built-in and wildcard targets.
			std::string renderer = "vprenderer";
			int rendererSelectorIndex = 0;
			int delaySeconds = 5;
			Selections profileActivations;
			bool evaluateAtStartup = false;
		};
		std::vector<EventAction> actions;
	};

	struct KeySelection
	{
		std::string group;
		Selection profiles;
		bool resetToAutomatic = false;
	};

	struct AutomaticSelection
	{
		std::string group;
		Selection profiles;
		bool configuredDefault = false;
	};

	struct ResolvedViewport
	{
		std::string group = "viewport";
		std::string profile = "default";
		std::string profileLabel;
		// Zoom is independently selectable from physical screen geometry.
		// Keeping both names makes diagnostics and OSD state unambiguous.
		std::string zoomProfile = "default";
		AspectRatio screenAspect{ 16, 9, 16.0 / 9.0 };
		std::string screenAspectInput;
		bool hasScreenAspect = false;
		std::string verticalAlignment = "center";
		int screenEdgePadding = 0;
		bool autoPictureAlignment = false;
		AspectRatio anamorphicScale{ 1, 1, 1.0 };
		// automatic_crop is retained for compatibility with existing profiles.
		// The two fill settings independently enable trusted automatic crop.
		bool automaticCrop = false;
		unsigned arOscillationProtectionMs = DEFAULT_AR_OSCILLATION_PROTECTION_MS;
		bool cropNarrowerContentToFillScreen = false;
		AspectRatio cropNarrowerContentAspectLimit{ 1, 1, 1.0 };
		bool hasCropNarrowerContentAspectLimit = false;
		bool cropWiderContentToFillScreen = false;
		AspectRatio cropWiderContentAspectLimit{ 1, 1, 1.0 };
		bool hasCropWiderContentAspectLimit = false;
		// A fixed crop is independent of the physical screen aspect. When set,
		// trusted content is center-cropped to this exact source aspect before
		// the normal screen fit is performed.
		AspectRatio fixedCropAspect{ 1, 1, 1.0 };
		bool hasFixedCropAspect = false;
		bool subtitleFit = false;
		bool hdrPeakAnalysisPictureOnly = false;
		bool hdrPeakAnalysisMotionCompensation = false;
		int hdrPeakAnalysisHeightPercent =
			DEFAULT_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT;
		std::string hdrPeakAnalysisPosition =
			DEFAULT_HDR_PEAK_ANALYSIS_POSITION;
		uint64_t subtitleHoldMilliseconds = 2000;
		uint64_t subtitleEngageDriftMilliseconds = 0;
		uint64_t subtitleReleaseDriftMilliseconds = 0;
		int subtitlePaddingPixels = 20;
		int subtitleTargetBufferPixels =
			DEFAULT_SUBTITLE_TARGET_BUFFER_PIXELS;
		uint64_t generation = 0;
	};

	// Queue is application-owned, unlike the renderer profile groups.  It is
	// nevertheless parsed with the same strict profile grammar and key-chord
	// expressions so selections compose across groups.
	struct ResolvedQueue
	{
		std::string group = "queue";
		std::string profile;
		bool hasQueueSize = false;
		size_t queueSize = 0;
		bool hasPresentationQueueDepth = false;
		PresentationConfig::DelayOptions delay;
		int presentationQueueDepth = PresentationConfig::DefaultDepth;
		int PresentationDepth(const ConfigFile& config) const {
			return hasPresentationQueueDepth ? presentationQueueDepth : PresentationConfig::Depth(config);
		}
		bool hasLeadFrames = false;
		size_t leadFrames = 0;
		bool hasTargetFrames = false;
		size_t targetFrames = 0;
		bool hasActivePictureLookaheadFrames = false;
		size_t activePictureLookaheadFrames = 0;
		bool hasStartupPrerollFrames = false;
		size_t startupPrerollFrames = 0;
		bool hasResetAfterRendererRestartSeconds = false;
		int resetAfterRendererRestartSeconds = 0;
		bool hasResetQueueTooLargePercent = false;
		int resetQueueTooLargePercent = 0;
	};

	// The source path reports LLDV metadata only when it synthesizes HDR data.
	// These are VP's established fallbacks for that synthesis, centralized so
	// configuration resolution and the dialog never drift between the legacy
	// and opt-in detection modes.
	struct LldvMetadata
	{
		double maxCll = 1000.0;
		double maxFall = 1000.0;
		double masteringMinLuminance = 0.0001;
		double masteringMaxLuminance = 1000.0;
	};

	inline LldvMetadata DefaultLldvMetadata(bool useNewLldvHeuristic)
	{
		if (useNewLldvHeuristic)
			return { 1000.0, 401.0, 0.001, 4000.0 };
		return {};
	}

	// LLDV is application-owned metadata policy, but it follows the same
	// ordered-profile selection model as queue. Values are optional so a
	// profile can inherit a baseline field or preserve VP's mode-specific
	// effective default when no profile field supplies it.
	struct ResolvedLldv
	{
		bool hasDolbyVisionTunnel = false;
		bool dolbyVisionTunnel = false;
		std::string group = "lldv";
		std::string profile;
		bool hasMaxCll = false;
		double maxCll = 0.0;
		bool hasMaxFall = false;
		double maxFall = 0.0;
		bool hasMasteringMinLuminance = false;
		double masteringMinLuminance = 0.0;
		bool hasMasteringMaxLuminance = false;
		double masteringMaxLuminance = 0.0;

		// Old configurations continue to use the application/command-line flag.
		bool UseDolbyVisionTunnel(bool legacyEnabled) const
		{
			return hasDolbyVisionTunnel ? dolbyVisionTunnel : legacyEnabled;
		}

		LldvMetadata EffectiveMetadata(bool useNewLldvHeuristic) const
		{
			LldvMetadata effective = DefaultLldvMetadata(
				useNewLldvHeuristic);
			if (hasMaxCll) effective.maxCll = maxCll;
			if (hasMaxFall) effective.maxFall = maxFall;
			if (hasMasteringMinLuminance)
				effective.masteringMinLuminance = masteringMinLuminance;
			if (hasMasteringMaxLuminance)
				effective.masteringMaxLuminance = masteringMaxLuminance;
			return effective;
		}
	};

	inline bool ValidateExpressionVariables(
		const DisplayRuleExpression::Expression& expression,
		const std::set<std::string>& allowed, const std::string& context,
		std::string& error)
	{
		for (const std::string& variable : expression.Variables())
			if (allowed.find(variable) == allowed.end())
			{
				error = context + " cannot use variable '$" + variable + "'";
				return false;
			}
		return true;
	}

	inline bool IsRendererChildNamespace(const std::string& name);

	inline bool IsUnified(const ConfigFile& config)
	{
		if (config.HasSection(RendererConfigView::VPRENDERER_SECTION))
			return true;
		if (config.HasSection("profile_groups") || config.HasSection("general") ||
			config.HasSection("event_actions") || config.HasSection("profiles.input") ||
			config.HasSection("profiles.scaling") || config.HasSection("profiles.display") ||
			config.HasSection("profiles.viewport"))
			return true;
		for (const std::string& section : config.GetSectionNames())
		{
			if (section.rfind("profile_groups.", 0) == 0 ||
				section.rfind("profiles.", 0) == 0 ||
				section.rfind("event_actions.", 0) == 0)
				return true;
			if (section.rfind("vprenderer.", 0) == 0)
			{
				const std::string name = section.substr(11);
				if (!name.empty() && name.find('.') == std::string::npos &&
					!IsRendererChildNamespace(name))
					return true;
			}
		}
		return false;
	}

	inline std::vector<std::string> SplitNames(const std::string& text)
	{
		std::vector<std::string> names;
		std::istringstream input(text);
		std::string name;
		while (std::getline(input, name, ','))
		{
			name = ConfigFile::NormalizeName(name);
			if (!name.empty()) names.push_back(name);
		}
		return names;
	}

	inline bool ParseInteger(const std::string& text, int minimum, int maximum, int& value)
	{
		try
		{
			const std::string trimmed = ConfigFile::Trim(text);
			size_t consumed = 0;
			const long parsed = std::stol(trimmed, &consumed);
			if (consumed != trimmed.size() || parsed < minimum || parsed > maximum) return false;
			value = static_cast<int>(parsed);
			return true;
		}
		catch (const std::exception&) { return false; }
	}

	inline bool IsIdentifier(const std::string& value)
	{
		if (value.empty() || value.size() > 64 ||
			!std::isalpha(static_cast<unsigned char>(value.front()))) return false;
		return std::all_of(value.begin() + 1, value.end(), [](unsigned char c)
			{ return std::isalnum(c) || c == '_' || c == '-'; });
	}

	// Viewport section identifiers are intentionally machine-facing.  The
	// operator-facing label is separate metadata so it may contain spaces and
	// never becomes part of a runtime profile selection.
	inline bool IsReservedViewportIdentifier(const std::string& value)
	{
		// ResolveViewport("default") deliberately means the built-in fallback,
		// so accepting a section with this name would make it impossible to
		// resolve unambiguously.
		return ConfigFile::NormalizeName(value) == "default";
	}

	inline bool IsChoice(const std::string& value,
		std::initializer_list<const char*> choices)
	{
		const std::string normalized = ConfigFile::NormalizeName(value);
		for (const char* choice : choices)
			if (normalized == choice) return true;
		return false;
	}

	inline bool IsBoolean(const std::string& value)
	{
		return IsChoice(value, { "1", "0", "true", "false", "yes", "no", "on", "off" });
	}

	inline bool ParseBoolean(const std::string& text, bool& value)
	{
		const std::string normalized = ConfigFile::NormalizeName(text);
		if (normalized == "1" || normalized == "true" ||
			normalized == "yes" || normalized == "on")
		{
			value = true;
			return true;
		}
		if (normalized == "0" || normalized == "false" ||
			normalized == "no" || normalized == "off")
		{
			value = false;
			return true;
		}
		return false;
	}

	inline bool IsNumberInRange(const std::string& text, double minimum,
		double maximum, bool maximumInclusive = true)
	{
		double value = 0.0;
		if (!DisplayRuleExpression::ParseNumber(ConfigFile::Trim(text), value)) return false;
		return value >= minimum && (maximumInclusive ? value <= maximum : value < maximum);
	}

	inline bool IsAspectInRange(const std::string& text, double minimum, double maximum)
	{
		AspectRatio aspect;
		std::string error;
		return AspectRatioParser::Parse(
			text, minimum, maximum, aspect, error);
	}

	inline bool CanonicalizeKeyChord(const std::string& chord,
		std::string& canonical)
	{
		canonical.clear();
		std::string key;
		bool control = false;
		bool alt = false;
		bool shift = false;
		size_t start = 0;
		while (start <= chord.size())
		{
			const size_t end = chord.find('+', start);
			const std::string token = ConfigFile::Trim(chord.substr(start, end - start));
			if (token.empty()) return false;
			const std::string normalized = ConfigFile::NormalizeName(token);
			if (normalized == "ctrl" || normalized == "control") control = true;
			else if (normalized == "alt") alt = true;
			else if (normalized == "shift") shift = true;
			else
			{
				if (!key.empty()) return false;
				key = token;
			}
			if (end == std::string::npos) break;
			start = end + 1;
		}
		if (key.empty()) return false;
		const std::string normalized = ConfigFile::NormalizeName(key);
		std::string canonicalKey;
		if (normalized == "escape" || normalized == "esc") canonicalKey = "Esc";
		else if (normalized == "enter" || normalized == "return") canonicalKey = "Enter";
		else if (normalized.size() >= 2 && normalized[0] == 'f')
		{
			int number = 0;
			if (!ParseInteger(normalized.substr(1), 1, 24, number)) return false;
			canonicalKey = "F" + std::to_string(number);
		}
		else if (key.size() == 1 &&
			std::isalnum(static_cast<unsigned char>(key.front())) != 0)
		{
			canonicalKey.assign(1, static_cast<char>(
				std::toupper(static_cast<unsigned char>(key.front()))));
		}
		else return false;
		if (control) canonical += "Ctrl+";
		if (alt) canonical += "Alt+";
		if (shift) canonical += "Shift+";
		canonical += canonicalKey;
		return true;
	}

	inline bool IsRegistrableKeyChord(const std::string& chord)
	{
		std::string canonical;
		return CanonicalizeKeyChord(chord, canonical);
	}

	inline bool MergeShortcutIntoWhen(const std::string& shortcut,
		const std::string& owner, std::string& when, std::string& error)
	{
		const std::string chord = ConfigFile::Trim(shortcut);
		if (chord.empty()) return true;
		std::string canonicalChord;
		if (!CanonicalizeKeyChord(chord, canonicalChord))
		{
			error = owner + " shortcut must be one key with optional Ctrl, Alt, or Shift modifiers";
			return false;
		}
		std::string escaped;
		for (const char character : canonicalChord)
		{
			if (character == '\\' || character == '"') escaped.push_back('\\');
			escaped.push_back(character);
		}
		const std::string shortcutExpression = "${key}==\"" + escaped + "\"";
		when = ConfigFile::Trim(when);
		when = when.empty() ? shortcutExpression : "(" + when + ") || " + shortcutExpression;
		return true;
	}

    // Off owns its independent release timer; Classic/moved profiles do not use it.
    inline uint64_t ResolveOffZoomHoldMs(const std::map<std::string,std::string>& settings)
    {
        const auto found=settings.find("off_zoom_hold_seconds");
        double seconds=0.0;
        if(found==settings.end() || !DisplayRuleExpression::ParseNumber(ConfigFile::Trim(found->second),seconds) ||
            !std::isfinite(seconds) || seconds<0.0 || seconds>MAX_SUBTITLE_HOLD_SECONDS)
            return DEFAULT_OFF_ZOOM_HOLD_MS;
        return static_cast<uint64_t>(std::llround(seconds*1000.0));
    }

    // Reduction belongs only to moved profiles. Invalid/missing values keep
    // the original size; Classic and Off never inherit a moved-mode setting.
    inline int ResolveSubtitleTextReduction(const std::map<std::string,std::string>& settings)
    {
        const auto type=settings.find("type"),value=settings.find("text_reduction_percent");
        if(type==settings.end() || value==settings.end())return 0;
        const auto mode=ConfigFile::NormalizeName(type->second);
        int reduction=0;
        return (mode=="generated_gray" || mode=="black") && ParseInteger(value->second,0,75,reduction)
            ? reduction : 0;
    }

    struct SubtitleBackgroundLayout
    {
        bool roundedCorners = true;
        bool floatBackground = false;
    };

    inline SubtitleBackgroundLayout ResolveSubtitleBackgroundLayout(const std::map<std::string,std::string>& settings)
    {
        SubtitleBackgroundLayout layout;
        const auto type=settings.find("type");
        if(type==settings.end()) return layout;
        const auto mode=ConfigFile::NormalizeName(type->second);
        if(mode!="generated_gray" && mode!="black") return layout;
        const auto rounded=settings.find("rounded_corners"), edge=settings.find("background_edge");
        if(rounded!=settings.end()) ParseBoolean(rounded->second,layout.roundedCorners);
        if(edge!=settings.end()) layout.floatBackground=ConfigFile::NormalizeName(edge->second)=="float";
        return layout;
    }

    inline bool IsLegacySubtitleKey(const std::string& key)
    {
        return key.rfind("subtitle_", 0) == 0 || key.rfind("scope_subtitle_", 0) == 0;
    }

	inline bool ValidateProfileSetting(const std::string& group, const std::string& key,
		const std::string& value, std::string& expected)
	{
        if (group == "subtitles") {
            if (key == "type") return IsChoice(value, { "off", "classic", "generated_gray", "black" });
            if (key == "subtitle_analysis_cadence") return IsChoice(value, { "paired", "every_frame" });
            if (key == "subtitle_script_hint") return IsChoice(value, { "general", "latin", "cjk", "arabic", "thai" });
            if (key == "hdr_peak_analysis_picture_only" || key == "hdr_peak_analysis_motion_compensation") return IsBoolean(value);
            if (key == "hdr_peak_analysis_height_percent") { int n=0; return ParseInteger(value,MIN_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT,MAX_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT,n); }
            if (key == "hdr_peak_analysis_position") return IsChoice(value,{"top","center","bottom"});
            // Retired trial settings remain readable for compatibility; runtime ignores them.
            if (key == "background_fallback_top_pixels" || key == "background_fallback_side_pixels") { int n=0; return ParseInteger(value,0,200,n); }
            if (key == "background_sanity_guard" || key == "rounded_corners" || key == "temporal_fill") return IsBoolean(value);
            if (key == "cleanup_fill") return IsChoice(value, { "mirror", "stretch", "temporal", "surround", "stable_surround" });
            if (key == "background_edge") return IsChoice(value, { "extend", "float" });
            if (key == "text_reduction_percent") { int n=0; return ParseInteger(value,0,75,n); }
            if (key == "minimum_headroom_pixels") { int n=0; return ParseInteger(value,0,200,n); }
            if (key == "offset_pixels") { int n=0; return ParseInteger(value,0,500,n); }
            if (key == "subtitle_hold_seconds") return IsNumberInRange(value, MIN_SUBTITLE_HOLD_SECONDS, MAX_SUBTITLE_HOLD_SECONDS);
            if (key == "off_zoom_hold_seconds") return IsNumberInRange(value,0.0,MAX_SUBTITLE_HOLD_SECONDS);
            if (key == "subtitle_engage_drift_ms" || key == "subtitle_release_drift_ms") { int n=0; return ParseInteger(value,0,30000,n); }
            if (key == "subtitle_target_buffer_pixels") { int n=0; return ParseInteger(value,0,MAX_SUBTITLE_TARGET_BUFFER_PIXELS,n); }
            // offset_pixels is the Classic padding as well as the moved-mode inset.

            if (key == "subtitle_hold_ms") { int n=0; return ParseInteger(value,0,1000,n); }
            if (key == "subtitle_near_bar_px") { int n=0; return ParseInteger(value,0,200,n); }
            if (key == "subtitle_text_color" || key == "subtitle_generated_gray_color" || key == "subtitle_generated_gray_border_color") {
                std::array<float,3> rgb; return ParseSubtitleRgbHex(value,rgb);
            }
            if (key == "subtitle_generated_gray_opacity" || key == "subtitle_generated_gray_border_opacity") return IsNumberInRange(value,0,1);
            if (key == "subtitle_generated_gray_blur_px") return IsNumberInRange(value,0,30);
            if (key == "subtitle_generated_gray_max_luminance") return IsNumberInRange(value,0.01,1);
            if (key == "subtitle_generated_gray_border_width") return IsNumberInRange(value,0,8);
            expected="a subtitle type, inward offset, or supported advanced subtitle setting";
            return false;
        }

		if (group == "input")
        {
            const int tuning = ToneMappingTuning::Find(key);
            if (tuning >= 0) {
                ToneMappingTuning::Override parsed;
                expected = "Auto or a number within the tone-mapping range";
                return ToneMappingTuning::Parse(tuning, value, parsed);
            }
			if (key == "tone_mapping") return IsChoice(value, { "auto", "spline", "bt2390", "st2094-40", "reinhard" });
			if (key == "gamut_mapping") return IsChoice(value, { "auto", "perceptual", "softclip", "relative", "desaturate" });
			if (key == "peak_detection") return IsChoice(value, { "auto", "off", "default", "high_quality", "on" });
			if (key == "dynamic_target" || key == "custom_tone_mapping") return IsBoolean(value);
			if (key == "contrast_recovery") return IsChoice(value, { "auto" }) || IsNumberInRange(value, 0.0, 2.0);
			if (key == "sdr_input_transfer") return IsChoice(value, { "auto", "bt1886", "srgb", "1.8", "2.0", "2.2", "2.4", "2.6", "2.8" });
			if (key == "sdr_adjust_gamma") return IsChoice(value, { "auto", "on", "off", "passthrough" });
			expected = "an input-owned setting"; return false;
		}
        if (group == "motion") {
            if(key=="smooth_motion")return IsChoice(value,{"off","auto","always"});
            if(key=="frame_mixer")return IsChoice(value,{"oversample","hermite","linear","cubic","mitchell_clamp"});
            if(key=="filmfi" || key=="filmfi_sports")return IsBoolean(value);
            if(key=="filmfi_processing") {
                expected="preset or advanced";
                return value=="preset" || value=="advanced";
            }
            if(key=="filmfi_cadence") {
                expected="film, 60, 30 or 20";
                return MotionConfig::ProcessingCadence(value);
            }
            if(key=="filmfi_midpoint") {
                expected="single, subframe or pan";
                return MotionConfig::MidpointChoice(value);
            }
            if(MotionConfig::AdvancedSetting(key)) {
                expected="preset";
                for(const auto* choice:MotionConfig::AdvancedChoices[MotionConfig::ControlIndex(key)])
                    if(choice)expected+=", "+std::string(choice);
                return MotionConfig::ValidAdvanced(key,value);
            }
            if(key=="filmfi_sports_mode")return MotionConfig::SportsMode(value);
            if(key=="filmfi_sports_fps") {
                expected="20, 30 or 60";
                int fps=0;
                return MotionConfig::ParseFilmFiSportsFps(value,fps);
            }
            if(key=="filmfi_strength") {
                expected="a percentage from 5 to 100 in steps of 5";
                int strength=0;
                return MotionConfig::ParseFilmFiStrength(value,strength);
            }
            if(key=="filmfi_refresh_rate") {
                expected="best, prefer_2x, advanced, 59.94, or 60";
                std::string rate;
                return MotionConfig::ParseFilmFiRefreshRate(value,rate);
            }
            if(MotionConfig::FilmFiModeSetting(key)) {
                expected="auto or a progressive output mode from 47 to 61 Hz";
                DisplayOutputMode mode;
                return MotionConfig::ParseFilmFiMode(value,mode);
            }
            if(key=="deinterlace")return IsChoice(value,{"auto","off","force"});
            if(key=="deinterlace_algorithm")return IsChoice(value,{"weave","bob","yadif","bwdif"});
            if(key=="field_order")return IsChoice(value,{"auto","top","bottom"});
            if(key=="deinterlace_cadence")return IsChoice(value,{"field","frame"});
            if(key=="deinterlace_skip_spatial")return IsBoolean(value);
            expected="a motion-owned setting";return false;
        }
		if (group == "scaling")
		{
            if(key=="chroma_upscaler")return IsChoice(value,{"bilinear","bicubic","lanczos","ewa_lanczos","ewa_lanczossharp"});
			if (key == "quality") return IsChoice(value, { "fast", "balanced", "high" });
			if (key == "upscaler") return IsChoice(value, { "auto", "none", "nearest", "bilinear", "oversample", "bicubic", "gaussian", "catmull_rom", "lanczos", "ewa_lanczos", "ewa_lanczossharp", "ewa_lanczos4sharpest" });
			if (key == "downscaler")
			{
				// Accept the two removed spellings only as legacy input so an old
				// configuration can start and be repaired by the editor. The runtime
				// deliberately treats them as omitted/Auto; neither remains a
				// supported downscaling choice.
				return IsChoice(value, { "auto", "gpu", "box", "hermite", "bilinear",
					"bicubic", "gaussian", "catmull_rom", "mitchell", "lanczos",
					"none", "ewa_lanczos" });
			}
			if (key == "sigmoid") return IsChoice(value, { "auto", "on", "off" });
			if (key == "dithering") return IsChoice(value, { "auto", "on", "off",
				"blue_noise", "ordered_lut", "ordered_fixed", "white_noise",
				"error_diffusion_simple", "error_diffusion_false_fs",
				"error_diffusion_sierra_lite", "error_diffusion_floyd_steinberg",
				"error_diffusion_atkinson", "error_diffusion_jarvis_judice_ninke",
				"error_diffusion_stucki", "error_diffusion_burkes",
				"error_diffusion_sierra2", "error_diffusion_sierra3" });
			if (key == "deband_strength") return IsChoice(value, { "auto", "off", "light", "default" });
			// Dither precision moved here with dithering; Rendering profiles still
			// accept it so older configurations load.
			if (key == "display_bit_depth") return IsChoice(value, { "auto", "output", "8", "10" });
			expected = "a scaling-owned setting"; return false;
		}
		if (group == "display")
		{
			if ((key == "subtitle_bbox_test" || key == "subtitle_cut_paste_test")) return IsBoolean(value);
        if(key=="subtitle_detection_optimization"){int mode=0;return ParseSubtitleDetectionOptimization(value,mode);}
			if (key == "subtitle_near_bar_px") { int parsed=0; return ParseInteger(value,0,200,parsed); }
        if (key == "subtitle_hold_ms") { int parsed=0; return ParseInteger(value,0,1000,parsed); }
        if (key == "subtitle_box_padding_mode") return IsChoice(value,{"glyph","fixed"});
        if (key == "subtitle_box_padding_sides_percent" || key == "subtitle_box_padding_top_percent" || key == "subtitle_box_padding_bottom_percent") { int parsed=0; return ParseInteger(value,0,200,parsed); }
		if (key == "subtitle_box_padding_sides" || key == "subtitle_box_padding_top" || key == "subtitle_box_padding_bottom" || key == "subtitle_move_inset") { int parsed=0; return ParseInteger(value,0,500,parsed); }
			if (key == "subtitle_text_color" || key == "subtitle_generated_gray_color" || key == "subtitle_generated_gray_border_color") {
				if (value.size() != 6) return false;
				return std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
			}
			if (key == "subtitle_generated_gray_opacity" || key == "subtitle_generated_gray_border_opacity")
				return IsNumberInRange(value, 0.0, 1.0);
			if (key == "subtitle_generated_gray_max_luminance")
				return IsNumberInRange(value, 0.01, 1.0);
			if (key == "subtitle_generated_gray_blur_px")
				return IsNumberInRange(value, 0.0, 30.0);
			if (key == "subtitle_generated_gray_border_width")
				return IsNumberInRange(value, 0.0, 8.0);
		if (key == "subtitle_cut_paste_background") return IsChoice(value,
				{ "rectangle", "transparent", "blend", "black", "dark_gray", "generated_gray" });
			if (key == "calibration_lut_enabled") return IsBoolean(value);
			if (key == "calibration_lut_bt709" ||
				key == "calibration_lut_p3_d65" ||
				key == "calibration_lut_bt2020")
			{
				const std::string normalized = ConfigFile::NormalizeName(value);
				return normalized == "none" || (normalized.size() > 5 &&
					normalized.substr(normalized.size() - 5) == ".cube");
			}
			if (key == "display_bit_depth") return IsChoice(value, { "auto", "output", "8", "10" });
			if (key == "sdr_target_nits")
			{
				expected = "a finite HDR-to-SDR target above 0.000001 and at most 10000 nits (and above target black; SDR input is unaffected)";
                double nits = 0.0;
                return HdrTargetLuminance::ParseWhite(ConfigFile::Trim(value), nits);
			}
			if (key == "sdr_black_nits") return IsChoice(value, { "auto" }) || IsNumberInRange(value, 0.0, HdrTargetLuminance::Maximum, false);
			if (key == "sdr_lut_input_gamma") return IsChoice(value, { "passthrough", "bt1886", "srgb", "1.8", "2.0", "2.2", "2.4", "2.6", "2.8" });
			if (key == "hdr_tone_map_target_gamma") return IsChoice(value, { "bt1886", "srgb", "1.8", "2.0", "2.2", "2.4", "2.6", "2.8" });
			if (key == "calibration_lut_input_gamma" || key == "calibration_lut_input_transfer") return IsChoice(value, { "display", "bt1886", "srgb", "1.8", "2.0", "2.2", "2.4", "2.6", "2.8" });
			if (key == "output_gamma") return IsChoice(value, { "auto", "bt1886", "srgb", "1.8", "2.0", "2.2", "2.4", "2.6", "2.8" });
			if (key == "target_primaries" || key == "sdr_target_primaries") return IsChoice(value, { "rec709", "p3_d65", "bt2020" });
			if (key == "report_bt2020_to_display") return IsBoolean(value);
			if (key == "assume_p3_mastering") return IsBoolean(value);
			expected = "a display-owned setting"; return false;
		}
		if (group == "output_display")
		{
            if (key == "monitor") return !ConfigFile::Trim(value).empty() && value.size() <= 1024 &&
                std::none_of(value.begin(), value.end(), [](unsigned char c) { return c < 32; });
			if (key == "mode_policy") return IsChoice(value, { "auto", "native", "advanced" });
			if (key == "fullscreen_presentation")
				return IsChoice(value, { "prefer_independent", "windows_managed" });
			if (key == "restore_previous_mode") return IsBoolean(value);
			if (key == "allowed_modes")
			{
				std::vector<DisplayOutputMode> modes;
				std::string detail;
				const bool valid = ParseDisplayOutputModeList(value, modes, detail);
				expected = valid ? "an ordered list of complete display modes" : detail;
				return valid;
			}
			expected = "monitor, mode_policy, allowed_modes, restore_previous_mode, or fullscreen_presentation";
			return false;
		}
		if (group == "output")
		{
			if (key == "output_path_profile") return IsChoice(value, { "legacy", "proposed", "custom" });
			if (key == "output_presentation") return IsChoice(value, { "auto", "composed", "direct" });
			if (key == "output_range") return IsChoice(value, { "auto", "full", "limited" });
			if (key == "output_transport_gamma") return IsChoice(value, { "auto", "2.2", "2.4" });
			if (key == "output_diagnostics" ||
				key == "diagnostic_disable_shader_cache" ||
				key == "diagnostic_disable_compute" ||
				key == "diagnostic_force_8bit_sdr_swapchain" ||
				key == "diagnostic_allow_limited_g22" ||
				key == "diagnostic_allow_full_g22" ||
				key == "diagnostic_vp_owned_dxgi_presenter")
				return IsBoolean(value);
			expected = "an output-owned setting"; return false;
		}
		if (group == "viewport" || group == "zoom")
		{
			const bool screenGroup = group == "viewport";
			if (screenGroup && key == "mode")
				return IsChoice(value, { "normal", "scope" });
			if (screenGroup && key == "screen_aspect")
				return IsAspectInRange(value, 1.0, 4.0);
			if (screenGroup && key == "vertical_alignment")
				return IsChoice(value, { "top", "center", "bottom" });
			if (screenGroup && key == "picture_alignment_mode")
				return IsChoice(value, { "manual", "auto" });
			if (screenGroup && key == "screen_edge_padding")
			{
				int parsed = 0; return ParseInteger(value, -100000, 100000, parsed);
			}
			if (screenGroup && key == "anamorphic_scale")
				return IsAspectInRange(value, 0.5, 2.0);
			if (screenGroup && key == "subtitle_in_picture_aspect_max")
				return ConfigFile::NormalizeName(value) == "none" || IsAspectInRange(value, 1.0, 4.0);
			if (key == "ar_oscillation_protection_seconds")
			{
				unsigned milliseconds = 0;
				expected = "seconds from 0 to 20";
				return ParseArOscillationProtection(value, milliseconds);
			}
			if (key == "automatic_crop" || key == "subtitle_fit" ||
				key == "hdr_peak_analysis_picture_only" ||
				key == "hdr_peak_analysis_motion_compensation" ||
				key == "crop_narrower_content_to_fill_screen" ||
				key == "crop_wider_content_to_fill_screen")
				return IsBoolean(value);
			if (key == "crop_narrower_content_aspect_limit" ||
				key == "crop_wider_content_aspect_limit")
				// This is deliberately forgiving: the limit is optional, so an
				// absent or malformed value means no limit.
				// ResolveViewport disables the limit when it cannot parse it.
				return true;
			if (group == "zoom" && key == "fixed_crop_aspect")
				return IsAspectInRange(value, 1.0, 4.0);
			if (key == "subtitle_hold_seconds")
				return IsNumberInRange(value, MIN_SUBTITLE_HOLD_SECONDS,
					MAX_SUBTITLE_HOLD_SECONDS);
			if (key == "hdr_peak_analysis_height_percent")
			{
				int parsed = 0; return ParseInteger(value,
					MIN_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT,
					MAX_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT, parsed);
			}
			if (key == "hdr_peak_analysis_position")
				return IsChoice(value, { "top", "center", "bottom" });
			if (key == "subtitle_engage_drift_ms" ||
				key == "subtitle_release_drift_ms")
			{
				int parsed = 0; return ParseInteger(value, 0, 30000, parsed);
			}
			if (key == "subtitle_padding_pixels")
			{
				int parsed = 0; return ParseInteger(value, 0, 500, parsed);
			}
			if (key == "subtitle_target_buffer_pixels")
			{
				int parsed = 0; return ParseInteger(value, 0,
					MAX_SUBTITLE_TARGET_BUFFER_PIXELS, parsed);
			}
			expected = screenGroup ? "a viewport-owned setting" :
				"a zoom-owned setting";
			return false;
		}
		if (group == "queue")
		{
			int parsed = 0;
			if (key == "queue_size") return ParseInteger(value, 1, INT_MAX, parsed);
			if (key == "optimize_startup_delay" || key == "correct_presentation_delay")
				return IsBoolean(value);
			if (key == "expected_delay_ms")
				return ParseInteger(value, 0, PresentationConfig::MaximumExpectedDelayMs, parsed);
			if (key == "presentation_queue_depth")
				return ParseInteger(value, 1, PresentationConfig::MaximumDepth, parsed);
			if (key == "lead_frames" || key == "target_frames" ||
				key == "startup_preroll_frames" || key == "steady_reserve_frames")
				return ParseInteger(value, 0, 16, parsed);
			if (key == "active_picture_lookahead_frames")
				return ParseInteger(value, 0, 8, parsed);
			if (key == "reset_after_render_restart_seconds")
				return ParseInteger(value, 1, INT_MAX, parsed);
			if (key == "reset_queue_too_large_percent")
				return ParseInteger(value, 1, 200, parsed);
			expected = "a queue-owned setting"; return false;
		}
		if (group == "lldv")
		{
			if (key == "dolby_vision_tunnel") return IsBoolean(value);
			if (key == "max_cll" || key == "max_fall" ||
				key == "mastering_min_luminance")
				return IsNumberInRange(value, 0.0,
					std::numeric_limits<double>::max());
			if (key == "mastering_max_luminance")
				return IsNumberInRange(value, 0.0,
					std::numeric_limits<double>::max(), false);
			expected = "an LLDV-owned setting"; return false;
		}
		expected = "a known setting"; return false;
	}

	inline bool ValidateBaseSetting(const std::string& key, const std::string& value)
	{
		std::string ignored;
		for (const char* group : { "input", "scaling", "motion", "display", "output", "viewport" })
			if (ValidateProfileSetting(group, key, value, ignored)) return true;
		if (key == "video_conversion")
			return IsChoice(value, { "none", "off", "v210_to_p010", "uyvy_to_p010" });
		if (key == "container_colorspace")
			return IsChoice(value, { "auto", "follow_input", "bt2020", "p3_d65", "p3_dci", "p3_d60", "rec709", "rec601_525", "rec601_625" });
		if (key == "hdr_colorspace")
			return IsChoice(value, { "follow_input", "follow_input_lldv", "follow_container", "bt2020", "p3", "rec709" });
		if (key == "hdr_luminance")
			return IsChoice(value, { "follow_input", "follow_input_lldv", "hdr_luminance_user", "user" });
		if (key == "profile_update_mode")
			return IsChoice(value, { "rebuild", "live", "never" });
        if(key=="subtitle_detection_optimization"){int mode=0;return ParseSubtitleDetectionOptimization(value,mode);}
		if (key == "subtitle_near_bar_px") { int parsed=0; return ParseInteger(value,0,200,parsed); }
        if (key == "subtitle_hold_ms") { int parsed=0; return ParseInteger(value,0,1000,parsed); }
        if (key == "subtitle_box_padding_mode") return IsChoice(value,{"glyph","fixed"});
        if (key == "subtitle_box_padding_sides_percent" || key == "subtitle_box_padding_top_percent" || key == "subtitle_box_padding_bottom_percent") { int parsed=0; return ParseInteger(value,0,200,parsed); }
		if (key == "subtitle_box_padding_sides" || key == "subtitle_box_padding_top" || key == "subtitle_box_padding_bottom" || key == "subtitle_move_inset") { int parsed=0; return ParseInteger(value,0,500,parsed); }
		if (key == "subtitle_text_color" || key == "subtitle_generated_gray_color" || key == "subtitle_generated_gray_border_color") {
			if (value.size() != 6) return false;
			return std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
		}
		if (key == "subtitle_generated_gray_opacity" || key == "subtitle_generated_gray_border_opacity")
			return IsNumberInRange(value, 0.0, 1.0);
		if (key == "subtitle_generated_gray_max_luminance")
			return IsNumberInRange(value, 0.01, 1.0);
		if (key == "subtitle_generated_gray_blur_px")
			return IsNumberInRange(value, 0.0, 30.0);
		if (key == "subtitle_generated_gray_border_width")
			return IsNumberInRange(value, 0.0, 8.0);
		if (key == "subtitle_cut_paste_background") return IsChoice(value,
			{ "rectangle", "transparent", "blend", "black", "dark_gray", "generated_gray" });
		if ((key == "subtitle_bbox_test" || key == "subtitle_cut_paste_test") || key == "live_profile_updates" ||
			key == "switch_refresh_rate" || key == "output_diagnostics" ||
			key == "diagnostic_disable_shader_cache" ||
			key == "diagnostic_disable_compute" ||
			key == "diagnostic_force_8bit_sdr_swapchain" ||
			key == "diagnostic_allow_limited_g22" ||
			key == "diagnostic_allow_full_g22" ||
			key == "diagnostic_vp_owned_dxgi_presenter") return IsBoolean(value);
		if (key == "deband") return IsChoice(value, { "auto", "on", "off" });
		return false;
	}

	inline bool ValidateCanonicalDisplaySetting(
		const std::string& key, const std::string& value)
	{
		if ((key == "subtitle_bbox_test" || key == "subtitle_cut_paste_test" ||
			key == "subtitle_box_padding_mode" || key == "subtitle_box_padding_sides_percent" || key == "subtitle_box_padding_top_percent" || key == "subtitle_box_padding_bottom_percent" ||
            key == "subtitle_detection_optimization" || key == "subtitle_near_bar_px" || key == "subtitle_hold_ms" || key == "subtitle_cut_paste_background" || key == "subtitle_box_padding_sides" || key == "subtitle_box_padding_top" || key == "subtitle_box_padding_bottom" || key == "subtitle_move_inset" ||
			key == "subtitle_text_color" || key == "subtitle_generated_gray_color" || key == "subtitle_generated_gray_opacity" ||
			key == "subtitle_generated_gray_max_luminance" || key == "subtitle_generated_gray_blur_px" ||
			key == "subtitle_generated_gray_border_color" || key == "subtitle_generated_gray_border_opacity" ||
			key == "subtitle_generated_gray_border_width")) return ValidateBaseSetting(key, value);
		if (key == "video_conversion" || key == "container_colorspace" ||
			key == "hdr_colorspace" || key == "hdr_luminance")
			return ValidateBaseSetting(key, value);
		std::string ignored;
		// Legacy [vpvr.display] and literal [vprenderer] files may still carry
		// output transport. Current files keep transport in [vprenderer.color.*].
		for (const char* group : { "input", "scaling", "motion", "display", "output" })
			if (ValidateProfileSetting(group, key, value, ignored)) return true;
		return key == "deband" &&
			IsChoice(value, { "auto", "on", "off" });
	}

	inline bool ValidateCanonicalRendererSections(
		const ConfigFile& config, std::string& error)
	{
		for (const std::string& section : config.GetSectionNames())
			if (section.rfind("vprenderer.input_processing.", 0) == 0)
			{
				error = "[vprenderer.input_processing] is renderer policy and cannot have named variants";
				return false;
			}
		const std::vector<ConfigSchema::KeyRule> policyRules = {
			ConfigSchema::Choice("video_conversion",
				{ "none", "off", "v210_to_p010", "uyvy_to_p010" }),
			ConfigSchema::Choice("container_colorspace",
				{ "auto", "follow_input", "bt2020", "p3_d65", "p3_dci", "p3_d60", "rec709", "rec601_525", "rec601_625" }),
			ConfigSchema::Choice("hdr_colorspace",
				{ "follow_input", "follow_input_lldv", "follow_container", "bt2020", "p3", "rec709" }),
			ConfigSchema::Choice("hdr_luminance",
				{ "follow_input", "follow_input_lldv", "hdr_luminance_user", "user" }),
			ConfigSchema::Choice("profile_update_mode",
				{ "rebuild", "live", "never" }),
			ConfigSchema::Boolean("live_profile_updates"),
			ConfigSchema::Choice("switch_refresh_rate",
				{ "true", "false", "never", "fullscreen_only", "full_screen_only", "always" }),
			ConfigSchema::Boolean("output_diagnostics"),
			ConfigSchema::Boolean("diagnostic_disable_shader_cache"),
			ConfigSchema::Boolean("diagnostic_disable_compute"),
			ConfigSchema::Boolean("diagnostic_force_8bit_sdr_swapchain"),
			ConfigSchema::Boolean("diagnostic_allow_limited_g22"),
			ConfigSchema::Boolean("diagnostic_allow_full_g22"),
			ConfigSchema::Boolean("diagnostic_vp_owned_dxgi_presenter")
		};
		if (!ConfigSchema::ValidateSection(config,
			RendererConfigView::GENERAL_SECTION, policyRules, error))
			return false;

		if (const auto* display = config.GetSectionValues(
			RendererConfigView::DISPLAY_SECTION))
			for (const auto& value : *display)
				if (!IsLegacySubtitleKey(value.first) && !ValidateCanonicalDisplaySetting(
					value.first, value.second))
				{
					error = "[" +
						std::string(RendererConfigView::DISPLAY_SECTION) +
						"] key '" + value.first +
						"' is not a valid built-in renderer base setting";
					return false;
				}
		if (const auto* renderer = config.GetSectionValues(
			RendererConfigView::VPRENDERER_SECTION))
			for (const auto& value : *renderer)
				if (!IsLegacySubtitleKey(value.first) && value.first != "when" && value.first != "shortcut" &&
					!((RendererConfigView::IsPolicyKey(value.first) &&
						ValidateBaseSetting(value.first, value.second)) ||
						ValidateCanonicalDisplaySetting(value.first, value.second)))
				{
					error = "[vprenderer] key '" + value.first +
						"' is not a valid built-in renderer base setting";
					return false;
				}
		return true;
	}

	// VP-0079 deliberately keeps the old resolver as the runtime engine, but
	// reads the concise owner/variant grammar into that engine's neutral model.
	inline bool IsTargetModel(const ConfigFile& config)
	{
		if (config.HasSection(RendererConfigView::VPRENDERER_SECTION))
			return true;
		for (const std::string& section : config.GetSectionNames())
			if (section.rfind("vprenderer.", 0) == 0 ||
				section == "queue" || section.rfind("queue.", 0) == 0 ||
				section == "output_display" || section.rfind("output_display.", 0) == 0 ||
				section == "lldv" || section.rfind("lldv.", 0) == 0 ||
				section == "directshow" || section.rfind("directshow.", 0) == 0 ||
				section.rfind("shader.", 0) == 0 ||
				section.rfind("actions.", 0) == 0 ||
				section == "renderer_alias")
				return true;
		return false;
	}

	inline bool ValidateTargetRendererSetting(const std::string& key,
		const std::string& value)
	{
        if (CalibrationProfileMigration::IsKey(key)) return false;
		// automatic_crop is viewport-owned. Reject it from renderer/display
		// variants so the same setting cannot acquire two owners.
		if (key == "automatic_crop" || key == "ar_oscillation_protection_seconds" || key == "subtitle_in_picture_aspect_max" ||
			key == "crop_narrower_content_to_fill_screen" ||
			key == "crop_narrower_content_aspect_limit" ||
			key == "crop_wider_content_to_fill_screen" ||
			key == "crop_wider_content_aspect_limit" ||
			key == "fixed_crop_aspect") return false;
		return ValidateBaseSetting(key, value);
	}

	// Color Config is deliberately narrower than a general Rendering profile:
	// it owns the calibrated output target and SDR source-transfer interpretation,
	// while quality, tone-map policy, and scaling stay in Rendering.
	inline bool ValidateColorConfigSetting(const std::string& key,
		const std::string& value)
	{
		static const std::set<std::string> colorKeys = {
			"target_primaries", "sdr_target_primaries", "output_gamma",
			"report_bt2020_to_display", "assume_p3_mastering", "sdr_adjust_gamma",
			"sdr_input_transfer", "calibration_lut_input_gamma", "calibration_lut_input_transfer",
            "calibration_lut_enabled", "calibration_lut_bt709", "calibration_lut_p3_d65",
            "calibration_lut_bt2020", "hdr_tone_map_target_gamma", "sdr_lut_input_gamma" };
		std::string expected;
		return (colorKeys.find(key) != colorKeys.end() &&
			ValidateBaseSetting(key, value)) ||
			ValidateProfileSetting("output", key, value, expected);
	}

	inline bool ParseTargetActionRun(const std::string& value,
		std::string& program, std::string& arguments)
	{
		const std::string run = ConfigFile::Trim(value);
		if (run.empty()) return false;
		const size_t separator = run.find_first_of(" \t");
		program = separator == std::string::npos ? run :
			run.substr(0, separator);
		arguments = separator == std::string::npos ? std::string() :
			ConfigFile::Trim(run.substr(separator + 1));
		const std::string normalized = ConfigFile::NormalizeName(program);
		return normalized.size() >= 4 &&
			(normalized.substr(normalized.size() - 4) == ".exe" ||
			 normalized.substr(normalized.size() - 4) == ".bat" ||
			 normalized.substr(normalized.size() - 4) == ".cmd");
	}

	inline bool ParseActionRenderer(const ConfigFile& config,
		const std::string& section, const std::string& value,
		Model::EventAction& action, std::string& error)
	{
		action.renderer = ConfigFile::NormalizeName(value);
		action.rendererSelectorIndex = 0;
		if (action.renderer == "vprenderer" || action.renderer == "*")
			return true;
		// A positive one-based renderer selector index is the canonical local
		// target used by the configuration editor. Aliases remain readable for
		// compatibility, but are not required for ordinary action configuration.
		if (ParseInteger(action.renderer, 1, INT_MAX,
			action.rendererSelectorIndex))
			return true;

		const auto* aliases = config.GetSectionValues("renderer_alias");
		if (!aliases)
		{
			error = "[" + section + "] renderer must be vprenderer, *, a positive renderer index, or a valid [renderer_alias] name";
			return false;
		}
		const auto alias = aliases->find(action.renderer);
		if (alias == aliases->end() ||
			!ParseInteger(alias->second, 1, INT_MAX,
			action.rendererSelectorIndex))
		{
			error = "[" + section + "] renderer must be vprenderer, *, a positive renderer index, or a valid [renderer_alias] name";
			return false;
		}
		return true;
	}

	inline bool IsActionSourceField(const std::string& field)
	{
		return field == "aspect" || field == "eotf" || field == "transfer" ||
			field == "colorspace" || field == "primaries" ||
			field == "format" || field == "resolution" ||
			field == "scan" ||
			field == "hdr_metadata" || field == "interlaced" ||
			field == "source_rate" || field == "cadence" ||
			field == "width" || field == "height";
	}

	inline bool IsActionProfileGroup(const std::string& group)
	{
		return DisplayRuleExpression::IsProfileGroup(group);
	}

	inline bool IsRendererChildNamespace(const std::string& name)
	{
		for (const char* child : { "input", "input_processing", "scaling", "motion", "color", "output", "viewport", "zoom", "subtitles" })
		{
			const std::string root(child);
			if (name == root ||
				(name.size() > root.size() &&
				 name.compare(0, root.size(), root) == 0 &&
				 name[root.size()] == '.'))
				return true;
		}
		return false;
	}

	inline bool IsRendererChildRoot(const std::string& name)
	{
		return name.find('.') == std::string::npos &&
			IsRendererChildNamespace(name);
	}

    // Alias resolution is performed per section, before profile inheritance.
    // A child alias overrides its inherited value; an explicit canonical key
    // wins when both spellings occur in the same section. ConfigDocument uses
    // the same mapping without rewriting the file merely by opening it.
    inline std::string SettingAlias(const std::string& sectionName,
        const std::string& canonicalKey)
    {
        const std::string section = ConfigFile::NormalizeName(sectionName);
        const bool rendering = section == "vprenderer" ||
            (section.rfind("vprenderer.", 0) == 0 &&
                section.substr(11).find('.') == std::string::npos &&
                !IsRendererChildNamespace(section.substr(11))) ||
            section == "vpvr.display" || section == "display" ||
            section == "libplacebo" || section.rfind("profiles.display.", 0) == 0;
        const bool color = section == "vprenderer.color" ||
            section.rfind("vprenderer.color.", 0) == 0;
        if (canonicalKey == "target_primaries" && (rendering || color))
            return "sdr_target_primaries";
        if (canonicalKey == "hdr_tone_map_target_gamma" && (rendering || color))
            return "calibration_lut_input_transfer";
        return {};
    }

    inline std::string NormalizeCalibrationChoice(const std::string& key, const std::string& value)
    {
        const auto normalized = ConfigFile::NormalizeName(value);
        if ((key == "sdr_input_transfer" || key == "output_gamma" ||
            key == "hdr_tone_map_target_gamma" || key == "sdr_lut_input_gamma" ||
            key == "calibration_lut_input_transfer" || key == "calibration_lut_input_gamma") &&
            normalized == "bt1886") return "2.4";
        if (key == "sdr_input_transfer" && normalized == "auto") return "2.4";
        if (key == "sdr_adjust_gamma" && (normalized == "auto" || normalized == "off"))
            return "passthrough";
        return value;
    }

    inline std::string CanonicalAliasValue(const std::string& canonicalKey,
        const std::string& value)
    {
        if (canonicalKey == "hdr_tone_map_target_gamma" &&
            ConfigFile::NormalizeName(value) == "display") return "2.2";
        return value;
    }

    inline void ApplySectionSetting(std::map<std::string, std::string>& settings,
        const std::string& section,
        const std::map<std::string, std::string>& sectionValues,
        const std::string& key, const std::string& value)
    {
        for (const char* canonical : { "target_primaries", "hdr_tone_map_target_gamma" })
        {
            if (SettingAlias(section, canonical) != key) continue;
            if (sectionValues.find(canonical) == sectionValues.end())
                settings[canonical] = CanonicalAliasValue(canonical, value);
            return;
        }
        if (section.find("subtitles") == std::string::npos && IsLegacySubtitleKey(key)) return;
        settings[key] = value;
    }

	inline bool IsStateSection(const std::string& section)
	{
		return section.rfind("state.", 0) == 0;
	}

	inline const Group* FindGroup(const Model& model, const std::string& name)
	{
		const auto group = std::find_if(model.groups.begin(), model.groups.end(),
			[&name](const Group& entry) { return entry.name == name; });
		return group == model.groups.end() ? nullptr : &*group;
	}

	inline bool HasProfile(const Group& group, const std::string& profile)
	{
		return std::find(group.profiles.begin(), group.profiles.end(), profile) !=
			group.profiles.end();
	}

	inline bool ReadStateGroups(const ConfigFile& config, Model& model,
		std::string& error)
	{
		const auto sections = config.GetSectionNames();
		for (const std::string& section : sections)
		{
			if (!IsStateSection(section) || section.find('.', 6) != std::string::npos)
				continue;
			// The active-profile RPC accepts identifiers of at most 64 bytes.
			if (section.size() > 64 || !IsIdentifier(section.substr(6)))
			{
				error = "[" + section + "] has an invalid state group identifier";
				return false;
			}
			Group group;
			group.name = section;
			group.stateOnly = true;
			group.persistSelection = model.persistSelection;
			config.TryGetString(section, "label", group.label);
			config.TryGetString(section, "default", group.defaultSelection);
			group.defaultSelection = ConfigFile::NormalizeName(group.defaultSelection);
			for (const auto& field : *config.GetSectionValues(section))
				if (field.first != "label" && field.first != "default")
				{
					error = "[" + section + "] unknown key '" + field.first + "'";
					return false;
				}

			const std::string prefix = section + ".";
			std::set<std::string> shortcuts;
			for (const auto& valueSection : sections)
			{
				if (valueSection.rfind(prefix, 0) != 0)
					continue;
				const std::string id = valueSection.substr(prefix.size());
				if (!IsIdentifier(id))
				{
					error = "[" + valueSection + "] has an invalid state value identifier";
					return false;
				}
				Profile profile;
				profile.group = section;
				profile.name = id;
				config.TryGetString(valueSection, "label", profile.label);
				std::string shortcut;
				config.TryGetString(valueSection, "shortcut", shortcut);
				for (const auto& field : *config.GetSectionValues(valueSection))
					if (field.first != "label" && field.first != "shortcut")
					{
						error = "[" + valueSection + "] unknown key '" + field.first + "'";
						return false;
					}
				if (!MergeShortcutIntoWhen(shortcut, "[" + valueSection + "]",
					profile.when, error))
					return false;
				if (!profile.when.empty())
				{
					if (!profile.whenExpression.Compile(profile.when, error, true))
						return false;
					std::string chord;
					CanonicalizeKeyChord(shortcut, chord);
					if (!shortcuts.insert(chord).second)
					{
						error = "[" + valueSection + "] shortcut also selects another value in [" +
							section + "]";
						return false;
					}
				}
				group.profiles.push_back(id);
				model.profiles.emplace(valueSection, std::move(profile));
			}
			if (!HasProfile(group, group.defaultSelection))
			{
				error = "[" + section + "] default must name a configured state value";
				return false;
			}
			model.groups.push_back(std::move(group));
		}
		for (const std::string& section : sections)
		{
			const size_t separator = section.find('.', 6);
			if (IsStateSection(section) && separator != std::string::npos &&
				!FindGroup(model, section.substr(0, separator)))
			{
				error = "[" + section + "] has no matching state group section";
				return false;
			}
		}
		if (const auto* persistence = config.GetSectionValues("profile_persistence"))
			for (const auto& entry : *persistence)
			{
				auto group = std::find_if(model.groups.begin(), model.groups.end(),
					[&entry](const Group& candidate) { return candidate.name == entry.first; });
				if (group == model.groups.end() &&
					!DisplayRuleExpression::IsProfileGroup(entry.first))
				{
					error = "[profile_persistence] unknown group '" + entry.first + "'";
					return false;
				}
				bool persist = true;
				if (!ParseBoolean(entry.second, persist))
				{
					error = "[profile_persistence] " + entry.first + " must be true or false";
					return false;
				}
				if (group != model.groups.end())
					group->persistSelection = persist;
			}
		return true;
	}

	inline bool ReadProfileActivations(const std::string& text, const Model& model,
		Model::EventAction& action, const std::string& section, std::string& error)
	{
		size_t start = 0;
		do
		{
			const size_t comma = text.find(',', start);
			const std::string entry = text.substr(start, comma == std::string::npos ?
				comma : comma - start);
			const size_t equals = entry.find('=');
			const std::string groupName = ConfigFile::NormalizeName(entry.substr(0, equals));
			const std::string profile = equals == std::string::npos ? std::string() :
				ConfigFile::NormalizeName(entry.substr(equals + 1));
			const Group* group = FindGroup(model, groupName);
			if (!group || !HasProfile(*group, profile))
			{
				error = "[" + section + "] activate_profiles has unknown group or profile '" +
					ConfigFile::Trim(entry) + "'";
				return false;
			}
			auto& selected = action.profileActivations[groupName];
			if ((!group->multiSelection && !selected.empty()) ||
				(group->multiSelection && !selected.empty() &&
					(profile == group->defaultSelection || selected.front() == group->defaultSelection)) ||
				std::find(selected.begin(), selected.end(), profile) != selected.end())
			{
				error = "[" + section + "] activate_profiles has conflicting or duplicate selections for " +
					groupName;
				return false;
			}
			selected.push_back(profile);
			if (comma == std::string::npos)
				break;
			start = comma + 1;
		} while (start <= text.size());
		return true;
	}

	inline bool IsSupportedActionEvent(const std::string& event,
		const Model* model = nullptr)
	{
		if (event == "refresh.applied" || event == "refresh.confirmed" ||
			event == "refresh.restored" || event == "state.committed" ||
			event == "profile.changed" || event == "renderer.ready" || event == "renderer.delay_ready")
			return true;
		const std::string changed = ".changed";
		const std::string source = "source.";
		if (event.size() > source.size() + changed.size() &&
			event.compare(0, source.size(), source) == 0 &&
			event.compare(event.size() - changed.size(), changed.size(), changed) == 0)
			return IsActionSourceField(event.substr(source.size(),
				event.size() - source.size() - changed.size()));
		const std::string profile = "profile.";
		if (event.size() > profile.size() + changed.size() &&
			event.compare(0, profile.size(), profile) == 0 &&
			event.compare(event.size() - changed.size(), changed.size(), changed) == 0)
			return IsActionProfileGroup(event.substr(profile.size(),
				event.size() - profile.size() - changed.size()));
		if (IsStateSection(event) && event.size() > 6 + changed.size() &&
			event.compare(event.size() - changed.size(), changed.size(), changed) == 0)
		{
			const std::string group = event.substr(0, event.size() - changed.size());
			return DisplayRuleExpression::IsStateVariable(group) &&
				(!model || FindGroup(*model, group));
		}
		return false;
	}

	inline bool IsRefreshActionEvent(const std::string& event)
	{
		return event == "refresh.applied" || event == "refresh.confirmed" ||
			event == "refresh.restored";
	}

	inline bool IsActionSnapshotVariable(const std::string& variable)
	{
		return DisplayRuleExpression::IsSnapshotActionVariable(variable);
	}

	inline bool IsActionVariableAvailableForEvents(
		const std::string& variable, const std::vector<std::string>& events,
		const Model* model = nullptr)
	{
		if (DisplayRuleExpression::IsStateVariable(variable))
		{
			const auto group = variable.rfind("previous.", 0) == 0 ?
				variable.substr(9) : variable;
			return !model || FindGroup(*model, group);
		}
		if (variable == "video_delay_ms")
			return !events.empty() && std::all_of(events.begin(), events.end(),
				[](const std::string& event) { return event == "renderer.delay_ready"; });
		if (events.empty())
			return IsActionSnapshotVariable(variable);
		for (const std::string& event : events)
		{
			const bool supported = IsRefreshActionEvent(event) ?
				(IsActionSnapshotVariable(variable) || variable == "actual_refresh" ||
					variable == "requested_refresh" || variable == "previous_refresh") :
				IsActionSnapshotVariable(variable);
			if (!supported)
				return false;
		}
		return true;
	}

	inline bool ValidateTargetActionExpression(
		const DisplayRuleExpression::Expression& expression,
		const std::vector<std::string>& events, const std::string& context,
		std::string& error, const Model* model = nullptr)
	{
		for (const std::string& variable : expression.Variables())
			if (!IsActionVariableAvailableForEvents(variable, events, model))
			{
				error = context + " cannot use variable '$" + variable +
					"' with every event named by on=";
				return false;
			}
		return true;
	}

	inline bool ValidateActionArgumentTemplates(const std::string& arguments,
		const std::vector<std::string>& events, const std::string& context,
		std::string& error, const Model* model = nullptr)
	{
		size_t cursor = 0;
		while ((cursor = arguments.find("${", cursor)) != std::string::npos)
		{
			const size_t close = arguments.find('}', cursor + 2);
			if (close == std::string::npos)
			{
				error = context + " has an unterminated ${variable} reference";
				return false;
			}
			const std::string variable = ConfigFile::NormalizeName(
				arguments.substr(cursor + 2, close - cursor - 2));
			if (variable.empty() ||
				!IsActionVariableAvailableForEvents(variable, events, model))
			{
				error = context + " cannot expand variable '${" + variable +
					"}' for every event named by on=";
				return false;
			}
			cursor = close + 1;
		}
		return true;
	}

	inline bool ReadActionTrigger(const ConfigFile& config, const Model& model,
		const std::string& section, Model::EventAction& action, std::string& error)
	{
		std::string bootstrap;
		if (config.TryGetString(section, "evaluate_at_startup", bootstrap) &&
			!ParseBoolean(bootstrap, action.evaluateAtStartup))
		{
			error = "[" + section + "] evaluate_at_startup must be true or false";
			return false;
		}
		std::string events;
		if (config.TryGetString(section, "on", events))
			action.events = SplitNames(events);
		if (action.events.empty() && !action.evaluateAtStartup)
		{
			error = "[" + section + "] requires on= or evaluate_at_startup=true";
			return false;
		}
		for (const auto& event : action.events)
			if (!IsSupportedActionEvent(event, &model))
			{
				error = "[" + section + "] unsupported event '" + event + "'";
				return false;
			}
		auto validationEvents = action.events;
		if (action.evaluateAtStartup)
			validationEvents.push_back("application.startup");
		return !config.TryGetString(section, "when", action.when) || action.when.empty() ||
			(action.whenExpression.Compile(action.when, error, true) &&
			 ValidateTargetActionExpression(action.whenExpression,
				 validationEvents, "[" + section + "] when=", error, &model));
	}

	inline bool IsRenderingSelectionVariable(const std::string& name)
	{
		return name == "screen_config" || name == "zoom_config" ||
			name == "viewport_profile" || name == "zoom_profile" ||
			(IsStateSection(name) && DisplayRuleExpression::IsStateVariable(name)) ||
			(name != "profile.display" && DisplayRuleExpression::IsProfileVariable(name, "profile."));
	}

	inline const std::set<std::string>& ProfileSourceVariables()
	{
		static const std::set<std::string> expressionVariables = {
			"eotf", "transfer", "colorspace", "primaries", "format",
			"hdr_metadata", "interlaced", "scan", "source_rate", "cadence",
			"width", "height", "resolution", "renderer", "actual_refresh",
			"key"
		};
		return expressionVariables;
	}

	inline bool CompileProfileRule(Profile& profile, const std::set<std::string>& sourceVariables,
		const std::string& section, std::string& error)
	{
		if (profile.when.empty())
			return true;
		if (!profile.whenExpression.Compile(profile.when, error, true))
			return false;
		for (const auto& name : profile.whenExpression.Variables())
			if (!sourceVariables.count(name) &&
				(profile.group != "display" || !IsRenderingSelectionVariable(name)))
			{
				error = "[" + section + "] when= cannot use variable '$" + name + "'";
				return false;
			}
		return true;
	}

	inline bool ReadRenderingRuleInputs(Model& model, std::string& error)
	{
		const Group* group = FindGroup(model, "display");
		if (!group)
			return true;
		bool contextual = false;
		std::set<std::string> inputs;
		for (const auto& id : group->profiles)
		{
			const auto& profile = model.profiles.at("display." + id);
			for (const auto& name : profile.whenExpression.Variables())
			{
				contextual |= IsRenderingSelectionVariable(name);
				if (IsStateSection(name) && !FindGroup(model, name))
				{
					error = "Rendering profile '" + id + "' uses unknown state '" + name + "'";
					return false;
				}
				if (name != "key")
					inputs.insert(name);
			}
		}
		if (contextual)
			model.displayRuleInputs = std::move(inputs);
		return true;
	}

	inline bool LookupRenderingSelectionVariable(const Model& model,
		const Selections& selections, const std::string& name, std::string& value)
	{
		const bool screenLabel = name == "screen_config" || name == "profile.viewport_name";
		const bool zoomLabel = name == "zoom_config" || name == "profile.zoom_name";
		const bool viewportId = name == "viewport_profile";
		const bool zoomId = name == "zoom_profile";
		const std::string group = screenLabel || viewportId ? "viewport" :
			zoomLabel || zoomId ? "zoom" : IsStateSection(name) ? name : name.substr(8);
		const auto selected = selections.find(group);
		if (selected == selections.end() || selected->second.empty())
		{
			if (!viewportId && !zoomId)
				return false;
			value = "default";
			return true;
		}
		if (screenLabel || zoomLabel)
		{
			value = selected->second.front();
			const auto profile = model.profiles.find(group + "." + value);
			if (profile != model.profiles.end() && !profile->second.label.empty())
				value = profile->second.label;
		}
		else
			value = FormatSelection(selected->second);
		return true;
	}


	inline bool ReadTarget(const ConfigFile& config, Model& model,
		std::string& error)
	{
		model = {};
		error.clear();
		if (!config.GetWarnings().empty())
		{
			error = "VP-0079 configuration is not strict: " +
				config.GetWarnings().front();
			return false;
		}

        if (!PresentationConfig::Validate(config, error)) return false;
        model.delayDefaults = PresentationConfig::DelayDefaults(config);

        // Valid legacy Output profiles have already migrated during Load.
        // Any remaining member is malformed and must not disappear silently.
        for (const auto& section : config.GetSectionNames())
            if (section == "vprenderer.output" || section.rfind("vprenderer.output.", 0) == 0)
            {
                error = "Malformed legacy Output profile [" + section + "]";
                return false;
            }

		RendererConfigView rendererConfig(config);
		if (!rendererConfig.Validate(error, model.warnings) ||
			!ValidateCanonicalRendererSections(config, error))
			return false;

		// Target-profile configurations use the same durable profile-selection
		// contract as the generic unified format.  They remain opt-out so an
		// installation that intentionally wants a fresh default at every start
		// can set [general] persist_profile_selection: false.
		bool persist = true;
		std::string persistText;
		if (config.TryGetString("general", "persist_profile_selection",
			persistText) &&
			!config.TryGetBool("general", "persist_profile_selection", persist))
		{
			error = "general persist_profile_selection must be true or false";
			return false;
		}
		model.persistSelection = persist;

		for (const char* legacy : { "command_line", "profile_groups", "profiles",
			"event_actions", "shaders", "display_rules", "refresh_rate_commands",
			"vpvr.display", "vpvr.general", "display", "libplacebo" })
			if (config.HasSection(legacy))
			{
				error = "VP-0079 configuration cannot include legacy [" +
					std::string(legacy) + "]";
				return false;
			}

		const auto& expressionVariables = ProfileSourceVariables();

		for (const auto& spec : ProfileGroups::Definitions())
		{
            if (!spec.targetModel) continue;
			const std::string section(spec.section);
            if (!ProfileSectionIdentity::Validate(config, section, error)) return false;
			const auto* rootValues = config.GetSectionValues(section);
			const std::string prefix = section + ".";
			std::vector<std::string> variants;
			for (const std::string& candidate : config.GetSectionNames())
			{
				if (candidate.rfind(prefix, 0) != 0)
					continue;
				const std::string name = candidate.substr(prefix.size());
				// Nested roots owned by the built-in renderer are independent
				// groups, rather than display variants.
				if (std::string(spec.name) == "display" &&
					IsRendererChildNamespace(name))
					continue;
				if (name.find('.') != std::string::npos || !IsIdentifier(name) ||
					((std::string(spec.name) == "viewport" ||
						std::string(spec.name) == "zoom") &&
						IsReservedViewportIdentifier(name)))
				{
					error = "[" + candidate + "] must be exactly one named variant";
					return false;
				}
				variants.push_back(name);
			}
			if (!rootValues && variants.empty())
				continue;
			const bool namedBaseline = !rootValues && !variants.empty();
			const std::string baselineName = namedBaseline ? variants.front() : "base";
			const auto* baselineValues = namedBaseline ?
				config.GetSectionValues(prefix + baselineName) : rootValues;

			Group group;
			group.name = spec.name;
			group.defaultSelection = baselineName;
			group.persistSelection = model.persistSelection;
			group.profiles.push_back(baselineName);
			Profile base;
			base.group = group.name;
			base.name = baselineName;
			std::string baseShortcut;
			std::string resetShortcut;
			std::string baseCycleShortcut;
			if (baselineValues)
				for (const auto& entry : *baselineValues)
				{
                    if (std::string(spec.name) != "subtitles" && IsLegacySubtitleKey(entry.first)) continue;
					if (entry.first == "label")
					{
						base.label = entry.second;
						continue;
					}
					// screen_aspect is the single source of truth for the physical
					// screen shape. `mode` was a legacy normal/scope label and has
					// never changed the runtime geometry, so retain compatibility
					// without letting it masquerade as an applied profile setting.
					if (std::string(spec.name) == "viewport" && entry.first == "mode")
					{
						std::string expected;
						if (!ValidateProfileSetting("viewport", entry.first,
							entry.second, expected))
						{
							error = "[" + (namedBaseline ? prefix + baselineName : section) +
								"] key 'mode' must be normal or scope";
							return false;
						}
						model.warnings.push_back(
							"[" + (namedBaseline ? prefix + baselineName : section) +
							"] key 'mode' is deprecated and ignored; use screen_aspect");
						continue;
					}
					if (entry.first == "when")
					{
						if (namedBaseline || group.name == "display")
							base.when = entry.second;
						else
							group.resetWhen = entry.second;
						continue;
					}
					if (entry.first == "shortcut")
					{
						if (namedBaseline) baseShortcut = entry.second;
						else resetShortcut = entry.second;
						continue;
					}
					if (entry.first == "cycle_shortcut")
					{
						baseCycleShortcut = entry.second;
						continue;
					}
					if (std::string(spec.name) == "queue")
					{
						std::string expected;
					if (!ValidateProfileSetting("queue", entry.first,
						entry.second, expected))
						{
							error = "[" + section + "] key '" + entry.first +
								"' is not a valid queue setting";
							return false;
						}
					}
					else if (std::string(spec.name) == "viewport")
					{
						std::string expected;
						if (!ValidateProfileSetting("viewport", entry.first,
							entry.second, expected))
						{
							error = "[" + (namedBaseline ? prefix + baselineName : section) +
								"] key '" + entry.first + "' value '" + entry.second +
								"' is not a valid viewport setting";
							return false;
						}
					}
					else if (std::string(spec.name) == "display")
					{
						if (!RendererConfigView::IsPolicyKey(entry.first) &&
							!ValidateTargetRendererSetting(entry.first, entry.second))
						{
							error = "[" + section + "] key '" + entry.first +
								"' is not a valid built-in renderer setting";
							return false;
						}
					}
					else if (std::string(spec.name) == "color")
					{
						if (!ValidateColorConfigSetting(entry.first, entry.second))
						{
							error = "[" + section + "] key '" + entry.first +
								"' is not a valid Color Config setting";
							return false;
						}
					}
					else
					{
						std::string expected;
						if (!ValidateProfileSetting(spec.name, entry.first,
							entry.second, expected))
						{
							error = "[" + section + "] key '" + entry.first +
								"' is not a valid " + spec.name + " setting";
							return false;
						}
					}
					if (spec.inheritRoot || namedBaseline)
						ApplySectionSetting(base.settings,
                            namedBaseline ? prefix + baselineName : section,
                            *baselineValues, entry.first, entry.second);
				}
			if (!namedBaseline && group.name == "display" && !base.when.empty())
			{
				// The literal root historically used key-only when= as a
				// reset. Keep it paired with the existing reset shortcut.
				if (!base.whenExpression.Compile(base.when, error, true))
					return false;
				if (base.whenExpression.Variables() == std::set<std::string>{ "key" })
				{
					group.resetWhen = std::move(base.when);
					base.when.clear();
					base.whenExpression = {};
				}
			}
			if (!MergeShortcutIntoWhen(resetShortcut, "[" + section + "]", group.resetWhen, error) ||
				!MergeShortcutIntoWhen(baseShortcut, "[" + prefix + baselineName + "]", base.when, error))
				return false;
			if (!baseCycleShortcut.empty() &&
				!CanonicalizeKeyChord(baseCycleShortcut, base.cycleShortcut))
			{
				error = "[" + (namedBaseline ? prefix + baselineName : section) +
					"] cycle_shortcut is not a valid shortcut";
				return false;
			}
			if (!group.resetWhen.empty() &&
				(!group.resetExpression.Compile(group.resetWhen, error, true) ||
				 !ValidateExpressionVariables(group.resetExpression, { "key" },
					"[" + section + "] when=", error)))
				return false;
			if (!CompileProfileRule(base, expressionVariables,
				namedBaseline ? prefix + baselineName : section, error))
				return false;
            const auto validateOutputDisplayProfile = [&](const Profile& candidate, const std::string& owner) {
				if (group.name != "output_display") return true;
				const auto policy = candidate.settings.find("mode_policy");
				const bool advanced = policy != candidate.settings.end() &&
					ConfigFile::NormalizeName(policy->second) == "advanced";
				const auto modesValue = candidate.settings.find("allowed_modes");
				std::vector<DisplayOutputMode> modes;
				std::string detail;
				if (modesValue != candidate.settings.end() &&
					!ParseDisplayOutputModeList(modesValue->second, modes, detail))
				{
					error = "[" + owner + "] allowed_modes is invalid: " + detail;
					return false;
				}
				if (advanced && modes.empty())
				{
					error = "[" + owner + "] Advanced mode requires at least one allowed mode";
					return false;
				}
				return true;
			};
			const auto validateToneProfile = [&](const Profile& candidate, const std::string& owner) {
                if (group.name != "display" && group.name != "input") return true;
                std::string key, detail;
                const bool valid = ToneMappingTuning::Validate([&](const char* name) {
                    const auto found = candidate.settings.find(name);
                    if (found != candidate.settings.end()) return found->second;
                    std::string raw;
                    rendererConfig.TryGetDisplayString(name, raw);
                    return raw;
                }, detail, key);
                if (!valid) error = "[" + owner + "] " + detail;
                return valid;
            };
            if (!validateToneProfile(base, namedBaseline ? prefix + baselineName : section) ||
				!validateOutputDisplayProfile(base, namedBaseline ? prefix + baselineName : section)) return false;
			model.profiles.emplace(group.name + "." + baselineName, base);

			for (const std::string& variant : variants)
			{
				if (namedBaseline && variant == baselineName)
					continue;
				const std::string variantSection = prefix + variant;
				const auto* values = config.GetSectionValues(variantSection);
				Profile profile = base;
                if(group.name=="motion") {
                    for(const auto* key:MotionConfig::AdvancedKeys)profile.settings.erase(key);
                    for(const auto* key:MotionConfig::ProcessingKeys)profile.settings.erase(key);
                }
				// Opting out on the first profile must not opt out other queues or displays.
				if (group.name == "queue") {
					profile.settings.erase("optimize_startup_delay");
					profile.settings.erase("correct_presentation_delay");
					// The first profile can target an entirely different refresh rate.
					profile.settings.erase("expected_delay_ms");
				} else if (group.name == "output_display") {
					profile.settings.erase("fullscreen_presentation");
				}
				profile.name = variant;
				profile.label.clear(); // A label belongs only to its own section.
				profile.when.clear();
				profile.whenExpression = {};
				profile.priority = 0;
				std::string profileShortcut;
				std::string profileCycleShortcut;
				for (const auto& entry : *values)
				{
                    if (std::string(spec.name) != "subtitles" && IsLegacySubtitleKey(entry.first)) continue;
					if (entry.first == "label")
					{
						profile.label = entry.second;
						continue;
					}
					if (std::string(spec.name) == "viewport" && entry.first == "mode")
					{
						std::string expected;
						if (!ValidateProfileSetting("viewport", entry.first,
							entry.second, expected))
						{
							error = "[" + variantSection +
								"] key 'mode' must be normal or scope";
							return false;
						}
						model.warnings.push_back("[" + variantSection +
							"] key 'mode' is deprecated and ignored; use screen_aspect");
						continue;
					}
					if (entry.first == "when") { profile.when = entry.second; continue; }
					if (entry.first == "shortcut") { profileShortcut = entry.second; continue; }
					if (entry.first == "cycle_shortcut") { profileCycleShortcut = entry.second; continue; }
					if (entry.first == "priority")
					{
						if (!ParseInteger(entry.second, -100000, 100000, profile.priority))
						{
							error = "[" + variantSection + "] priority must be an integer";
							return false;
						}
						model.warnings.push_back("[" + variantSection +
							"] priority is deprecated and ignored; file order is priority");
						continue;
					}
					std::string expected;
					const bool valid = std::string(spec.name) == "display" ?
						((RendererConfigView::IsPolicyKey(entry.first) &&
							ValidateBaseSetting(entry.first, entry.second)) ||
							ValidateTargetRendererSetting(entry.first, entry.second)) :
						(std::string(spec.name) == "color" ?
							ValidateColorConfigSetting(entry.first, entry.second) :
							ValidateProfileSetting(spec.name, entry.first,
								entry.second, expected));
					if (!valid)
					{
						error = "[" + variantSection + "] key '" + entry.first +
							"' value '" + entry.second + "' is not valid for " + spec.name;
						return false;
					}
					ApplySectionSetting(profile.settings, variantSection,
                        *values, entry.first, entry.second);
				}
				if (!MergeShortcutIntoWhen(profileShortcut, "[" + variantSection + "]", profile.when, error))
					return false;
				if (!profileCycleShortcut.empty() &&
					!CanonicalizeKeyChord(profileCycleShortcut, profile.cycleShortcut))
				{
					error = "[" + variantSection + "] cycle_shortcut is not a valid shortcut";
					return false;
				}
				if (!CompileProfileRule(profile, expressionVariables, variantSection, error))
					return false;
                if (!validateToneProfile(profile, variantSection) ||
				!validateOutputDisplayProfile(profile, variantSection)) return false;
				group.profiles.push_back(variant);
				model.profiles.emplace(group.name + "." + variant,
					std::move(profile));
			}
			model.groups.push_back(std::move(group));
		}

		// Shader profiles share the rule/shortcut runtime with the renderer
		// profile families, but shader files are never inherited.  A root
		// section, when present, is one ordinary selectable profile (and may
		// intentionally contain no files, which is unconfigured/off at runtime).
        for (const auto& spec : ProfileGroups::Definitions())
        {
            if (!spec.shader) continue;
			const std::string rootSection(spec.section);
            if (!ProfileSectionIdentity::Validate(config, rootSection, error)) return false;
			const std::string prefix = rootSection + ".";
			const auto* rootValues = config.GetSectionValues(rootSection);
			std::vector<std::string> variants;
			for (const std::string& section : config.GetSectionNames())
			{
				if (section.rfind(prefix, 0) != 0)
					continue;
				const std::string name = section.substr(prefix.size());
				if (name.find('.') != std::string::npos || !IsIdentifier(name))
				{
					error = "[" + section + "] must be exactly one named shader profile";
					return false;
				}
				// Only profiles for this shader family participate in the shared
				// selector.  Other direct shader sections are legacy/manual effects
				// and must remain untouched rather than being mistaken for inherited
				// shader settings (for example, a custom effect beside NLS profiles).
				std::string shaderType;
				if (!config.TryGetString(section, "shader_type", shaderType) ||
					ConfigFile::NormalizeName(shaderType) != spec.expectedShaderType)
					continue;
				variants.push_back(name);
			}
			if (!rootValues && variants.empty())
				continue;

			Group group;
			group.name = spec.name;
			group.multiSelection = spec.multiSelection;
			group.defaultSelection = rootValues ? "base" : variants.front();
			// Shader profiles follow the same durable manual-selection contract as
			// every other profile family. A group may still opt out globally through
			// [general] persist_profile_selection: false.
			group.persistSelection = model.persistSelection;
			if (rootValues) group.profiles.push_back("base");
			auto readShaderProfile = [&](const std::string& name,
				const std::string& section, const std::map<std::string, std::string>& values,
				Profile& profile) -> bool
			{
				profile.group = group.name;
				profile.name = name;
				std::string shortcut;
				for (const auto& entry : values)
				{
					if (entry.first == "label") { profile.label = entry.second; continue; }
					if (entry.first == "when") { profile.when = entry.second; continue; }
					if (entry.first == "shortcut") { shortcut = entry.second; continue; }
					if (entry.first == "cycle_shortcut")
					{
						if (spec.multiSelection)
						{
							error = "[" + section + "] cycle_shortcut is not supported for standard shaders";
							return false;
						}
						if (!CanonicalizeKeyChord(entry.second, profile.cycleShortcut))
						{
							error = "[" + section + "] cycle_shortcut is not a valid shortcut";
							return false;
						}
						continue;
					}
					if (entry.first == "priority")
					{
						model.warnings.push_back("[" + section +
							"] priority is deprecated and ignored; file order is priority");
						continue;
					}
					if (entry.first == "type")
					{
						if (section == rootSection && spec.multiSelection &&
							ConfigFile::NormalizeName(entry.second) == "multi")
							continue;
						error = "[" + section + "] does not support type=" + entry.second;
						return false;
					}
					if (entry.first == "shader_type" &&
						ConfigFile::NormalizeName(entry.second) != spec.expectedShaderType)
					{
						error = "[" + section + "] shader_type must be " +
							spec.expectedShaderType;
						return false;
					}
					profile.settings.emplace(entry.first, entry.second);
				}
				if (!MergeShortcutIntoWhen(shortcut, "[" + section + "]", profile.when, error))
					return false;
				if (!profile.when.empty() &&
					(!profile.whenExpression.Compile(profile.when, error, true) ||
					 !ValidateExpressionVariables(profile.whenExpression,
						expressionVariables, "[" + section + "] when=", error)))
					return false;
				return true;
			};
			if (rootValues)
			{
				Profile base;
				if (!readShaderProfile("base", rootSection, *rootValues, base))
					return false;
				model.profiles.emplace(group.name + ".base", std::move(base));
			}
			for (const std::string& variant : variants)
			{
				const std::string section = prefix + variant;
				Profile profile;
				if (!readShaderProfile(variant, section,
					*config.GetSectionValues(section), profile))
					return false;
				group.profiles.push_back(variant);
				model.profiles.emplace(group.name + "." + variant, std::move(profile));
			}
			model.groups.push_back(std::move(group));
		}

		if (!ReadStateGroups(config, model, error) ||
			!ReadRenderingRuleInputs(model, error))
			return false;

		std::string configuredActionDelay;
		if (config.TryGetString("general", "event_action_delay_seconds",
			configuredActionDelay))
			ParseInteger(configuredActionDelay, 0, 30,
				model.eventActionDelaySeconds);

		for (const std::string& section : config.GetSectionNames())
		{
			if (section.rfind("actions.", 0) != 0)
				continue;
			const std::string name = section.substr(8);
			if (!IsIdentifier(name))
			{
				error = "[" + section + "] has an invalid action name";
				return false;
			}
			const auto* values = config.GetSectionValues(section);
			Model::EventAction action;
			action.name = name;
			action.delaySeconds = model.eventActionDelaySeconds;
			bool enabled = true;
			std::string enabledText;
			if (config.TryGetString(section, "enabled", enabledText) &&
				!ParseBoolean(enabledText, enabled))
			{
				error = "[" + section + "] enabled must be true or false";
				return false;
			}
			for (const auto& entry : *values)
				if (entry.first != "enabled" && entry.first != "on" &&
					entry.first != "when" && entry.first != "run" &&
					entry.first != "renderer" &&
					entry.first != "coalesce_role" &&
					entry.first != "delay_seconds" && entry.first != "activate_profiles" &&
					entry.first != "evaluate_at_startup")
				{
					error = "[" + section + "] unknown key '" + entry.first + "'";
					return false;
				}
			// Disabled actions are intentional drafts. Preserve their text in
			// ConfigFile, but do not require or compile executable settings and
			// do not publish them to either runtime dispatcher.
			if (!enabled)
				continue;
			if (!ReadActionTrigger(config, model, section, action, error))
				return false;
			std::string run;
			std::string activate;
			const bool hasRun = config.TryGetString(section, "run", run);
			const bool hasActivation = config.TryGetString(section, "activate_profiles", activate);
			if (hasRun == hasActivation)
			{
				error = "[" + section + "] requires exactly one of run= or activate_profiles=";
				return false;
			}
			if (hasActivation)
			{
				action.delaySeconds = 0;
				action.renderer = "*";
				if (!ReadProfileActivations(activate, model, action, section, error))
					return false;
			}
			else
			{
				if (!ParseTargetActionRun(run, action.program, action.arguments))
				{
					error = "[" + section + "] run= must begin with an .exe, .bat, or .cmd path";
					return false;
				}
				auto validationEvents = action.events;
				if (action.evaluateAtStartup)
					validationEvents.push_back("application.startup");
				if (!ValidateActionArgumentTemplates(action.arguments, validationEvents,
					"[" + section + "] run=", error, &model))
					return false;
			}
			std::string renderer;
			if (config.TryGetString(section, "renderer", renderer) &&
				!ParseActionRenderer(config, section, renderer, action, error))
				return false;
			std::string coalesceRole;
			if (config.TryGetString(section, "coalesce_role", coalesceRole))
			{
				action.coalesceRole = ConfigFile::NormalizeName(coalesceRole);
				if (action.coalesceRole.empty())
				{
					error = "[" + section + "] coalesce_role must not be empty";
					return false;
				}
			}
			std::string delay;
			if (config.TryGetString(section, "delay_seconds", delay) &&
				!ParseInteger(delay, 0, 30, action.delaySeconds))
			{
				error = "[" + section + "] delay_seconds must be a whole number from 0 to 30";
				return false;
			}
			model.actions.push_back(std::move(action));
		}

		for (const std::string& section : config.GetSectionNames())
			if (!MainConfigSchema::OwnsSection(section) &&
				!RendererConfigView::OwnsSection(section) &&
				section != "output_display" && section.rfind("output_display.", 0) != 0 &&
                !ColorOutputProfileMigration::IsArchive(section) &&
                !CalibrationProfileMigration::IsArchive(section) &&
				section.rfind("actions.", 0) != 0 &&
				section.rfind("shader.", 0) != 0 &&
				section != "profile_persistence" && !IsStateSection(section))
			{
				error = "VP-0079 configuration has unknown section [" + section + "]";
				return false;
			}
		return true;
	}

	inline bool Read(const ConfigFile& config, Model& model, std::string& error)
	{
		if (IsTargetModel(config))
			return ReadTarget(config, model, error);
		model = {};
		error.clear();
        if (!PresentationConfig::Validate(config, error)) return false;
        model.delayDefaults = PresentationConfig::DelayDefaults(config);

        // Valid legacy Output profiles have already migrated during Load.
        // Any remaining member is malformed and must not disappear silently.
        for (const auto& section : config.GetSectionNames())
            if (section == "vprenderer.output" || section.rfind("vprenderer.output.", 0) == 0)
            {
                error = "Malformed legacy Output profile [" + section + "]";
                return false;
            }

		RendererConfigView rendererConfig(config);
		if (!rendererConfig.Validate(error, model.warnings) ||
			!ValidateCanonicalRendererSections(config, error))
			return false;
		if (!IsUnified(config))
		{
			if (config.HasSection("display_rules"))
				model.warnings.push_back(
					"[display_rules] is legacy-only; migrate to "
					"[profile_groups.display] and [profiles.display.*]");
			const auto sections = config.GetSectionNames();
			if (std::none_of(sections.begin(), sections.end(), [](const std::string& section)
				{ return section == "profile_persistence" || IsStateSection(section); }))
				return true;
			if (!config.GetWarnings().empty())
			{
				error = "state configuration is not strict: " + config.GetWarnings().front();
				return false;
			}
			std::string persist;
			if (config.TryGetString("general", "persist_profile_selection", persist) &&
				!ParseBoolean(persist, model.persistSelection))
			{
				error = "general persist_profile_selection must be true or false";
				return false;
			}
			return ReadStateGroups(config, model, error);
		}

		if (!config.GetWarnings().empty())
		{
			error = "unified renderer configuration is not strict: " + config.GetWarnings().front();
			return false;
		}

		for (const char* legacySection : { "display_rules", "refresh_rate_commands" })
			if (config.HasSection(legacySection))
			{
				error = "unified renderer configuration cannot include legacy [" +
					std::string(legacySection) + "]";
				return false;
			}
		if (const auto* shortcuts = config.GetSectionValues("shortcuts"))
			for (const auto& shortcut : *shortcuts)
				if (shortcut.first == "screen_profile_normal" ||
					shortcut.first == "screen_profile_scope" ||
					shortcut.first == "display_rules_auto")
				{
					error = "unified renderer configuration cannot include "
						"legacy [shortcuts] key '" + shortcut.first + "'";
					return false;
				}

		std::string value;
		const std::vector<ConfigSchema::KeyRule> generalRules = {
			ConfigSchema::Boolean("persist_profile_selection"),
			ConfigSchema::Boolean("present_every_vsync"),
			ConfigSchema::Boolean("optimize_startup_delay"),
            ConfigSchema::Integer("presentation_queue_depth", 1, PresentationConfig::MaximumDepth),
            ConfigSchema::Integer("vp_render_mmcss", 0, 2),
            PresentationConfig::SchedulingSwitch("vp_capture_mmcss"),
            PresentationConfig::SchedulingSwitch("vp_conversion_above_normal"),
            ConfigSchema::Integer("vp_gpu_priority", 0, 2),
			ConfigSchema::Choice("profile_update_mode",
				{ "rebuild", "live", "never" }),
			ConfigSchema::Boolean("live_profile_updates"),
			ConfigSchema::Choice("switch_refresh_rate",
				{ "true", "false", "never", "fullscreen_only", "full_screen_only", "always" }),
			ConfigSchema::Integer("event_action_delay_seconds", 0, 30),
			ConfigSchema::Boolean("output_diagnostics"),
			ConfigSchema::Boolean("diagnostic_disable_shader_cache"),
			ConfigSchema::Boolean("diagnostic_disable_compute"),
			ConfigSchema::Boolean("diagnostic_force_8bit_sdr_swapchain"),
			ConfigSchema::Boolean("diagnostic_allow_limited_g22"),
			ConfigSchema::Boolean("diagnostic_allow_full_g22"),
			ConfigSchema::Boolean("diagnostic_vp_owned_dxgi_presenter")
		};
		if (!ConfigSchema::ValidateSection(config, "general", generalRules, error))
			return false;
		bool persist = true;
		config.TryGetBool("general", "persist_profile_selection", persist);
		model.persistSelection = persist;
		if (config.TryGetString("general", "event_action_delay_seconds", value))
			ParseInteger(value, 0, 30, model.eventActionDelaySeconds);
		for (const char* displaySection :
			{ RendererConfigView::LEGACY_DISPLAY_SECTION,
			  RendererConfigView::HISTORICAL_DISPLAY_SECTION })
		{
			const auto* display = config.GetSectionValues(displaySection);
			if (!display)
				continue;
			const std::set<std::string> baseKeys = {
				"sdr_target_nits", "sdr_black_nits", "profile_update_mode",
				"live_profile_updates", "subtitle_bbox_test", "subtitle_cut_paste_test",
				"subtitle_cut_paste_background",
				"subtitle_text_color", "subtitle_generated_gray_color", "subtitle_generated_gray_opacity",
				"subtitle_generated_gray_max_luminance", "subtitle_generated_gray_blur_px",
				"subtitle_generated_gray_border_color", "subtitle_generated_gray_border_opacity",
				"subtitle_generated_gray_border_width",
                "subtitle_box_padding_mode", "subtitle_box_padding_sides_percent", "subtitle_box_padding_top_percent", "subtitle_box_padding_bottom_percent",
                "subtitle_detection_optimization", "subtitle_near_bar_px", "subtitle_hold_ms", "subtitle_box_padding_sides", "subtitle_box_padding_top", "subtitle_box_padding_bottom", "subtitle_move_inset",
				"switch_refresh_rate",
				"quality", "tone_mapping", "gamut_mapping", "peak_detection",
				"dynamic_target", "custom_tone_mapping", "contrast_recovery", "upscaler", "downscaler", "deband",
				"deband_strength", "sigmoid", "dithering", "display_bit_depth", "output_presentation",
				"output_range", "output_gamma", "output_path_profile",
				"target_primaries", "sdr_target_primaries", "report_bt2020_to_display",
				"sdr_input_transfer", "sdr_adjust_gamma", "output_diagnostics",
				"diagnostic_disable_shader_cache", "diagnostic_disable_compute",
				"diagnostic_force_8bit_sdr_swapchain",
				"diagnostic_allow_limited_g22",
				"diagnostic_allow_full_g22",
				"diagnostic_vp_owned_dxgi_presenter", "screen_aspect",
				"vertical_alignment", "screen_edge_padding", "picture_alignment_mode",
				"automatic_crop", "ar_oscillation_protection_seconds", "crop_narrower_content_to_fill_screen",
				"crop_narrower_content_aspect_limit",
				"crop_wider_content_to_fill_screen",
				"crop_wider_content_aspect_limit", "fixed_crop_aspect", "subtitle_fit",
				"hdr_peak_analysis_picture_only",
				"hdr_peak_analysis_motion_compensation",
				"hdr_peak_analysis_height_percent",
				"hdr_peak_analysis_position",
				"subtitle_hold_seconds", "subtitle_engage_drift_ms",
				"subtitle_release_drift_ms",
				"subtitle_padding_pixels", "subtitle_target_buffer_pixels"
			};
			std::vector<ConfigSchema::KeyRule> displayRules;
			for (const auto& spec : ToneMappingTuning::Specs())
                displayRules.push_back({spec.key, [spec](const std::string& text) { ToneMappingTuning::Override value; return ToneMappingTuning::Parse(ToneMappingTuning::Find(spec.key), text, value); }, "Auto or a valid tone-mapping number"});
			for (const std::string& key : baseKeys)
				displayRules.push_back({
					key,
					[key](const std::string& value)
						{ return ValidateBaseSetting(key, value); },
					"a valid renderer value"
				});
			if (!ConfigSchema::ValidateSection(
				config, displaySection, displayRules, error))
				return false;
		}

		const std::vector<std::string> expectedGroups = {
			"input", "scaling", "motion", "display", "color", "output", "viewport",
			"zoom", "subtitles", "queue", "lldv" };
		for (const std::string& groupName : expectedGroups)
		{
			const std::string section = "profile_groups." + groupName;
			const std::string profilePrefix = "profiles." + groupName + ".";
			if (!config.HasSection(section))
			{
				for (const std::string& configured :
					config.GetSectionNames())
					if (configured.rfind(profilePrefix, 0) == 0)
					{
						error = "[" + configured +
							"] is orphaned because [" + section +
							"] is not declared";
						return false;
					}
				continue; // An undeclared group contributes no overrides.
			}
			std::string profileList;
			if (!config.TryGetString(section, "profiles", profileList))
			{
				error = "unified configuration requires " + section + " profiles=";
				return false;
			}

			Group group;
			group.name = groupName;
			group.profiles = SplitNames(profileList);
			if (group.profiles.empty())
			{
				error = section + " profiles= must not be empty";
				return false;
			}
			std::set<std::string> seen;
			for (const std::string& profileName : group.profiles)
			{
				if (!IsIdentifier(profileName) || profileName == "auto" || profileName == "none" ||
					profileName == "default")
				{
					error = section + " contains invalid or reserved profile identifier '" + profileName + "'";
					return false;
				}
				if (!seen.insert(profileName).second)
				{
					error = section + " profiles= contains duplicate '" + profileName + "'";
					return false;
				}
			}

			if (!config.TryGetString(section, "default", group.defaultSelection))
			{
				error = section + " requires default=";
				return false;
			}
			group.defaultSelection = ConfigFile::NormalizeName(group.defaultSelection);
			if (group.defaultSelection != "auto" && seen.find(group.defaultSelection) == seen.end())
			{
				error = section + " default= must be auto or a listed profile";
				return false;
			}
			config.TryGetString(section, "when", group.resetWhen);
			if (!group.resetWhen.empty())
			{
				if (!group.resetExpression.Compile(group.resetWhen, error, true) ||
					!ValidateExpressionVariables(group.resetExpression, { "key" },
						"[" + section + "] when=", error))
					return false;
			}
			group.persistSelection = model.persistSelection;
			if (config.TryGetString(section, "persist_profile_selection", value) &&
				!config.TryGetBool(section, "persist_profile_selection", group.persistSelection))
			{
				error = section + " persist_profile_selection must be true or false";
				return false;
			}
			if (const auto* groupValues = config.GetSectionValues(section))
				for (const auto& value : *groupValues)
					if (value.first != "profiles" && value.first != "default" &&
						value.first != "when" && value.first != "persist_profile_selection")
					{
						error = "[" + section + "] unknown key '" + value.first + "'";
						return false;
					}

			for (const std::string& profileName : group.profiles)
			{
				const std::string profileSection = "profiles." + groupName + "." + profileName;
				const auto* values = config.GetSectionValues(profileSection);
				if (values == nullptr)
				{
					error = section + " lists '" + profileName + "' but [" + profileSection + "] is missing";
					return false;
				}
				Profile profile;
				profile.group = groupName;
				profile.name = profileName;
				for (const auto& value : *values)
				{
					if (value.first == "when") profile.when = value.second;
					else if (value.first == "priority")
					{
						if (!ParseInteger(value.second, -100000, 100000, profile.priority))
						{
							error = "[" + profileSection + "] priority must be an integer from -100000 to 100000";
							return false;
						}
						model.warnings.push_back("[" + profileSection +
							"] priority is deprecated and ignored; declared profile order is priority");
					}
					else
					{
						std::string settingKey = value.first;
						std::string expected;
						if (!ValidateProfileSetting(groupName, settingKey, value.second, expected))
						{
							error = "[" + profileSection + "] key '" + settingKey +
								"' has invalid value '" + value.second + "'; expected " + expected;
							return false;
						}
						ApplySectionSetting(profile.settings, profileSection,
                            *values, settingKey, value.second);
					}
				}
				if (!CompileProfileRule(profile, ProfileSourceVariables(), profileSection, error))
					return false;
				model.profiles.emplace(groupName + "." + profileName, std::move(profile));
			}
			std::map<std::string, std::string> chordOwners;
			auto registerChords = [&](const DisplayRuleExpression::Expression& expression,
				const std::string& owner) -> bool
			{
				for (const std::string& chord : expression.KeyChords())
				{
					if (!IsRegistrableKeyChord(chord))
					{
						error = owner + " uses unregistrable key chord '" + chord + "'";
						return false;
					}
					std::string canonical;
					if (!CanonicalizeKeyChord(chord, canonical))
					{
						error = owner + " uses unregistrable key chord '" + chord + "'";
						return false;
					}
					const auto existing = chordOwners.find(canonical);
					if (existing != chordOwners.end() && existing->second != owner)
					{
						error = "key chord '" + chord + "' selects both " +
							existing->second + " and " + owner + " in group '" +
							groupName + "'";
						return false;
					}
					chordOwners[canonical] = owner;
				}
				return true;
			};
			if (!group.resetWhen.empty() &&
				!registerChords(group.resetExpression, "[" + section + "] when="))
				return false;
			for (const std::string& profileName : group.profiles)
			{
				const Profile& profile = model.profiles.at(groupName + "." + profileName);
				if (!profile.when.empty() &&
					!registerChords(profile.whenExpression,
						"[profiles." + groupName + "." + profileName + "]"))
					return false;
			}
			model.groups.push_back(std::move(group));
		}

		if (!ReadStateGroups(config, model, error) ||
			!ReadRenderingRuleInputs(model, error))
			return false;

		std::set<std::string> expectedSections = { "display", "general", "event_actions", "profile_persistence" };
		for (const Group& group : model.groups)
		{
			expectedSections.insert("profile_groups." + group.name);
			for (const std::string& profile : group.profiles)
				expectedSections.insert("profiles." + group.name + "." + profile);
		}

		std::string actionList;
		if (config.TryGetString("event_actions", "actions", actionList))
		{
			const std::vector<std::string> names = SplitNames(actionList);
			std::set<std::string> seenActions;
			for (const std::string& name : names)
			{
				if (!IsIdentifier(name) || !seenActions.insert(name).second)
				{
					error = "[event_actions] contains invalid or duplicate action '" + name + "'";
					return false;
				}
				const std::string section = "event_actions." + name;
				expectedSections.insert(section);
				const auto* values = config.GetSectionValues(section);
				if (!values) { error = "[" + section + "] is missing"; return false; }
				Model::EventAction action;
				action.name = name;
				action.delaySeconds = model.eventActionDelaySeconds;
				bool enabled = true;
				std::string enabledText;
				if (config.TryGetString(section, "enabled", enabledText) &&
					!ParseBoolean(enabledText, enabled))
				{
					error = "[" + section + "] enabled must be true or false";
					return false;
				}
				for (const auto& value : *values)
					if (value.first != "enabled" && value.first != "on" &&
						value.first != "when" && value.first != "program" &&
						value.first != "arguments" && value.first != "working_directory" &&
						value.first != "delay_seconds" && value.first != "renderer" &&
						value.first != "coalesce_role" && value.first != "activate_profiles" &&
						value.first != "evaluate_at_startup")
					{
						error = "[" + section + "] unknown key '" + value.first + "'";
						return false;
					}
				if (!enabled)
					continue;
				if (!ReadActionTrigger(config, model, section, action, error))
					return false;
				std::string activate;
				if (config.TryGetString(section, "activate_profiles", activate))
				{
					if (values->count("program") || values->count("arguments") ||
						values->count("working_directory"))
					{
						error = "[" + section + "] activate_profiles cannot have a program, arguments, or working_directory";
						return false;
					}
					action.delaySeconds = 0;
					action.renderer = "*";
					if (!ReadProfileActivations(activate, model, action, section, error))
						return false;
				}
				else
				{
					if (!config.TryGetString(section, "program", action.program) ||
						ConfigFile::Trim(action.program).empty())
					{
						error = "[" + section + "] requires program="; return false;
					}
					const std::string program = ConfigFile::NormalizeName(action.program);
					if (program.size() < 4 ||
						(program.substr(program.size() - 4) != ".exe" &&
						 program.substr(program.size() - 4) != ".bat" &&
						 program.substr(program.size() - 4) != ".cmd"))
					{
						error = "[" + section + "] program must end in .exe, .bat, or .cmd"; return false;
					}
					config.TryGetString(section, "arguments", action.arguments);
					config.TryGetString(section, "working_directory", action.workingDirectory);
					auto validationEvents = action.events;
					if (action.evaluateAtStartup)
						validationEvents.push_back("application.startup");
					if (!ValidateActionArgumentTemplates(action.arguments,
						validationEvents, "[" + section + "] arguments=", error, &model))
						return false;
				}
				std::string renderer;
				if (config.TryGetString(section, "renderer", renderer) &&
					!ParseActionRenderer(config, section, renderer, action, error))
					return false;
				std::string coalesceRole;
				if (config.TryGetString(section, "coalesce_role", coalesceRole))
				{
					action.coalesceRole = ConfigFile::NormalizeName(coalesceRole);
					if (action.coalesceRole.empty())
					{
						error = "[" + section + "] coalesce_role must not be empty";
						return false;
					}
				}
				std::string delay;
				if (config.TryGetString(section, "delay_seconds", delay) &&
					!ParseInteger(delay, 0, 30, action.delaySeconds))
				{
					error = "[" + section + "] delay_seconds must be a whole number from 0 to 30"; return false;
				}
				model.actions.push_back(std::move(action));
			}
		}
		if (const auto* eventValues = config.GetSectionValues("event_actions"))
			for (const auto& value : *eventValues)
				if (value.first != "actions")
				{
					error = "[event_actions] unknown key '" + value.first + "'"; return false;
				}
		for (const std::string& section : config.GetSectionNames())
			if (expectedSections.find(section) == expectedSections.end() &&
				!IsStateSection(section) &&
				!MainConfigSchema::OwnsSection(section) &&
				!RendererConfigView::OwnsSection(section) &&
				section != "output_display" && section.rfind("output_display.", 0) != 0 &&
                !ColorOutputProfileMigration::IsArchive(section) &&
                !CalibrationProfileMigration::IsArchive(section))
			{
				error = "unified renderer configuration has unknown or orphan section [" + section + "]";
				return false;
			}
		return true;
	}

	inline bool CollectRenderingProfileNames(const ConfigFile& config,
		std::vector<std::string>& profiles, std::string& error)
	{
		profiles.clear();
		Model model;
		if (!Read(config, model, error))
			return false;
		for (const Group& group : model.groups)
			if (group.name == "display")
			{
				profiles = group.profiles;
				return true;
			}
		error.clear();
		return true;
	}

	// A physical key event is deliberately resolved across every independent
	// group.  Thus one chord may select, for example, both a display profile and
	// a viewport profile.  Ambiguity is only an error within a single group.
	enum class KeySelectionGroups { All, State, Rendering, ExcludeRendering };

	inline bool SelectForKey(const Model& model, const std::string& key,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		std::vector<KeySelection>& selections, std::string& error,
		KeySelectionGroups groups = KeySelectionGroups::All)
	{
		selections.clear();
		error.clear();
		std::string canonicalKey;
		if (!CanonicalizeKeyChord(key, canonicalKey))
		{
			error = "key '" + key + "' is not a registrable shortcut";
			return false;
		}
		auto matchingChord = [&](const DisplayRuleExpression::Expression& expression,
			std::string& declaredChord)
		{
			for (const std::string& chord : expression.KeyChords())
			{
				std::string canonical;
				if (CanonicalizeKeyChord(chord, canonical) && canonical == canonicalKey)
				{
					declaredChord = chord;
					return true;
				}
			}
			return false;
		};
		auto matches = [&](const DisplayRuleExpression::Expression& expression,
			const std::string& declaredChord, int& specificity)
		{
			const DisplayRuleExpression::ValueLookup values =
				[&](const std::string& name, std::string& value)
				{
					if (name == "key") { value = declaredChord; return true; }
					return sourceValues(name, value);
				};
			return expression.Matches(values, specificity, error);
		};

		for (const Group& group : model.groups)
		{
			const bool rendering = group.name == "display";
			if ((groups == KeySelectionGroups::State && !group.stateOnly) ||
				(groups == KeySelectionGroups::Rendering && !rendering) ||
				(groups == KeySelectionGroups::ExcludeRendering && rendering))
				continue;
			if (!group.resetWhen.empty())
			{
				std::string declaredChord;
				if (matchingChord(group.resetExpression, declaredChord))
				{
					int specificity = 0;
					const bool matchesReset = matches(group.resetExpression,
						declaredChord, specificity);
					if (!matchesReset && !error.empty()) return false;
					if (matchesReset)
					{
						selections.push_back({ group.name,
							{ group.defaultSelection }, false });
						continue;
					}
				}
			}

			std::vector<std::string> selected;
			for (const std::string& profileName : group.profiles)
			{
				const Profile& profile = model.profiles.at(group.name + "." + profileName);
				std::string declaredChord;
				if (!matchingChord(profile.whenExpression, declaredChord)) continue;
				int specificity = 0;
				const bool matchesProfile = matches(profile.whenExpression,
					declaredChord, specificity);
				if (!matchesProfile && !error.empty()) return false;
				if (!matchesProfile)
					continue;
				selected.push_back(profileName);
				if (!group.multiSelection)
					break;
			}
			if (!selected.empty())
				selections.push_back({ group.name, std::move(selected), false });
		}
		return true;
	}

    // Subtitle profiles own HDR protection for every processing style. Fields
    // omitted by old configurations retain their already-resolved Zoom values.
    inline void ApplySubtitleHdrAnalysisSettings(const Profile& subtitle,
        ResolvedViewport& viewport)
    {
        const auto& settings=subtitle.settings;
        auto value=settings.find("hdr_peak_analysis_picture_only");
        if(value!=settings.end()) ParseBoolean(value->second,viewport.hdrPeakAnalysisPictureOnly);
        value=settings.find("hdr_peak_analysis_motion_compensation");
        if(value!=settings.end()) ParseBoolean(value->second,viewport.hdrPeakAnalysisMotionCompensation);
        value=settings.find("hdr_peak_analysis_height_percent");
        if(value!=settings.end()) ParseInteger(value->second,MIN_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT,
            MAX_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT,viewport.hdrPeakAnalysisHeightPercent);
        value=settings.find("hdr_peak_analysis_position");
        if(value!=settings.end()) viewport.hdrPeakAnalysisPosition=ConfigFile::NormalizeName(value->second);
    }

	inline bool ResolveViewport(const Model& model,
		const std::string& profileName, uint64_t generation,
		ResolvedViewport& viewport, std::string& error)
	{
		viewport = {};
		viewport.generation = generation;
		error.clear();
		if (profileName.empty() || profileName == "default")
			return true;

		const auto profile = model.profiles.find(
			"viewport." + ConfigFile::NormalizeName(profileName));
		if (profile == model.profiles.end())
		{
			error = "viewport profile '" + profileName + "' does not exist";
			return false;
		}
		viewport.profile = profile->second.name;
		viewport.profileLabel = profile->second.label;
		const auto& settings = profile->second.settings;
		auto value = settings.find("screen_aspect");
		if (value != settings.end())
		{
			if (!AspectRatioParser::Parse(value->second, 1.0, 4.0,
				viewport.screenAspect, error))
			{
				error = "[profiles.viewport." + viewport.profile +
					"] screen_aspect: " + error;
				return false;
			}
			viewport.hasScreenAspect = true;
			viewport.screenAspectInput = AspectRatioParser::Trim(value->second);
		}
		value = settings.find("vertical_alignment");
		if (value != settings.end())
		{
			const std::string alignment = ConfigFile::NormalizeName(value->second);
			if (!IsChoice(alignment, { "top", "center", "bottom" }))
			{
				error = "[profiles.viewport." + viewport.profile +
					"] vertical_alignment must be top, center, or bottom";
				return false;
			}
			viewport.verticalAlignment = alignment;
		}
		value = settings.find("picture_alignment_mode");
        if (value != settings.end())
        {
            const auto mode = ConfigFile::NormalizeName(value->second);
            if (!IsChoice(mode, { "manual", "auto" }))
            { error = "picture_alignment_mode must be manual or auto"; return false; }
            viewport.autoPictureAlignment = mode == "auto";
        }
		value = settings.find("screen_edge_padding");
		if (value != settings.end() && !ParseInteger(value->second, -100000, 100000,
			viewport.screenEdgePadding))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] screen_edge_padding must be a whole number from -100000 to 100000";
			return false;
		}
		value = settings.find("anamorphic_scale");
		if (value != settings.end() &&
			!AspectRatioParser::Parse(value->second, 0.5, 2.0,
				viewport.anamorphicScale, error))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] anamorphic_scale: " + error;
			return false;
		}
		value = settings.find("automatic_crop");
		if (value != settings.end() &&
			!ParseBoolean(value->second, viewport.automaticCrop))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] automatic_crop is invalid";
			return false;
		}
		if (!ReadArOscillationProtection(settings, viewport.arOscillationProtectionMs))
		{
			error = "ar_oscillation_protection_seconds must be between 0 and 20";
			return false;
		}
		value = settings.find("crop_narrower_content_to_fill_screen");
		if (value != settings.end() &&
			!ParseBoolean(value->second,
				viewport.cropNarrowerContentToFillScreen))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] crop_narrower_content_to_fill_screen is invalid";
			return false;
		}
		value = settings.find("crop_narrower_content_aspect_limit");
		if (value != settings.end())
		{
			viewport.hasCropNarrowerContentAspectLimit =
				AspectRatioParser::Parse(value->second, 1.0, 4.0,
					viewport.cropNarrowerContentAspectLimit, error);
			if (!viewport.hasCropNarrowerContentAspectLimit)
				error.clear();
		}
		value = settings.find("crop_wider_content_to_fill_screen");
		if (value != settings.end() &&
			!ParseBoolean(value->second,
				viewport.cropWiderContentToFillScreen))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] crop_wider_content_to_fill_screen is invalid";
			return false;
		}
		value = settings.find("crop_wider_content_aspect_limit");
		if (value != settings.end())
		{
			viewport.hasCropWiderContentAspectLimit =
				AspectRatioParser::Parse(value->second, 1.0, 4.0,
					viewport.cropWiderContentAspectLimit, error);
			if (!viewport.hasCropWiderContentAspectLimit)
				error.clear();
		}
		value = settings.find("subtitle_fit");
		if (value != settings.end() &&
			!ParseBoolean(value->second, viewport.subtitleFit))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] subtitle_fit is invalid";
			return false;
		}
		value = settings.find("hdr_peak_analysis_picture_only");
		if (value != settings.end() && !ParseBoolean(value->second,
			viewport.hdrPeakAnalysisPictureOnly))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] hdr_peak_analysis_picture_only is invalid";
			return false;
		}
		value = settings.find("hdr_peak_analysis_motion_compensation");
		if (value != settings.end() && !ParseBoolean(value->second,
			viewport.hdrPeakAnalysisMotionCompensation))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] hdr_peak_analysis_motion_compensation is invalid";
			return false;
		}
		value = settings.find("hdr_peak_analysis_height_percent");
		if (value != settings.end() && !ParseInteger(value->second,
			MIN_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT,
			MAX_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT,
			viewport.hdrPeakAnalysisHeightPercent))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] hdr_peak_analysis_height_percent is invalid";
			return false;
		}
		value = settings.find("hdr_peak_analysis_position");
		if (value != settings.end() &&
			!IsChoice(value->second, { "top", "center", "bottom" }))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] hdr_peak_analysis_position is invalid";
			return false;
		}
		if (value != settings.end())
			viewport.hdrPeakAnalysisPosition = value->second;
		value = settings.find("subtitle_hold_seconds");
		if (value != settings.end())
		{
			double seconds = 0.0;
			if (!DisplayRuleExpression::ParseNumber(
				ConfigFile::Trim(value->second), seconds) ||
				seconds < MIN_SUBTITLE_HOLD_SECONDS ||
				seconds > MAX_SUBTITLE_HOLD_SECONDS)
			{
				error = "[profiles.viewport." + viewport.profile +
					"] subtitle_hold_seconds is invalid";
				return false;
			}
			viewport.subtitleHoldMilliseconds =
				static_cast<uint64_t>(std::llround(seconds * 1000.0));
		}
		value = settings.find("subtitle_engage_drift_ms");
		if (value != settings.end())
		{
			int milliseconds = 0;
			if (!ParseInteger(value->second, 0, 30000, milliseconds))
			{
				error = "[profiles.viewport." + viewport.profile +
					"] subtitle_engage_drift_ms is invalid";
				return false;
			}
			viewport.subtitleEngageDriftMilliseconds =
				static_cast<uint64_t>(milliseconds);
		}
		value = settings.find("subtitle_release_drift_ms");
		if (value != settings.end())
		{
			int milliseconds = 0;
			if (!ParseInteger(value->second, 0, 30000, milliseconds))
			{
				error = "[profiles.viewport." + viewport.profile +
					"] subtitle_release_drift_ms is invalid";
				return false;
			}
			viewport.subtitleReleaseDriftMilliseconds =
				static_cast<uint64_t>(milliseconds);
		}
		value = settings.find("subtitle_padding_pixels");
		if (value != settings.end() &&
			!ParseInteger(value->second, 0, 500,
				viewport.subtitlePaddingPixels))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] subtitle_padding_pixels is invalid";
			return false;
		}
		value = settings.find("subtitle_target_buffer_pixels");
		if (value != settings.end() &&
			!ParseInteger(value->second, 0,
				MAX_SUBTITLE_TARGET_BUFFER_PIXELS,
				viewport.subtitleTargetBufferPixels))
		{
			error = "[profiles.viewport." + viewport.profile +
				"] subtitle_target_buffer_pixels is invalid";
			return false;
		}
		return true;
	}

	// Cycle keys are independent from normal shortcut expressions. Each group
	// advances only through profiles that explicitly share the pressed chord;
	// an inactive/non-member current profile starts at the first match.
	inline bool SelectCycleForKey(const Model& model, const std::string& key,
		const Selections& currentSelections,
		std::vector<KeySelection>& selections, std::string& error)
	{
		selections.clear();
		error.clear();
		std::string canonicalKey;
		if (!CanonicalizeKeyChord(key, canonicalKey))
		{
			error = "key '" + key + "' is not a registrable shortcut";
			return false;
		}
		for (const Group& group : model.groups)
		{
			if (group.multiSelection)
				continue;
			std::vector<std::string> matches;
			for (const std::string& name : group.profiles)
			{
				const Profile& profile = model.profiles.at(group.name + "." + name);
				if (profile.cycleShortcut == canonicalKey)
					matches.push_back(name);
			}
			if (matches.empty()) continue;
			const auto current = currentSelections.find(group.name);
			const std::string currentName = current == currentSelections.end() ||
				current->second.empty() ? std::string() : current->second.front();
			auto selected = std::find(matches.begin(), matches.end(), currentName);
			const size_t next = selected == matches.end() ? 0 :
				(static_cast<size_t>(selected - matches.begin()) + 1) % matches.size();
			selections.push_back({ group.name, { matches[next] }, false });
		}
		return true;
	}

	// Zoom is a second, independently selected profile family. It deliberately
	// overlays only crop and subtitle controls, leaving the selected physical
	// screen geometry untouched.
	inline bool ResolveZoom(const Model& model, const std::string& profileName,
		ResolvedViewport& viewport, std::string& error)
	{
		error.clear();
		if (profileName.empty() || profileName == "default") return true;
		const auto profile = model.profiles.find(
			"zoom." + ConfigFile::NormalizeName(profileName));
		if (profile == model.profiles.end())
		{
			error = "zoom profile '" + profileName + "' does not exist";
			return false;
		}
		viewport.zoomProfile = profile->second.name;
		const auto& settings = profile->second.settings;
		auto value = settings.find("automatic_crop");
		if (value != settings.end() &&
			!ParseBoolean(value->second, viewport.automaticCrop))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] automatic_crop is invalid";
			return false;
		}
		if (!ReadArOscillationProtection(settings, viewport.arOscillationProtectionMs))
		{
			error = "ar_oscillation_protection_seconds must be between 0 and 20";
			return false;
		}
		value = settings.find("crop_narrower_content_to_fill_screen");
		if (value != settings.end() && !ParseBoolean(value->second,
			viewport.cropNarrowerContentToFillScreen))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] crop_narrower_content_to_fill_screen is invalid";
			return false;
		}
		value = settings.find("crop_narrower_content_aspect_limit");
		if (value != settings.end())
		{
			viewport.hasCropNarrowerContentAspectLimit =
				AspectRatioParser::Parse(value->second, 1.0, 4.0,
					viewport.cropNarrowerContentAspectLimit, error);
			if (!viewport.hasCropNarrowerContentAspectLimit) error.clear();
		}
		value = settings.find("crop_wider_content_to_fill_screen");
		if (value != settings.end() && !ParseBoolean(value->second,
			viewport.cropWiderContentToFillScreen))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] crop_wider_content_to_fill_screen is invalid";
			return false;
		}
		value = settings.find("crop_wider_content_aspect_limit");
		if (value != settings.end())
		{
			viewport.hasCropWiderContentAspectLimit =
				AspectRatioParser::Parse(value->second, 1.0, 4.0,
					viewport.cropWiderContentAspectLimit, error);
			if (!viewport.hasCropWiderContentAspectLimit) error.clear();
		}
		value = settings.find("fixed_crop_aspect");
		if (value != settings.end() &&
			!AspectRatioParser::Parse(value->second, 1.0, 4.0,
				viewport.fixedCropAspect, error))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] fixed_crop_aspect: " + error;
			return false;
		}
		viewport.hasFixedCropAspect = value != settings.end();
		value = settings.find("subtitle_fit");
		if (value != settings.end() && !ParseBoolean(value->second,
			viewport.subtitleFit))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] subtitle_fit is invalid";
			return false;
		}
		value = settings.find("hdr_peak_analysis_picture_only");
		if (value != settings.end() && !ParseBoolean(value->second,
			viewport.hdrPeakAnalysisPictureOnly))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] hdr_peak_analysis_picture_only is invalid";
			return false;
		}
		value = settings.find("hdr_peak_analysis_motion_compensation");
		if (value != settings.end() && !ParseBoolean(value->second,
			viewport.hdrPeakAnalysisMotionCompensation))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] hdr_peak_analysis_motion_compensation is invalid";
			return false;
		}
		value = settings.find("hdr_peak_analysis_height_percent");
		if (value != settings.end() && !ParseInteger(value->second,
			MIN_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT,
			MAX_HDR_PEAK_ANALYSIS_HEIGHT_PERCENT,
			viewport.hdrPeakAnalysisHeightPercent))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] hdr_peak_analysis_height_percent is invalid";
			return false;
		}
		value = settings.find("hdr_peak_analysis_position");
		if (value != settings.end() &&
			!IsChoice(value->second, { "top", "center", "bottom" }))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] hdr_peak_analysis_position is invalid";
			return false;
		}
		if (value != settings.end())
			viewport.hdrPeakAnalysisPosition = value->second;
		value = settings.find("subtitle_hold_seconds");
		if (value != settings.end())
		{
			double seconds = 0.0;
			if (!DisplayRuleExpression::ParseNumber(
				ConfigFile::Trim(value->second), seconds) ||
				seconds < MIN_SUBTITLE_HOLD_SECONDS ||
				seconds > MAX_SUBTITLE_HOLD_SECONDS)
			{
				error = "[profiles.zoom." + viewport.zoomProfile +
					"] subtitle_hold_seconds is invalid";
				return false;
			}
			viewport.subtitleHoldMilliseconds =
				static_cast<uint64_t>(std::llround(seconds * 1000.0));
		}
		auto resolveMilliseconds = [&settings, &viewport, &error](const char* key,
			uint64_t& destination) -> bool
		{
			const auto configured = settings.find(key);
			if (configured == settings.end()) return true;
			int milliseconds = 0;
			if (!ParseInteger(configured->second, 0, 30000, milliseconds))
			{
				error = "[profiles.zoom." + viewport.zoomProfile + "] " + key +
					" is invalid";
				return false;
			}
			destination = static_cast<uint64_t>(milliseconds);
			return true;
		};
		if (!resolveMilliseconds("subtitle_engage_drift_ms",
			viewport.subtitleEngageDriftMilliseconds) ||
			!resolveMilliseconds("subtitle_release_drift_ms",
				viewport.subtitleReleaseDriftMilliseconds))
			return false;
		value = settings.find("subtitle_padding_pixels");
		if (value != settings.end() && !ParseInteger(value->second, 0, 500,
			viewport.subtitlePaddingPixels))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] subtitle_padding_pixels is invalid";
			return false;
		}
		value = settings.find("subtitle_target_buffer_pixels");
		if (value != settings.end() && !ParseInteger(value->second, 0,
			MAX_SUBTITLE_TARGET_BUFFER_PIXELS, viewport.subtitleTargetBufferPixels))
		{
			error = "[profiles.zoom." + viewport.zoomProfile +
				"] subtitle_target_buffer_pixels is invalid";
			return false;
		}
		return true;
	}

	inline bool ResolveQueue(const Model& model, const std::string& profileName,
		ResolvedQueue& queue, std::string& error)
	{
		queue = {};
		const auto profile = model.profiles.find("queue." + profileName);
		if (profile == model.profiles.end())
		{
			error = "queue profile '" + profileName + "' is not defined";
			return false;
		}
		queue.profile = profileName;
		const auto& settings = profile->second.settings;
		queue.delay = model.delayDefaults;
		auto resolveDelay = [&](const char* key, bool& enabled) {
			const auto item = settings.find(key);
			if (item == settings.end() || ParseBoolean(item->second, enabled)) return true;
			error = "[queue." + profileName + "] " + key + " is invalid";
			return false;
		};
		if (!resolveDelay("optimize_startup_delay", queue.delay.startup) ||
			!resolveDelay("correct_presentation_delay", queue.delay.presentation)) return false;
		const auto expectedDelay = settings.find("expected_delay_ms");
		if (expectedDelay != settings.end() &&
			!ParseInteger(expectedDelay->second, 0, PresentationConfig::MaximumExpectedDelayMs, queue.delay.expectedMs))
		{
			error = "[queue." + profileName + "] expected_delay_ms is invalid";
			return false;
		}
		auto resolveSize = [&](const char* key, int minimum, int maximum,
			bool& configured, size_t& resolved) -> bool
		{
			const auto setting = settings.find(key);
			if (setting == settings.end()) return true;
			int value = 0;
			if (!ParseInteger(setting->second, minimum, maximum, value))
			{
				error = "[profiles.queue." + profileName + "] " + key + " is invalid";
				return false;
			}
			configured = true;
			resolved = static_cast<size_t>(value);
			return true;
		};
		auto resolveInteger = [&](const char* key, int minimum, int maximum,
			bool& configured, int& resolved) -> bool
		{
			const auto setting = settings.find(key);
			if (setting == settings.end()) return true;
			if (!ParseInteger(setting->second, minimum, maximum, resolved))
			{
				error = "[profiles.queue." + profileName + "] " + key + " is invalid";
				return false;
			}
			configured = true;
			return true;
		};
		if (!resolveSize("queue_size", 1, INT_MAX,
			queue.hasQueueSize, queue.queueSize) ||
			!resolveInteger("presentation_queue_depth", 1, PresentationConfig::MaximumDepth,
				queue.hasPresentationQueueDepth, queue.presentationQueueDepth) ||
			!resolveSize("lead_frames", 0, 16,
				queue.hasLeadFrames, queue.leadFrames) ||
			!resolveSize("target_frames", 0, 16,
				queue.hasTargetFrames, queue.targetFrames) ||
			!resolveSize("active_picture_lookahead_frames", 0, 8,
				queue.hasActivePictureLookaheadFrames,
				queue.activePictureLookaheadFrames) ||
			!resolveSize("startup_preroll_frames", 0, 16,
				queue.hasStartupPrerollFrames, queue.startupPrerollFrames) ||
			!resolveInteger("reset_after_render_restart_seconds", 1, INT_MAX,
				queue.hasResetAfterRendererRestartSeconds,
				queue.resetAfterRendererRestartSeconds) ||
			!resolveInteger("reset_queue_too_large_percent", 1, 200,
				queue.hasResetQueueTooLargePercent,
				queue.resetQueueTooLargePercent))
			return false;
		// steady_reserve_frames remains a read-compatible alias. Canonical
		// target_frames wins only after duplicate validation has rejected both.
		if (!queue.hasTargetFrames && !resolveSize("steady_reserve_frames", 0, 16,
			queue.hasTargetFrames, queue.targetFrames))
			return false;
		return true;
	}

    inline bool PreferIndependentFlip(const Model& model, const std::string& profileName)
    {
        const auto profile = model.profiles.find("output_display." + ConfigFile::NormalizeName(profileName));
        if (profile == model.profiles.end()) return true;
        const auto preference = profile->second.settings.find("fullscreen_presentation");
        return preference == profile->second.settings.end() ||
            ConfigFile::NormalizeName(preference->second) != "windows_managed";
    }

    // Profiles already contain inherited settings after Read. An absent key
    // preserves the legacy global target until Config migrates it on Save.
    inline std::string ResolveOutputDisplayMonitor(const Model& model, const std::string& profileName)
    {
        const auto profile = model.profiles.find("output_display." + ConfigFile::NormalizeName(profileName));
        if (profile == model.profiles.end()) return {};
        const auto monitor = profile->second.settings.find("monitor");
        return monitor == profile->second.settings.end() ? std::string() : ConfigFile::Trim(monitor->second);
    }

	inline bool ResolveLldv(const Model& model, const std::string& profileName,
		ResolvedLldv& lldv, std::string& error)
	{
		lldv = {};
		error.clear();
		if (profileName.empty())
			return true;
		const auto profile = model.profiles.find(
			"lldv." + ConfigFile::NormalizeName(profileName));
		if (profile == model.profiles.end())
		{
			error = "LLDV profile '" + profileName + "' is not defined";
			return false;
		}
		lldv.profile = profile->second.name;
		const auto& settings = profile->second.settings;
		const auto mode = settings.find("dolby_vision_tunnel");
		if (mode != settings.end())
		{
			if (!ParseBoolean(mode->second, lldv.dolbyVisionTunnel))
			{
				error = "[lldv." + lldv.profile + "] dolby_vision_tunnel is invalid";
				return false;
			}
			lldv.hasDolbyVisionTunnel = true;
		}
		auto resolve = [&](const char* key, bool& configured,
			double& destination, bool strictlyPositive) -> bool
		{
			const auto value = settings.find(key);
			if (value == settings.end())
				return true;
			double parsed = 0.0;
			if (!DisplayRuleExpression::ParseNumber(
				ConfigFile::Trim(value->second), parsed) ||
				!std::isfinite(parsed) || parsed < 0.0 ||
				(strictlyPositive && parsed <= 0.0))
			{
				error = "[lldv." + lldv.profile + "] " + key +
					" is invalid";
				return false;
			}
			configured = true;
			destination = parsed;
			return true;
		};
		return resolve("max_cll", lldv.hasMaxCll, lldv.maxCll, false) &&
			resolve("max_fall", lldv.hasMaxFall, lldv.maxFall, false) &&
			resolve("mastering_min_luminance",
				lldv.hasMasteringMinLuminance,
				lldv.masteringMinLuminance, false) &&
			resolve("mastering_max_luminance",
				lldv.hasMasteringMaxLuminance,
				lldv.masteringMaxLuminance, true);
	}

	inline bool SelectAutomaticGroup(const Model& model, const Group& group,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		AutomaticSelection& selection, std::string& error)
	{
		selection = { group.name, {}, false };
		const auto values = [&](const std::string& name, std::string& value)
		{
			if (name == "key") { value = "none"; return true; }
			return sourceValues && sourceValues(name, value);
		};
		if (!group.stateOnly)
			for (const auto& profileName : group.profiles)
			{
				if (profileName == group.defaultSelection && group.name != "display")
					continue;
				const auto& profile = model.profiles.at(group.name + "." + profileName);
				if (profile.when.empty()) continue;
				int specificity = 0;
				const bool matches = profile.whenExpression.Matches(values, specificity, error);
				if (!matches && !error.empty()) return false;
				if (!matches) continue;
				selection.profiles.push_back(profileName);
				if (!group.multiSelection)
					break;
			}
		if (selection.profiles.empty() && (group.stateOnly || group.defaultSelection != "auto"))
		{
			selection.profiles = { group.defaultSelection };
			selection.configuredDefault = true;
		}
		return true;
	}

	// The application resolves selection-dependent Rendering after all input
	// groups settle. A renderer-only caller can use the configured baseline
	// until it receives that application-owned selection.
	inline bool SelectAutomatic(const Model& model,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		std::vector<AutomaticSelection>& selections, std::string& error)
	{
		selections.clear();
		error.clear();
		for (const Group& group : model.groups)
		{
			AutomaticSelection selection;
			if (group.name == "display" && !model.displayRuleInputs.empty())
			{
				if (group.defaultSelection == "auto")
					continue;
				selection = { group.name, { group.defaultSelection }, true };
			}
			else if (!SelectAutomaticGroup(model, group, sourceValues, selection, error))
				return false;
			if (!selection.profiles.empty())
				selections.push_back(std::move(selection));
		}
		return true;
	}

	// Extract application-local accelerators from the same configuration
	// expressions used for selection. `${key}` is deliberately restricted to a
	// quoted equality literal so registration is finite and deterministic.
	inline bool CollectKeyChords(const Model& model, std::vector<std::string>& chords,
		std::string& error)
	{
		chords.clear();
		error.clear();
		auto collect = [&chords](const DisplayRuleExpression::Expression& expression)
		{
			for (const std::string& chord : expression.KeyChords())
			{
				std::string canonical;
				if (CanonicalizeKeyChord(chord, canonical))
					chords.push_back(canonical);
			}
		};
		for (const Group& group : model.groups)
		{
			if (!group.resetWhen.empty()) collect(group.resetExpression);
			for (const std::string& name : group.profiles)
			{
				const Profile& profile = model.profiles.at(group.name + "." + name);
				if (!profile.when.empty()) collect(profile.whenExpression);
				if (!profile.cycleShortcut.empty()) chords.push_back(profile.cycleShortcut);
			}
		}
		std::sort(chords.begin(), chords.end());
		chords.erase(std::unique(chords.begin(), chords.end(), [](const std::string& left, const std::string& right)
			{ return left == right; }), chords.end());
		return true;
	}
}
