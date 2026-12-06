#pragma once

// "Low latency": the renderer's snapshot copy gets [queue.Low_Latency], depth 1 and no
// frame carry-over; on through restarts, off at VP start or a new input. VP answers it.

#include <cstddef>
#include <string>
#include <vector>

namespace PatgenLowLatency
{
	constexpr const char* Command = "low_latency";
	constexpr const char* StateCommand = "low_latency_state";
	constexpr const char* Off = "Low latency is off.";
	constexpr const char* KeptBack = "Low latency stays off: VP's renderer kept its current settings; vp.log says why.";

	// Named in vp.log's "Queue profile applied" line. Not lower-case, so never
	// a stored profile's name (ConfigFile::NormalizeName).
	constexpr const char* QueueProfile = "PATGEN low latency";
	constexpr const char* RestoreProfile = "PATGEN low latency off";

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

	// No event turns the box on, so no restart can loop.
	enum class Event
	{
		InputRestarted,
		InputStopped,
		OtherInputStarted,
		RendererRestarted,
	};
	inline bool After(bool on, Event event)
	{
		return on && (event == Event::InputRestarted || event == Event::RendererRestarted);
	}

	inline Event StopEvent(bool wantToRestartCapture, bool sameDeviceComesBack)
	{
		return wantToRestartCapture && sameDeviceComesBack ? Event::InputRestarted : Event::InputStopped;
	}

	// [queue.Low_Latency]'s values; the lookahead and the reset delay stay the
	// user's. At a queue of one, a lower high water trips on every frame.
	constexpr std::size_t QueueSize = 1;
	constexpr std::size_t LeadFrames = 1;
	constexpr std::size_t StartupPrerollFrames = 0;
	constexpr std::size_t TargetFrames = 1;
	constexpr int HighWaterPercent = 200;
	template <typename Queue>
	void SetQueue(Queue& queue)
	{
		queue.profile = QueueProfile;
		queue.hasQueueSize = true;
		queue.queueSize = QueueSize;
		queue.hasLeadFrames = true;
		queue.leadFrames = LeadFrames;
		queue.hasStartupPrerollFrames = true;
		queue.startupPrerollFrames = StartupPrerollFrames;
		queue.hasTargetFrames = true;
		queue.targetFrames = TargetFrames;
		queue.hasResetQueueTooLargePercent = true;
		queue.resetQueueTooLargePercent = HighWaterPercent;
	}

	// VP applies a queue only when a profile is named, so with none named the
	// box's values would stay; one naming no value gives back VP's defaults.
	template <typename Queue>
	void RestoreQueue(Queue& queue)
	{
		queue = Queue();
		queue.profile = RestoreProfile;
	}

	constexpr const char* DepthSection = "general";
	constexpr const char* DepthKey = "presentation_queue_depth";
	constexpr const char* Depth = "1";

	// Set off in every section of the copy that holds them.
	struct Key
	{
		const char* key;
		const char* value;
	};
	inline const std::vector<Key>& FrameStateKeys()
	{
		static const std::vector<Key> keys = {
			{ "smoothing_period", "0" },
			{ "smooth_motion", "off" },
			{ "deinterlace", "off" } };
		return keys;
	}
	constexpr const char* SmoothingKey = "smoothing_period";

	// A tone section the copy holds gets the key, else libplacebo's 20-frame default
	// applies; never one it lacks, which would become its group's baseline.
	template <typename IsChildNamespace>
	bool IsToneSection(const std::string& section, IsChildNamespace isChildNamespace)
	{
		const std::string root = "vprenderer";
		const std::string input = "vprenderer.input";
		if (section == root || section == input) return true;
		if (section.rfind(input + ".", 0) == 0)
			return section.find('.', input.size() + 1) == std::string::npos;
		if (section.rfind(root + ".", 0) != 0) return false;
		const std::string name = section.substr(root.size() + 1);
		return name.find('.') == std::string::npos && !isChildNamespace(name);
	}

	struct Report
	{
		std::vector<std::string> smoothing;   // sections with smoothing_period 0
		std::vector<std::string> other;       // "<section> <key>" for the other frame-state keys
	};

	// copy: a ConfigFile copy, never the file VP loaded.
	template <typename Config, typename IsChildNamespace>
	Report SetAside(Config& copy, bool targetModel, IsChildNamespace isChildNamespace)
	{
		Report report;
		copy.SetValueInMemory(DepthSection, DepthKey, Depth);
		for (const std::string& section : copy.GetSectionNames())
		{
			for (const Key& entry : FrameStateKeys())
			{
				std::string value;
				const bool smoothing = std::string(entry.key) == SmoothingKey;
				const bool held = copy.TryGetString(section, entry.key, value);
				if (!held && !(smoothing && targetModel && IsToneSection(section, isChildNamespace)))
					continue;
				copy.SetValueInMemory(section, entry.key, entry.value);
				if (smoothing) report.smoothing.push_back(section);
				else report.other.push_back(section + " " + entry.key);
			}
		}
		return report;
	}

	inline std::string Describe(const Report& report)
	{
		std::string text = "queue_size " + std::to_string(QueueSize) + ", target_frames " +
			std::to_string(TargetFrames) + ", lead_frames " + std::to_string(LeadFrames) +
			", startup_preroll_frames " + std::to_string(StartupPrerollFrames) +
			", reset_queue_too_large_percent " + std::to_string(HighWaterPercent) +
			"; [general] presentation_queue_depth " + Depth + "; smoothing_period 0 in ";
		if (report.smoothing.empty())
			text += "no section (none of the copy's sections takes it; the renderer's default applies)";
		for (std::size_t i = 0; i < report.smoothing.size(); ++i)
			text += (i ? ", [" : "[") + report.smoothing[i] + "]";
		text += "; set to off:";
		if (report.other.empty())
			text += " nothing else (smooth_motion and deinterlace as their defaults, off and auto)";
		for (std::size_t i = 0; i < report.other.size(); ++i)
			text += (i ? ", [" : " [") + report.other[i].substr(0, report.other[i].find(' ')) + "] " +
				report.other[i].substr(report.other[i].find(' ') + 1);
		return text;
	}
}
