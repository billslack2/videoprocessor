#include <pch.h>

#include "UnifiedProfileRuntime.h"

#include <DebugLog.h>
#include <EventActionLauncher.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <set>
#include <sstream>
#include <windows.h>


namespace
{
	bool ReadStateEntry(const std::string& line,
		std::string& key, std::string& value)
	{
		const std::string trimmed = ConfigFile::Trim(line);
		if (trimmed.empty() || trimmed.front() == '#' ||
			trimmed.front() == ';')
			return false;
		const size_t colon = trimmed.find(':');
		const size_t equals = trimmed.find('=');
		const size_t separator = colon == std::string::npos ? equals :
			(equals == std::string::npos ? colon :
				std::min(colon, equals));
		if (separator == std::string::npos)
			return false;
		key = ConfigFile::NormalizeName(trimmed.substr(0, separator));
		value = ConfigFile::NormalizeName(trimmed.substr(separator + 1));
		return !key.empty() && !value.empty();
	}


	const RendererProfileConfig::Selection& GroupSelection(
		const RendererProfileConfig::Selections& selections, const std::string& group)
	{
		static const RendererProfileConfig::Selection empty;
		const auto selected = selections.find(group);
		return selected == selections.end() ? empty : selected->second;
	}

	uint64_t SelectionRevision(const UnifiedProfileRuntime::Snapshot& snapshot,
		const std::string& group)
	{
		const auto revision = snapshot.selectionRevisions.find(group);
		return revision == snapshot.selectionRevisions.end() ? 0 : revision->second;
	}

	bool IsValidSelection(const RendererProfileConfig::Group& group,
		const RendererProfileConfig::Selection& profiles)
	{
		if (profiles.empty() || (!group.multiSelection && profiles.size() != 1))
			return false;
		std::set<std::string> unique;
		for (const auto& profile : profiles)
			if (!unique.insert(profile).second ||
				!RendererProfileConfig::HasProfile(group, profile))
				return false;
		return true;
	}

	bool HasPersistentGroups(const RendererProfileConfig::Model& model)
	{
		return std::any_of(model.groups.begin(), model.groups.end(),
			[](const RendererProfileConfig::Group& group) { return group.persistSelection; });
	}

	std::string StateKey(const std::string& group)
	{
		return RendererProfileConfig::IsStateSection(group) ? group : "profile." + group;
	}

	bool SameEffectiveState(
		const UnifiedProfileRuntime::Snapshot& left,
		const UnifiedProfileRuntime::Snapshot& right)
	{
		if (!(left.manualSelections == right.manualSelections &&
			left.effectiveSelections == right.effectiveSelections &&
			left.managesShaderProfiles == right.managesShaderProfiles &&
			left.viewport.profile == right.viewport.profile &&
			left.viewport.profileLabel == right.viewport.profileLabel &&
			left.viewport.zoomProfile == right.viewport.zoomProfile &&
			left.viewport.screenAspect.numerator ==
				right.viewport.screenAspect.numerator &&
			left.viewport.screenAspect.denominator ==
				right.viewport.screenAspect.denominator &&
			left.viewport.hasScreenAspect ==
				right.viewport.hasScreenAspect &&
			left.viewport.screenAspectInput ==
				right.viewport.screenAspectInput &&
			left.viewport.verticalAlignment ==
				right.viewport.verticalAlignment &&
			left.viewport.anamorphicScale.numerator ==
				right.viewport.anamorphicScale.numerator &&
			left.viewport.anamorphicScale.denominator ==
				right.viewport.anamorphicScale.denominator &&
			left.viewport.automaticCrop == right.viewport.automaticCrop &&
			left.viewport.arOscillationProtectionMs == right.viewport.arOscillationProtectionMs &&
			left.viewport.cropNarrowerContentToFillScreen ==
				right.viewport.cropNarrowerContentToFillScreen &&
			left.viewport.hasCropNarrowerContentAspectLimit ==
				right.viewport.hasCropNarrowerContentAspectLimit &&
			left.viewport.cropNarrowerContentAspectLimit.numerator ==
				right.viewport.cropNarrowerContentAspectLimit.numerator &&
			left.viewport.cropNarrowerContentAspectLimit.denominator ==
				right.viewport.cropNarrowerContentAspectLimit.denominator &&
			left.viewport.cropWiderContentToFillScreen ==
				right.viewport.cropWiderContentToFillScreen &&
			left.viewport.hasCropWiderContentAspectLimit ==
				right.viewport.hasCropWiderContentAspectLimit &&
			left.viewport.cropWiderContentAspectLimit.numerator ==
				right.viewport.cropWiderContentAspectLimit.numerator &&
			left.viewport.cropWiderContentAspectLimit.denominator ==
				right.viewport.cropWiderContentAspectLimit.denominator &&
			left.viewport.hasFixedCropAspect == right.viewport.hasFixedCropAspect &&
			left.viewport.fixedCropAspect.numerator ==
				right.viewport.fixedCropAspect.numerator &&
			left.viewport.fixedCropAspect.denominator ==
				right.viewport.fixedCropAspect.denominator &&
			left.viewport.subtitleFit == right.viewport.subtitleFit &&
			left.viewport.hdrPeakAnalysisPictureOnly ==
				right.viewport.hdrPeakAnalysisPictureOnly &&
			left.viewport.hdrPeakAnalysisMotionCompensation ==
				right.viewport.hdrPeakAnalysisMotionCompensation &&
			left.viewport.hdrPeakAnalysisHeightPercent ==
				right.viewport.hdrPeakAnalysisHeightPercent &&
			left.viewport.hdrPeakAnalysisPosition ==
				right.viewport.hdrPeakAnalysisPosition &&
			left.viewport.subtitleHoldMilliseconds ==
				right.viewport.subtitleHoldMilliseconds &&
			left.viewport.subtitleEngageDriftMilliseconds ==
				right.viewport.subtitleEngageDriftMilliseconds &&
			left.viewport.subtitleReleaseDriftMilliseconds ==
				right.viewport.subtitleReleaseDriftMilliseconds &&
			left.viewport.subtitlePaddingPixels ==
				right.viewport.subtitlePaddingPixels &&
			left.viewport.subtitleTargetBufferPixels ==
				right.viewport.subtitleTargetBufferPixels))
			return false;
		if (left.queue.profile != right.queue.profile ||
			left.queue.hasQueueSize != right.queue.hasQueueSize ||
			left.queue.queueSize != right.queue.queueSize ||
			left.preferIndependentFlip != right.preferIndependentFlip ||
			left.queue.delay.startup != right.queue.delay.startup ||
			left.queue.delay.presentation != right.queue.delay.presentation ||
			left.queue.delay.expectedMs != right.queue.delay.expectedMs ||
			left.queue.hasPresentationQueueDepth != right.queue.hasPresentationQueueDepth ||
			left.queue.presentationQueueDepth != right.queue.presentationQueueDepth ||
			left.queue.hasLeadFrames != right.queue.hasLeadFrames ||
			left.queue.leadFrames != right.queue.leadFrames ||
			left.queue.hasTargetFrames != right.queue.hasTargetFrames ||
			left.queue.targetFrames != right.queue.targetFrames ||
			left.queue.hasActivePictureLookaheadFrames !=
				right.queue.hasActivePictureLookaheadFrames ||
			left.queue.activePictureLookaheadFrames !=
				right.queue.activePictureLookaheadFrames ||
			left.queue.hasStartupPrerollFrames !=
				right.queue.hasStartupPrerollFrames ||
			left.queue.startupPrerollFrames !=
				right.queue.startupPrerollFrames ||
			left.queue.hasResetAfterRendererRestartSeconds !=
				right.queue.hasResetAfterRendererRestartSeconds ||
			left.queue.resetAfterRendererRestartSeconds !=
				right.queue.resetAfterRendererRestartSeconds ||
			left.queue.hasResetQueueTooLargePercent !=
				right.queue.hasResetQueueTooLargePercent ||
			left.queue.resetQueueTooLargePercent !=
				right.queue.resetQueueTooLargePercent)
			return false;
		if (left.lldv.hasDolbyVisionTunnel != right.lldv.hasDolbyVisionTunnel ||
			left.lldv.dolbyVisionTunnel != right.lldv.dolbyVisionTunnel ||
			left.lldv.profile != right.lldv.profile ||
			left.lldv.hasMaxCll != right.lldv.hasMaxCll ||
			left.lldv.maxCll != right.lldv.maxCll ||
			left.lldv.hasMaxFall != right.lldv.hasMaxFall ||
			left.lldv.maxFall != right.lldv.maxFall ||
			left.lldv.hasMasteringMinLuminance !=
				right.lldv.hasMasteringMinLuminance ||
			left.lldv.masteringMinLuminance !=
				right.lldv.masteringMinLuminance ||
			left.lldv.hasMasteringMaxLuminance !=
				right.lldv.hasMasteringMaxLuminance ||
			left.lldv.masteringMaxLuminance !=
				right.lldv.masteringMaxLuminance)
			return false;

		const auto& leftValues = left.variables.Values();
		const auto& rightValues = right.variables.Values();
		for (const auto& item : leftValues)
		{
			if (item.first == "viewport_generation")
				continue;
			const auto other = rightValues.find(item.first);
			if (other == rightValues.end() ||
				item.second.type != other->second.type)
				return false;
			std::string leftText;
			std::string rightText;
			if (!item.second.ToExpressionText(leftText) ||
				!other->second.ToExpressionText(rightText) ||
				leftText != rightText)
				return false;
		}
		for (const auto& item : rightValues)
			if (item.first != "viewport_generation" &&
				leftValues.find(item.first) == leftValues.end())
				return false;
		return true;
	}


	constexpr const char* SourceVariableNames[] = {
		"eotf", "transfer", "colorspace", "primaries", "format",
		"resolution", "range", "scan", "hdr_metadata", "interlaced",
		"source_rate", "cadence", "width", "height"
	};

	constexpr const char* AdditionalRenderingSourceNames[] = { "renderer", "actual_refresh" };

	void PublishSourceVariable(const DisplayRuleExpression::ValueLookup& lookup,
		const std::string& name, std::map<std::string, StateVariables::Value>& variables)
	{
		std::string text;
		if (!lookup(name, text) || text.empty())
			return;
		DisplayRuleExpression::ValueType type;
		if (!DisplayRuleExpression::GetVariableType(name, type))
			return;
		if (type == DisplayRuleExpression::ValueType::Boolean)
		{
			const std::string normalized = ConfigFile::NormalizeName(text);
			if (normalized == "true" || normalized == "false")
				variables[name] = StateVariables::Value::Boolean(normalized == "true");
		}
		else if (type == DisplayRuleExpression::ValueType::Number)
		{
			double number = 0.0;
			if (DisplayRuleExpression::ParseNumber(text, number))
				variables[name] = StateVariables::Value::Number(number);
		}
		else
			variables[name] = StateVariables::Value::Text(text);
	}

	bool IsExplicitRenderingSelection(const RendererProfileConfig::KeySelection& selection)
	{
		return selection.group == "display" && !selection.resetToAutomatic;
	}


	bool SnapshotValueChanged(
		const std::shared_ptr<const UnifiedProfileRuntime::Snapshot>& previous,
		const std::shared_ptr<const UnifiedProfileRuntime::Snapshot>& current,
		const std::string& name)
	{
		std::string before;
		std::string after;
		const bool hadBefore = previous && previous->LookupVariable(name, before);
		const bool hasAfter = current && current->LookupVariable(name, after);
		return hadBefore != hasAfter || (hadBefore && before != after);
	}


	bool IsSourceAspectVariable(const std::string& name)
	{
		return name == "source_aspect" || name == "previous.source_aspect";
	}

	bool LookupActionValue(const std::string& name, const std::string& event,
		const std::string& reason,
		const std::shared_ptr<const UnifiedProfileRuntime::Snapshot>& previous,
		const std::shared_ptr<const UnifiedProfileRuntime::Snapshot>& current,
		std::string& value, double aspect, double previousAspect)
	{
		if (IsSourceAspectVariable(name))
		{
			const double ratio = name == "source_aspect" ? aspect : previousAspect;
			return ratio > 0 && StateVariables::Value::Number(ratio).ToExpressionText(value);
		}
		if (name == "event") { value = event; return true; }
		if (name == "event_reason") { value = reason; return true; }
		const std::string previousProfile = "previous_profile.";
		if (name.size() > previousProfile.size() &&
			name.compare(0, previousProfile.size(), previousProfile) == 0)
			return previous && previous->LookupVariable("profile." +
				name.substr(previousProfile.size()), value);
		const std::string previousValue = "previous.";
		if (name.size() > previousValue.size() &&
			name.compare(0, previousValue.size(), previousValue) == 0)
			return previous && previous->LookupVariable(
				name.substr(previousValue.size()), value);
		return current && current->LookupVariable(name, value);
	}
}


namespace UnifiedProfileRuntime
{
	Runtime::Runtime()
	{
		std::atomic_store(&m_snapshot, std::shared_ptr<const Snapshot>());
	}


	bool Runtime::Initialize(const ConfigFile& config,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		std::string& error)
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		error.clear();
		if (m_initialized)
		{
			error = "unified profile runtime is already initialized";
			return false;
		}
		RendererProfileConfig::Model model;
		if (!RendererProfileConfig::Read(config, model, error))
			return false;

		m_model = std::move(model);
		m_configuration = std::make_shared<const ConfigFile>(config);
		m_configPath = config.GetLoadedPath();
		m_statePath = HasPersistentGroups(m_model) ?
			RendererProfileConfig::StatePath(config) : std::string();
		RendererProfileConfig::Selections restored;
		if (!m_statePath.empty() &&
			!LoadPersistedSelections(restored, error))
			return false;

		m_sessionOverrideGroups.clear();
		std::shared_ptr<const Snapshot> initial;
		if (!BuildSnapshot(restored, m_sessionOverrideGroups, sourceValues, 1, initial, error))
			return false;

		m_generation = 1;
		m_initialized = true;
		std::atomic_store(&m_snapshot, initial);
		DebugLog::Log(
			"unified profile runtime initialized state=%s viewport=%s aspect=%s generation=%llu",
			m_statePath.c_str(), initial->viewport.profile.c_str(),
			initial->viewport.screenAspect.Canonical().c_str(),
			static_cast<unsigned long long>(initial->generation));
		return true;
	}


	bool Runtime::Reload(const ConfigFile& config,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		RefreshResult& result, std::string& error, bool stateOnly)
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		result = {};
		error.clear();
		if (!m_initialized)
		{
			error = "unified profile runtime is not initialized";
			return false;
		}

		RendererProfileConfig::Model candidateModel;
		if (!RendererProfileConfig::Read(config, candidateModel, error))
			return false;

		const std::shared_ptr<const Snapshot> previous =
			std::atomic_load(&m_snapshot);
		RendererProfileConfig::Model previousModel = std::move(m_model);
		const auto previousConfiguration = m_configuration;
		m_configuration = std::make_shared<const ConfigFile>(config);
		const std::string previousConfigPath = m_configPath;
		const std::string previousStatePath = m_statePath;
		m_model = std::move(candidateModel);
		m_configPath = config.GetLoadedPath();
		m_statePath = HasPersistentGroups(m_model) ?
			RendererProfileConfig::StatePath(config) : std::string();

		std::shared_ptr<const Snapshot> candidate;
		RendererProfileConfig::Selections manual = previous ?
			previous->manualSelections :
			RendererProfileConfig::Selections();
		std::set<std::string> sessionOverrides = m_sessionOverrideGroups;
		for (auto selection = manual.begin(); selection != manual.end();)
		{
			const auto group = std::find_if(m_model.groups.begin(),
				m_model.groups.end(), [&selection](
					const RendererProfileConfig::Group& candidate)
				{
					return candidate.name == selection->first;
				});
			const bool valid = group != m_model.groups.end() &&
				IsValidSelection(*group, selection->second);
			if (!valid)
			{
				sessionOverrides.erase(selection->first);
				selection = manual.erase(selection);
			}
			else
				++selection;
		}
		// An existing action or shortcut may have selected Rendering before
		// contextual rules were configured. Let a newly configured route apply.
		if (previousModel.displayRuleInputs.empty() && !m_model.displayRuleInputs.empty())
			sessionOverrides.erase("display");
		const auto reloadSource = [&](const std::string& name, std::string& value)
		{
			if (!m_model.displayRuleInputs.empty())
			{
				if (previous->LookupVariable(name, value))
					return true;
				// Renderer and refresh are application facts that may be newly
				// referenced by the candidate rules.
				if (name != "renderer" && name != "actual_refresh")
					return false;
			}
			return sourceValues && sourceValues(name, value);
		};
		const bool built = stateOnly ?
			BuildStateSnapshot(*previous, manual, sessionOverrides, candidate, error) :
			BuildSnapshot(manual, sessionOverrides, reloadSource, m_generation + 1, candidate, error);
		if (!built)
		{
			m_model = std::move(previousModel);
			m_configuration = previousConfiguration;
			m_configPath = previousConfigPath;
			m_statePath = previousStatePath;
			return false;
		}
		result.changed = !previous || !SameEffectiveState(*previous, *candidate);
		result.rendererChanged = !previous ||
			GroupSelection(previous->effectiveSelections, "display") !=
				GroupSelection(candidate->effectiveSelections, "display");
		// A live switch back to Remember Last makes a selection chosen in this
		// session durable. If nobody chose one, the prior disk record stays dormant
		// until a future launch or a new selection.
		auto durableBefore = manual;
		for (const auto& group : m_model.groups)
		{
			const auto* oldGroup = RendererProfileConfig::FindGroup(previousModel, group.name);
			if (oldGroup && !oldGroup->persistSelection && group.persistSelection)
				durableBefore.erase(group.name);
		}
		if ((result.changed && !CollectTransitionActionInvocations(previous,
			candidate, "configuration", result.actions, error)) ||
			!PersistSelections(durableBefore, manual, error))
		{
			m_model = std::move(previousModel);
			m_configuration = previousConfiguration;
			m_configPath = previousConfigPath;
			m_statePath = previousStatePath;
			return false;
		}

		++m_generation;
		m_sessionOverrideGroups = std::move(sessionOverrides);
		std::atomic_store(&m_snapshot, candidate);
		result.snapshot = candidate;
		DebugLog::Log(
			"unified profile configuration reloaded viewport=%s aspect=%s generation=%llu changed=%d",
			candidate->viewport.profile.c_str(),
			candidate->viewport.hasScreenAspect ?
				candidate->viewport.screenAspect.Canonical().c_str() : "native",
			static_cast<unsigned long long>(candidate->generation),
			result.changed ? 1 : 0);
		return true;
	}


	bool Runtime::SelectKey(const std::string& key,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		SelectionResult& result, std::string& error)
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		result = {};
		error.clear();
		if (!m_initialized)
		{
			error = "unified profile runtime is not initialized";
			return false;
		}

		const DisplayRuleExpression::ValueLookup values = sourceValues ?
			sourceValues :
			[](const std::string&, std::string&) { return false; };
		using KeyGroups = RendererProfileConfig::KeySelectionGroups;
		const bool contextual = !m_model.displayRuleInputs.empty();
		if (!RendererProfileConfig::SelectForKey(m_model, key, values,
			result.selections, error, contextual ? KeyGroups::ExcludeRendering : KeyGroups::All))
			return false;
		if (contextual)
		{
			const auto previous = std::atomic_load(&m_snapshot);
			auto prospective = previous->effectiveSelections;
			for (const auto& selection : result.selections)
				prospective[selection.group] = selection.profiles;
			const auto routingValues = [&](const std::string& name, std::string& value)
			{
				return RendererProfileConfig::IsRenderingSelectionVariable(name) ?
					RendererProfileConfig::LookupRenderingSelectionVariable(
						m_model, prospective, name, value) : previous->LookupVariable(name, value);
			};
			std::vector<RendererProfileConfig::KeySelection> rendering;
			if (!RendererProfileConfig::SelectForKey(m_model, key, routingValues,
				rendering, error, KeyGroups::Rendering))
				return false;
			result.selections.insert(result.selections.end(), rendering.begin(), rendering.end());
		}
		return CommitSelections(values, "manual", result, error);
	}

	bool Runtime::SelectProfile(const std::string& requestedGroup,
		const std::string& requestedProfile, bool enabled,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		SelectionResult& result, std::string& error)
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		result = {};
		error.clear();
		// Config preserves the spelling of section headers for display, while
		// ConfigFile stores the runtime model under normalized section IDs.
		const std::string groupName = ConfigFile::NormalizeName(requestedGroup);
		const std::string profileName = ConfigFile::NormalizeName(requestedProfile);
		if (!m_initialized)
		{
			error = "unified profile runtime is not initialized";
			return false;
		}
		const auto group = std::find_if(m_model.groups.begin(), m_model.groups.end(),
			[&](const RendererProfileConfig::Group& candidate)
			{ return candidate.name == groupName; });
		if (group == m_model.groups.end() ||
			std::find(group->profiles.begin(), group->profiles.end(), profileName) ==
			group->profiles.end() || (!group->multiSelection && !enabled))
		{
			error = "profile is not available in the active VP configuration";
			return false;
		}
		const auto current = std::atomic_load(&m_snapshot);
		RendererProfileConfig::Selection selected;
		if (group->multiSelection)
		{
			if (current)
			{
				const auto active = current->effectiveSelections.find(groupName);
				if (active != current->effectiveSelections.end())
					selected = active->second;
			}
			selected.erase(std::remove(selected.begin(), selected.end(), profileName),
				selected.end());
			if (enabled)
			{
				if (profileName == group->defaultSelection)
					selected.clear();
				else selected.erase(std::remove(selected.begin(), selected.end(),
					group->defaultSelection), selected.end());
				selected.push_back(profileName);
			}
			if (selected.empty()) selected.push_back(group->defaultSelection);
			RendererProfileConfig::Selection ordered;
			for (const auto& member : group->profiles)
				if (std::find(selected.begin(), selected.end(), member) != selected.end())
					ordered.push_back(member);
			selected = std::move(ordered);
		}
		else selected = { profileName };
		result.selections.push_back({ groupName, selected, false });
		return CommitSelections(sourceValues, "manual", result, error);
	}

	bool Runtime::CommitSelections(
		const DisplayRuleExpression::ValueLookup& sourceValues,
		const std::string& reason, SelectionResult& result, std::string& error,
		const std::set<std::string>& activationChain)
	{
		const auto current = std::atomic_load(&m_snapshot);
		result.snapshot = current;
		if (result.selections.empty())
			return true;

		auto manual = current->manualSelections;
		auto sessionOverrides = m_sessionOverrideGroups;
		for (const auto& selection : result.selections)
		{
			if (selection.resetToAutomatic)
			{
				manual.erase(selection.group);
				sessionOverrides.erase(selection.group);
			}
			else
			{
				manual[selection.group] = selection.profiles;
				sessionOverrides.insert(selection.group);
			}
		}
		const bool explicitRendererTarget = std::any_of(result.selections.begin(),
			result.selections.end(), [](const RendererProfileConfig::KeySelection& entry)
			{ return !RendererProfileConfig::IsStateSection(entry.group); });
		std::shared_ptr<const Snapshot> candidate;
		const bool built = explicitRendererTarget ?
			BuildSnapshot(manual, sessionOverrides, sourceValues, m_generation + 1,
				candidate, error, &result.selections, !activationChain.empty()) :
			BuildStateSnapshot(*current, manual, sessionOverrides, candidate, error);
		if (!built)
			return false;
		if (SameEffectiveState(*current, *candidate) &&
			sessionOverrides == m_sessionOverrideGroups)
			return true;
		if (!CollectTransitionActionInvocations(current, candidate, reason,
			result.actions, error, activationChain) ||
			!PersistSelections(current->manualSelections, manual, error))
			return false;

		// The state transaction commits once, before any resulting events run.
		++m_generation;
		m_sessionOverrideGroups = std::move(sessionOverrides);
		std::atomic_store(&m_snapshot, candidate);
		result.changed = true;
		result.rendererChanged = (explicitRendererTarget && m_model.displayRuleInputs.empty()) ||
			GroupSelection(current->effectiveSelections, "display") !=
				GroupSelection(candidate->effectiveSelections, "display") ||
			std::any_of(result.selections.begin(), result.selections.end(),
				[&](const RendererProfileConfig::KeySelection& entry)
				{
					return !RendererProfileConfig::IsStateSection(entry.group) &&
						GroupSelection(current->effectiveSelections, entry.group) !=
							GroupSelection(candidate->effectiveSelections, entry.group);
				});
		result.snapshot = candidate;
		return true;
	}

	bool Runtime::PrepareManualAction(const std::string& requestedName,
		ActionInvocation& invocation, std::string& error) const
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		error.clear();
		const std::string name = ConfigFile::NormalizeName(requestedName);
		if (!m_initialized)
		{
			error = "unified profile runtime is not initialized";
			return false;
		}
		const auto action = std::find_if(m_model.actions.begin(), m_model.actions.end(),
			[&](const RendererProfileConfig::Model::EventAction& candidate)
			{ return candidate.name == name; });
		if (action == m_model.actions.end())
		{
			error = "action is not enabled in the active VP configuration";
			return false;
		}
		const auto snapshot = std::atomic_load(&m_snapshot);
		RendererProfileConfig::Model::EventAction expanded;
		bool usesAspect = false;
		const auto values = [this, &snapshot, &usesAspect](const std::string& variable,
			std::string& value)
		{
			usesAspect |= IsSourceAspectVariable(variable);
			return LookupActionValue(variable, "manual", "config-ui",
				snapshot, snapshot, value, m_sourceAspect.ratio, m_previousSourceAspect);
		};
		if (!EventActionLauncher::ExpandArgumentVariables(*action, values,
			expanded, error)) return false;
		expanded.delaySeconds = 0;
		invocation = { std::move(expanded), "manual", "config-ui", snapshot, snapshot };
		if (usesAspect) invocation.aspectRevision = m_aspectRevision;
		return true;
	}

	bool Runtime::SelectCycleKey(const std::string& key,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		SelectionResult& result, std::string& error)
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		result = {};
		error.clear();
		if (!m_initialized)
		{
			error = "unified profile runtime is not initialized";
			return false;
		}
		const DisplayRuleExpression::ValueLookup values = sourceValues ? sourceValues :
			[](const std::string&, std::string&) { return false; };
		const std::shared_ptr<const Snapshot> current = std::atomic_load(&m_snapshot);
		const RendererProfileConfig::Selections currentSelections = current ?
			current->effectiveSelections : RendererProfileConfig::Selections();
		if (!RendererProfileConfig::SelectCycleForKey(m_model, key,
			currentSelections, result.selections, error))
			return false;
		if (!result.selections.empty())
		{
			std::vector<RendererProfileConfig::KeySelection> stateSelections;
			if (!RendererProfileConfig::SelectForKey(m_model, key, values,
				stateSelections, error, RendererProfileConfig::KeySelectionGroups::State))
				return false;
			result.selections.insert(result.selections.end(),
				stateSelections.begin(), stateSelections.end());
		}
		return CommitSelections(values, "cycle", result, error);
	}

	bool Runtime::CollectStartupActionInvocations(
		std::vector<ActionInvocation>& actions, std::string& error)
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		actions.clear();
		error.clear();
		if (!m_initialized)
		{
			error = "unified profile runtime is not initialized";
			return false;
		}
		if (m_startupActionsCollected)
			return true;
		const auto snapshot = std::atomic_load(&m_snapshot);
		m_startupActionsCollected = true;
		return CollectActionInvocationsUnlocked("application.startup", "startup",
			snapshot, snapshot, actions, error);
	}

	bool Runtime::IsCurrentActionInvocation(const ActionInvocation& invocation) const
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		return IsCurrentActionInvocationUnlocked(invocation);
	}

	bool Runtime::IsCurrentActionInvocationUnlocked(const ActionInvocation& invocation) const
	{
		const auto current = std::atomic_load(&m_snapshot);
		if (!current || !invocation.current ||
			current->configuration != invocation.current->configuration ||
			(invocation.aspectRevision && invocation.aspectRevision != m_aspectRevision))
			return false;
		const auto unchangedGroup = [&](const std::string& group)
		{
			return SelectionRevision(*current, group) ==
				SelectionRevision(*invocation.current, group);
		};
		for (const auto& target : invocation.action.profileActivations)
			if (!unchangedGroup(target.first))
				return false;
		for (const auto& input : invocation.stateInputs)
			if (!unchangedGroup(input))
				return false;
		// A delayed action should not apply an intent for a profile transition
		// that another transaction has already superseded, even after A / B / A.
		if (invocation.event == "profile.changed" || invocation.event == "state.committed")
		{
			if (invocation.previous)
				for (const auto& revision : invocation.current->selectionRevisions)
					if (revision.second == invocation.current->generation &&
						!unchangedGroup(revision.first))
						return false;
		}
		else if (invocation.event.size() > 8 &&
			invocation.event.compare(invocation.event.size() - 8, 8, ".changed") == 0)
		{
			const std::string field = invocation.event.substr(0, invocation.event.size() - 8);
			if (RendererProfileConfig::IsStateSection(field) && !unchangedGroup(field))
				return false;
			if (field.rfind("profile.", 0) == 0 && !unchangedGroup(field.substr(8)))
				return false;
			if (field.rfind("source.", 0) == 0 &&
				SnapshotValueChanged(invocation.current, current, field.substr(7)))
				return false;
		}
		if (invocation.event == "manual" || invocation.action.when.empty())
			return true;
		const auto values = [&](const std::string& variable, std::string& value)
		{
			const auto eventValue = invocation.eventValues.find(variable);
			if (eventValue != invocation.eventValues.end())
			{
				value = eventValue->second;
				return true;
			}
			return LookupActionValue(variable, invocation.event, invocation.reason,
				invocation.previous, current, value, m_sourceAspect.ratio, m_previousSourceAspect);
		};
		int specificity = 0;
		std::string error;
		return invocation.action.whenExpression.Matches(values, specificity, error);
	}

	bool Runtime::ActivateProfiles(const ActionInvocation& invocation,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		SelectionResult& result, std::string& error)
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		result = {};
		error.clear();
		const auto current = std::atomic_load(&m_snapshot);
		result.snapshot = current;
		if (invocation.action.profileActivations.empty())
		{
			error = "action does not activate profiles";
			return false;
		}
		if (!IsCurrentActionInvocationUnlocked(invocation))
		{
			DebugLog::Log("profile activation skipped: action='%s' reason=superseded",
				invocation.action.name.c_str());
			return true;
		}
		auto chain = invocation.activationChain;
		if (!chain.insert(invocation.action.name).second)
			return true;

		std::vector<RendererProfileConfig::KeySelection> selections;
		bool retainRenderingTarget = false;
		for (const auto& target : invocation.action.profileActivations)
		{
			const auto* group = RendererProfileConfig::FindGroup(m_model, target.first);
			if (!group || !IsValidSelection(*group, target.second))
			{
				error = "profile activation target is unavailable: " + target.first;
				return false;
			}
			const auto& active = GroupSelection(current->effectiveSelections, target.first);
			auto selected = target.second;
			if (group->multiSelection && selected.front() != group->defaultSelection)
			{
				// Standard Shaders is additive, matching an ordinary profile enable.
				selected.clear();
				for (const auto& member : group->profiles)
					if (member != group->defaultSelection &&
						(std::find(active.begin(), active.end(), member) != active.end() ||
						 std::find(target.second.begin(), target.second.end(), member) != target.second.end()))
						selected.push_back(member);
			}
			if (active != selected)
				selections.push_back({ target.first, std::move(selected), false });
			else if (target.first == "display" && !m_model.displayRuleInputs.empty())
				retainRenderingTarget = true;
		}
		// A state change in the same action must not replace an explicitly
		// requested Rendering target just because it was already selected.
		if (retainRenderingTarget && !selections.empty())
			selections.push_back({ "display", GroupSelection(current->effectiveSelections, "display"), false });
		result.selections = std::move(selections);
		return CommitSelections(sourceValues, "action", result, error, chain);
	}

	bool Runtime::Refresh(
		const DisplayRuleExpression::ValueLookup& sourceValues,
		RefreshResult& result, std::string& error)
	{
		return Refresh(sourceValues, true, result, error);
	}


	bool Runtime::Refresh(
		const DisplayRuleExpression::ValueLookup& sourceValues,
		bool sourceContextAvailable, RefreshResult& result, std::string& error)
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		result = {};
		error.clear();
		if (!m_initialized)
		{
			error = "unified profile runtime is not initialized";
			return false;
		}
		const std::shared_ptr<const Snapshot> current =
			std::atomic_load(&m_snapshot);
		if (!sourceContextAvailable)
		{
			// An invalid capture state does not describe a new source. In
			// particular, it must not make rate rules disappear and expose an
			// otherwise incompatible persisted fallback selection.
			result.deferred = true;
			result.snapshot = current;
			return true;
		}
		std::shared_ptr<const Snapshot> candidate;
		auto sessionOverrides = m_sessionOverrideGroups;
		if (!BuildSnapshot(current->manualSelections,
			sessionOverrides, sourceValues,
			m_generation + 1, candidate, error))
			return false;
		if (SameEffectiveState(*current, *candidate))
		{
			m_sessionOverrideGroups = std::move(sessionOverrides);
			result.snapshot = current;
			return true;
		}
		if (!CollectTransitionActionInvocations(current, candidate, "source",
			result.actions, error))
			return false;
		++m_generation;
		m_sessionOverrideGroups = std::move(sessionOverrides);
		std::atomic_store(&m_snapshot, candidate);
		result.changed = true;
		result.snapshot = candidate;
		return true;
	}


	bool Runtime::ReapplyRules(
		const DisplayRuleExpression::ValueLookup& sourceValues,
		RefreshResult& result, std::vector<std::string>& clearedGroups,
		std::string& error)
	{
		return ReapplyRules(sourceValues, true, result, clearedGroups, error);
	}


	bool Runtime::ReapplyRules(
		const DisplayRuleExpression::ValueLookup& sourceValues,
		bool sourceContextAvailable, RefreshResult& result,
		std::vector<std::string>& clearedGroups, std::string& error)
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		result = {};
		clearedGroups.clear();
		error.clear();
		if (!m_initialized)
		{
			error = "unified profile runtime is not initialized";
			return false;
		}

		const std::shared_ptr<const Snapshot> current =
			std::atomic_load(&m_snapshot);
		if (!sourceContextAvailable)
		{
			// Do not discard a live shortcut or resolve durable fallbacks while
			// the source context is invalid. A later valid refresh is authoritative.
			result.deferred = true;
			result.snapshot = current;
			return true;
		}
		std::shared_ptr<const Snapshot> candidate;
		std::set<std::string> noOverrides;
		if (!BuildSnapshot(current->manualSelections, noOverrides, sourceValues,
			m_generation + 1, candidate, error, nullptr, false, true))
			return false;

		const bool effectiveChanged = !SameEffectiveState(*current, *candidate);
		if (effectiveChanged && !CollectTransitionActionInvocations(current,
			candidate, "rules-reapplied", result.actions, error))
			return false;

		clearedGroups.assign(m_sessionOverrideGroups.begin(),
			m_sessionOverrideGroups.end());
		m_sessionOverrideGroups.clear();
		if (!effectiveChanged)
		{
			result.snapshot = current;
			return true;
		}

		++m_generation;
		std::atomic_store(&m_snapshot, candidate);
		result.changed = true;
		result.snapshot = candidate;
		return true;
	}


	std::shared_ptr<const Snapshot> Runtime::GetSnapshot() const
	{
		return std::atomic_load(&m_snapshot);
	}


	bool Runtime::IsInitialized() const
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		return m_initialized;
	}


	std::string Runtime::StatePath() const
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		return m_statePath;
	}


	std::string Runtime::ConfigPath() const
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		return m_configPath;
	}


	void Runtime::ResetSourceAspect()
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		m_sourceAspect = {};
		m_previousSourceAspect = 0;
		++m_aspectRevision;
	}

	bool Runtime::ObserveSourceAspect(const DetectedPictureAspect& reading,
		std::vector<ActionInvocation>& actions, std::string& error)
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		actions.clear();
		error.clear();
		if (!m_initialized || !reading.sourceGeneration ||
			reading.sourceGeneration < m_sourceAspect.sourceGeneration)
			return true;
		if (reading.sourceGeneration != m_sourceAspect.sourceGeneration)
		{
			m_sourceAspect = {};
			m_sourceAspect.sourceGeneration = reading.sourceGeneration;
			m_previousSourceAspect = 0;
			++m_aspectRevision;
		}
		if (!reading.available || !std::isfinite(reading.ratio) || reading.ratio <= 0 ||
			reading.publicationGeneration <= m_sourceAspect.publicationGeneration)
			return true;
		const double before = m_sourceAspect.ratio;
		m_sourceAspect = reading;
		if (before == reading.ratio)
			return true;
		m_previousSourceAspect = before;
		++m_aspectRevision;
		if (before == 0) // First trusted measurement establishes a baseline.
			return true;
		const auto snapshot = std::atomic_load(&m_snapshot);
		return CollectActionInvocationsUnlocked("source.aspect.changed", "source",
			snapshot, snapshot, actions, error);
	}

	bool Runtime::HasActionForEvent(const std::string& event) const
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		return m_initialized && std::any_of(m_model.actions.begin(), m_model.actions.end(),
			[&](const auto& action) {
				return std::find(action.events.begin(), action.events.end(), event) != action.events.end();
			});
	}

	bool Runtime::CollectActionInvocations(const std::string& event,
		const std::string& reason,
		const std::shared_ptr<const Snapshot>& previous,
		const std::shared_ptr<const Snapshot>& current,
		std::vector<ActionInvocation>& actions, std::string& error,
		const EventActionLauncher::ActionValueLookup& eventValues) const
	{
		std::lock_guard<std::mutex> guard(m_mutex);
		actions.clear();
		error.clear();
		if (!m_initialized)
		{
			error = "unified profile runtime is not initialized";
			return false;
		}
		if (event == "application.startup")
		{
			error = "application.startup is dispatched by launch initialization";
			return false;
		}
		return CollectActionInvocationsUnlocked(event, reason, previous,
			current, actions, error, eventValues);
	}


	bool Runtime::CollectActionInvocationsUnlocked(const std::string& event,
		const std::string& reason,
		const std::shared_ptr<const Snapshot>& previous,
		const std::shared_ptr<const Snapshot>& current,
		std::vector<ActionInvocation>& actions, std::string& error,
		const EventActionLauncher::ActionValueLookup& eventValues,
		const std::set<std::string>& activationChain) const
	{
		const bool startup = event == "application.startup";
		if (!startup && !RendererProfileConfig::IsSupportedActionEvent(event))
		{
			error = "unsupported action event '" + event + "'";
			return false;
		}
		for (const RendererProfileConfig::Model::EventAction& action :
			m_model.actions)
		{
			const bool subscribed = startup ? action.evaluateAtStartup :
				std::find(action.events.begin(), action.events.end(), event) != action.events.end();
			if (!subscribed)
				continue;
			if (!action.profileActivations.empty() && activationChain.count(action.name))
			{
				DebugLog::Log("profile activation cycle suppressed: action='%s' event=%s",
					action.name.c_str(), event.c_str());
				continue;
			}
			std::set<std::string> stateInputs;
			for (const auto& variable : action.whenExpression.Variables())
				if (DisplayRuleExpression::IsStateVariable(variable))
					stateInputs.insert(variable.rfind("previous.", 0) == 0 ?
						variable.substr(9) : variable);
			bool usesAspect = event == "source.aspect.changed";
			const EventActionLauncher::ActionValueLookup values =
				[this, &event, &reason, &previous, &current, &eventValues, &stateInputs, &usesAspect](
					const std::string& variable, std::string& value)
				{
					if (DisplayRuleExpression::IsStateVariable(variable))
						stateInputs.insert(variable.rfind("previous.", 0) == 0 ?
							variable.substr(9) : variable);
					usesAspect |= IsSourceAspectVariable(variable);
					if (eventValues && eventValues(variable, value))
						return true;
					return LookupActionValue(variable, event, reason, previous,
						current, value, m_sourceAspect.ratio, m_previousSourceAspect);
				};
			int specificity = 0;
			std::string matchError;
			const bool matches = action.when.empty() ||
				action.whenExpression.Matches(values, specificity, matchError);
			if (!matches)
			{
				if (!matchError.empty())
					DebugLog::Log("event action '%s' evaluation for %s failed: %s",
						action.name.c_str(), event.c_str(), matchError.c_str());
				else
					DebugLog::Log(
						"event action '%s' did not match %s: condition=false rule=%s",
						action.name.c_str(), event.c_str(), action.when.c_str());
				continue;
			}
			RendererProfileConfig::Model::EventAction expanded;
			std::string expansionError;
			if (!EventActionLauncher::ExpandArgumentVariables(action, values,
				expanded, expansionError))
			{
				DebugLog::Log("event action '%s' expansion for %s failed: %s",
					action.name.c_str(), event.c_str(), expansionError.c_str());
				continue;
			}
			ActionInvocation invocation{ std::move(expanded), event, reason, previous, current };
			if (usesAspect) invocation.aspectRevision = m_aspectRevision;
			if (current && (event == "profile.changed" || event == "state.committed"))
				for (const auto& revision : current->selectionRevisions)
					if (revision.second == current->generation &&
						RendererProfileConfig::IsStateSection(revision.first))
						stateInputs.insert(revision.first);
			invocation.stateInputs = std::move(stateInputs);
			if (usesAspect || !action.profileActivations.empty() || !invocation.stateInputs.empty() ||
				RendererProfileConfig::IsStateSection(event))
			{
				invocation.activationChain = activationChain;
				if (eventValues)
					for (const auto& variable : action.whenExpression.Variables())
					{
						std::string value;
						if (eventValues(variable, value))
							invocation.eventValues.emplace(variable, std::move(value));
					}
			}
			actions.push_back(std::move(invocation));
		}
		return true;
	}


	bool Runtime::CollectTransitionActionInvocations(
		const std::shared_ptr<const Snapshot>& previous,
		const std::shared_ptr<const Snapshot>& current,
		const std::string& reason,
		std::vector<ActionInvocation>& actions, std::string& error,
		const std::set<std::string>& activationChain) const
	{
		actions.clear();
		if (!current)
			return true;
		for (const char* field :
			{ "eotf", "transfer", "colorspace", "primaries", "format",
			  "resolution", "scan", "hdr_metadata", "interlaced",
			  "source_rate", "cadence", "width", "height" })
			if (SnapshotValueChanged(previous, current, field) &&
				!CollectActionInvocationsUnlocked("source." +
					std::string(field) + ".changed", reason, previous, current,
					actions, error, {}, activationChain))
				return false;

		bool profileChanged = false;
		for (const auto& revision : current->selectionRevisions)
		{
			if (revision.second != current->generation)
				continue;
			profileChanged = true;
			const std::string& group = revision.first;
			const std::string event = RendererProfileConfig::IsStateSection(group) ?
				group + ".changed" : "profile." + group + ".changed";
			if (!CollectActionInvocationsUnlocked(event, reason, previous, current,
				actions, error, {}, activationChain))
				return false;
		}
		if (profileChanged && !CollectActionInvocationsUnlocked(
			"profile.changed", reason, previous, current, actions, error,
			{}, activationChain))
			return false;
		return CollectActionInvocationsUnlocked("state.committed", reason,
			previous, current, actions, error, {}, activationChain);
	}


	bool Runtime::LoadPersistedSelections(
		RendererProfileConfig::Selections& selections,
		std::string& error) const
	{
		selections.clear();
		error.clear();
		std::ifstream input(m_statePath);
		if (!input.is_open())
			return true;

		std::string line;
		while (std::getline(input, line))
		{
			std::string key;
			std::string value;
			if (!ReadStateEntry(line, key, value))
				continue;
			if (key == "screen_profile")
			{
				DebugLog::Log(
					"unified profile state ignored removed screen_profile=%s",
					value.c_str());
				continue;
			}
			const std::string groupName = key.rfind("profile.", 0) == 0 ?
				key.substr(8) : key;
			const auto* group = RendererProfileConfig::FindGroup(m_model, groupName);
			if (!group || !group->persistSelection ||
				(key.rfind("profile.", 0) != 0 && !group->stateOnly))
				continue;
			const auto parsed = RendererProfileConfig::ParseSelection(value);
			if (IsValidSelection(*group, parsed))
				selections[groupName] = parsed;
			else
				DebugLog::Log(
					"unified profile state ignored invalid selection %s=%s",
					groupName.c_str(), value.c_str());
		}

		return true;
	}


	bool Runtime::PersistSelections(
		const RendererProfileConfig::Selections& previous,
		const RendererProfileConfig::Selections& selections,
		std::string& error) const
	{
		error.clear();
		if (m_statePath.empty())
			return true;
		std::set<std::string> changedKeys;
		for (const auto& group : m_model.groups)
			if (group.persistSelection &&
				GroupSelection(previous, group.name) != GroupSelection(selections, group.name))
			{
				changedKeys.insert(StateKey(group.name));
				if (group.stateOnly)
					changedKeys.insert("profile." + group.name);
			}
		if (changedKeys.empty())
			return true;

		// The file also holds recovery and dormant selections for other groups.
		// Rewrite only the remembered groups changed by this transaction.
		std::vector<std::string> preservedLines;
		{
			std::ifstream existing(m_statePath);
			std::string line;
			while (std::getline(existing, line))
			{
				std::string key;
				std::string value;
				if (ReadStateEntry(line, key, value) &&
					((key == "screen_profile" && changedKeys.count("profile.viewport")) ||
					 changedKeys.count(key)))
					continue;
				if (line != "# Managed by VideoProcessor.")
					preservedLines.push_back(line);
			}
		}
		const std::string temporaryPath = m_statePath + ".tmp";
		std::ofstream output(temporaryPath,
			std::ios::out | std::ios::trunc);
		if (!output.is_open())
		{
			error = "cannot open temporary profile state '" +
				temporaryPath + "'";
			return false;
		}
		output << "# Managed by VideoProcessor.\n";
		for (const std::string& line : preservedLines)
			output << line << "\n";
		for (const RendererProfileConfig::Group& group : m_model.groups)
		{
			const std::string key = StateKey(group.name);
			if (!group.persistSelection || !changedKeys.count(key))
				continue;
			const auto selection = selections.find(group.name);
			if (selection != selections.end())
				output << key << ": " <<
					RendererProfileConfig::FormatSelection(selection->second) << "\n";
		}
		output.close();
		if (!output)
		{
			DeleteFileA(temporaryPath.c_str());
			error = "cannot write temporary profile state '" +
				temporaryPath + "'";
			return false;
		}
		if (!MoveFileExA(temporaryPath.c_str(), m_statePath.c_str(),
			MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			const DWORD code = GetLastError();
			DeleteFileA(temporaryPath.c_str());
			std::ostringstream message;
			message << "cannot commit profile state '" << m_statePath <<
				"' (Windows error " << code << ")";
			error = message.str();
			return false;
		}
		return true;
	}


	bool Runtime::BuildStateSnapshot(const Snapshot& previous,
		const RendererProfileConfig::Selections& manualSelections,
		std::set<std::string>& sessionOverrideGroups,
		std::shared_ptr<const Snapshot>& snapshot, std::string& error) const
	{
		// State transactions keep the committed renderer choices and source
		// facts even if the current capture context is temporarily invalid.
		auto next = std::make_shared<Snapshot>(previous);
		next->generation = m_generation + 1;
		next->configuration = m_configuration;
		next->manualSelections = manualSelections;
		auto variables = previous.variables.Values();
		for (auto entry = next->effectiveSelections.begin();
			entry != next->effectiveSelections.end();)
		{
			if (RendererProfileConfig::IsStateSection(entry->first) &&
				!RendererProfileConfig::FindGroup(m_model, entry->first))
			{
				next->selectionRevisions[entry->first] = next->generation;
				variables.erase(entry->first);
				entry = next->effectiveSelections.erase(entry);
			}
			else
				++entry;
		}
		for (const auto& group : m_model.groups)
		{
			if (!group.stateOnly)
				continue;
			const auto& manual = GroupSelection(manualSelections, group.name);
			const auto selected = manual.empty() ?
				RendererProfileConfig::Selection{ group.defaultSelection } : manual;
			if (GroupSelection(previous.effectiveSelections, group.name) != selected)
				next->selectionRevisions[group.name] = next->generation;
			next->effectiveSelections[group.name] = selected;
			variables[group.name] = StateVariables::Value::Text(selected.front());
		}
		if (!m_model.displayRuleInputs.empty())
		{
			if (!ResolveContextualRendering(&previous, manualSelections, sessionOverrideGroups,
				next->effectiveSelections, previous.variables.ExpressionLookup(), false, error))
				return false;
			const auto& selected = GroupSelection(next->effectiveSelections, "display");
			if (GroupSelection(previous.effectiveSelections, "display") != selected)
			{
				next->selectionRevisions["display"] = next->generation;
				if (selected.empty())
					variables.erase("profile.display");
				else
					variables["profile.display"] =
						StateVariables::Value::Text(RendererProfileConfig::FormatSelection(selected));
			}
		}
		next->variables = StateVariables::Snapshot(next->generation, variables);
		snapshot = std::move(next);
		return true;
	}

	bool Runtime::ResolveContextualRendering(const Snapshot* previous,
		const RendererProfileConfig::Selections& manualSelections,
		std::set<std::string>& sessionOverrideGroups,
		RendererProfileConfig::Selections& effective,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		bool reapplyRules, std::string& error) const
	{
		const auto routeValues = [&](const std::string& name, std::string& value)
		{
			return RendererProfileConfig::IsRenderingSelectionVariable(name) ?
				RendererProfileConfig::LookupRenderingSelectionVariable(
					m_model, effective, name, value) : sourceValues(name, value);
		};
		const bool inputsChanged = previous && std::any_of(m_model.displayRuleInputs.begin(),
			m_model.displayRuleInputs.end(), [&](const std::string& name)
			{
				std::string before, after;
				const bool hadBefore = previous->LookupVariable(name, before);
				const bool hasAfter = routeValues(name, after);
				if (hadBefore != hasAfter)
					return true;
				if (DisplayRuleExpression::IsProfileSelectionVariable(name))
					return DisplayRuleExpression::NormalizeProfileComparisonName(before) !=
						DisplayRuleExpression::NormalizeProfileComparisonName(after);
				return ConfigFile::NormalizeName(before) != ConfigFile::NormalizeName(after);
			});
		if (inputsChanged)
			sessionOverrideGroups.erase("display");
		if (sessionOverrideGroups.count("display"))
			return true;

		RendererProfileConfig::Selection selected;
		if (previous && !inputsChanged && !reapplyRules &&
			previous->configuration == m_configuration)
			selected = GroupSelection(previous->effectiveSelections, "display");
		else
		{
			const auto* group = RendererProfileConfig::FindGroup(m_model, "display");
			RendererProfileConfig::AutomaticSelection automatic;
			if (!RendererProfileConfig::SelectAutomaticGroup(m_model, *group,
				routeValues, automatic, error))
				return false;
			const auto& manual = GroupSelection(manualSelections, "display");
			if (!manual.empty() && (automatic.configuredDefault || automatic.profiles.empty()))
				selected = manual;
			else
				selected = std::move(automatic.profiles);
		}
		if (selected.empty())
			effective.erase("display");
		else
			effective["display"] = std::move(selected);
		return true;
	}

	bool Runtime::BuildSnapshot(
		const RendererProfileConfig::Selections& manualSelections,
		std::set<std::string>& sessionOverrideGroups,
		const DisplayRuleExpression::ValueLookup& sourceValues,
		uint64_t generation, std::shared_ptr<const Snapshot>& snapshot,
		std::string& error,
		const std::vector<RendererProfileConfig::KeySelection>* selections,
		bool nativeAction, bool reapplyRules) const
	{
		error.clear();
		const auto previous = std::atomic_load(&m_snapshot);
		const DisplayRuleExpression::ValueLookup values = sourceValues ?
			sourceValues :
			[](const std::string&, std::string&) { return false; };
		const bool targetedSelection = selections &&
			(nativeAction || !m_model.displayRuleInputs.empty()) &&
			std::none_of(selections->begin(), selections->end(),
				[](const RendererProfileConfig::KeySelection& entry) { return entry.resetToAutomatic; });
		RendererProfileConfig::Selections effective = manualSelections;
		if (targetedSelection)
		{
			// Keep the committed inputs of unrelated groups. Rendering may
			// respond to an actual change in one of its configured inputs below.
			effective = previous->effectiveSelections;
			for (const auto& target : *selections)
				effective[target.group] = target.profiles;
		}
		else
		{
			std::vector<RendererProfileConfig::AutomaticSelection> automatic;
			if (!RendererProfileConfig::SelectAutomatic(
				m_model, values, automatic, error))
				return false;

			// A saved key selection is a fallback for groups without a matching rule.
			// Source-driven rules can move persisted settings, while an explicit
			// shortcut is a deliberate session override until this process exits.
			for (const RendererProfileConfig::AutomaticSelection& selection :
				automatic)
			{
				const RendererProfileConfig::Group* group = nullptr;
				for (const RendererProfileConfig::Group& candidate : m_model.groups)
					if (candidate.name == selection.group)
					{
						group = &candidate;
						break;
					}
				if (!group)
					continue;
				// A configured default supplies an otherwise-unselected group; it is
				// not a source rule and must not cancel an operator shortcut. A real
				// when: match remains authoritative over persisted state.
				if ((!selection.configuredDefault &&
					sessionOverrideGroups.find(selection.group) ==
						sessionOverrideGroups.end()) ||
					effective.find(selection.group) == effective.end())
					effective[selection.group] = selection.profiles;
			}
		}

		std::map<std::string, StateVariables::Value> variables;
		const auto publish = [&](const char* name)
		{
			if (targetedSelection)
			{
				if (const auto* value = previous->variables.Find(name))
					variables.emplace(name, *value);
			}
			else
				PublishSourceVariable(values, name, variables);
		};
		for (const char* name : SourceVariableNames)
			publish(name);
		for (const char* name : AdditionalRenderingSourceNames)
			if (m_model.displayRuleInputs.count(name))
				publish(name);

		const bool explicitRendering = selections &&
			std::any_of(selections->begin(), selections->end(), IsExplicitRenderingSelection);
		if (!m_model.displayRuleInputs.empty() && !explicitRendering)
		{
			const auto capturedSource = [&](const std::string& name, std::string& value)
			{
				const auto found = variables.find(name);
				return found != variables.end() && found->second.ToExpressionText(value);
			};
			if (!ResolveContextualRendering(previous.get(), manualSelections, sessionOverrideGroups,
				effective, capturedSource, reapplyRules, error))
				return false;
		}

		std::string viewportProfile = "default";
		const auto selectedViewport = effective.find("viewport");
		if (selectedViewport != effective.end() &&
			!selectedViewport->second.empty())
			viewportProfile = selectedViewport->second.front();
		RendererProfileConfig::ResolvedViewport viewport;
		if (!RendererProfileConfig::ResolveViewport(
			m_model, viewportProfile, generation, viewport, error))
			return false;
		const auto selectedZoom = effective.find("zoom");
		if (selectedZoom != effective.end() && !selectedZoom->second.empty() &&
			!RendererProfileConfig::ResolveZoom(m_model, selectedZoom->second.front(),
				viewport, error))
			return false;
        // Subtitle policy is independent of Screen and Zoom. Old controls are ignored.
        viewport.subtitleFit = false;
        viewport.subtitleHoldMilliseconds = RendererProfileConfig::DEFAULT_CLASSIC_SUBTITLE_HOLD_MS;
        viewport.subtitleEngageDriftMilliseconds = RendererProfileConfig::DEFAULT_CLASSIC_SUBTITLE_ENGAGE_DRIFT_MS;
        viewport.subtitleReleaseDriftMilliseconds = RendererProfileConfig::DEFAULT_CLASSIC_SUBTITLE_RELEASE_DRIFT_MS;
        viewport.subtitlePaddingPixels = 0;
        viewport.subtitleTargetBufferPixels = RendererProfileConfig::DEFAULT_SUBTITLE_TARGET_BUFFER_PIXELS;
        const auto selectedSubtitles = effective.find("subtitles");
        if (selectedSubtitles != effective.end() && !selectedSubtitles->second.empty()) {
            const auto p = m_model.profiles.find("subtitles." + selectedSubtitles->second.front());
            if (p != m_model.profiles.end()) {
                RendererProfileConfig::ApplySubtitleHdrAnalysisSettings(p->second,viewport);
                const auto type=p->second.settings.find("type");
                viewport.subtitleFit = type==p->second.settings.end() || ConfigFile::NormalizeName(type->second)=="classic";
                if (viewport.subtitleFit) viewport.subtitlePaddingPixels = RendererProfileConfig::DEFAULT_CLASSIC_SUBTITLE_PADDING_PIXELS;
                const auto offset=p->second.settings.find("offset_pixels");
                if(offset!=p->second.settings.end()) RendererProfileConfig::ParseInteger(offset->second,0,500,viewport.subtitlePaddingPixels);
                if(viewport.subtitleFit) {
                    const auto& values=p->second.settings;
                    auto get=[&](const char* key) { auto it=values.find(key); return it==values.end()?std::string():it->second; };
                    double seconds=0;
                    if(DisplayRuleExpression::ParseNumber(get("subtitle_hold_seconds"),seconds)) viewport.subtitleHoldMilliseconds=static_cast<uint64_t>(std::llround(seconds*1000));
                    int n=0;
                    if(RendererProfileConfig::ParseInteger(get("subtitle_engage_drift_ms"),0,30000,n)) viewport.subtitleEngageDriftMilliseconds=n;
                    if(RendererProfileConfig::ParseInteger(get("subtitle_release_drift_ms"),0,30000,n)) viewport.subtitleReleaseDriftMilliseconds=n;
                    if(RendererProfileConfig::ParseInteger(get("subtitle_target_buffer_pixels"),0,50,n)) viewport.subtitleTargetBufferPixels=n;
                }
            }
        }
		RendererProfileConfig::ResolvedQueue queue;
		queue.delay = m_model.delayDefaults;
		const auto selectedQueue = effective.find("queue");
		if (selectedQueue != effective.end() && !selectedQueue->second.empty() &&
			!RendererProfileConfig::ResolveQueue(
				m_model, selectedQueue->second.front(), queue, error))
			return false;
		RendererProfileConfig::ResolvedLldv lldv;
		const auto selectedLldv = effective.find("lldv");
		if (selectedLldv != effective.end() && !selectedLldv->second.empty() &&
			!RendererProfileConfig::ResolveLldv(
				m_model, selectedLldv->second.front(), lldv, error))
			return false;

		variables["viewport_profile"] =
			StateVariables::Value::Text(viewport.profile);
		variables["zoom_profile"] =
			StateVariables::Value::Text(viewport.zoomProfile);
		variables["screen_aspect"] =
			StateVariables::Value::Aspect(viewport.screenAspect);
		variables["vertical_alignment"] =
			StateVariables::Value::Text(viewport.verticalAlignment);
		variables["anamorphic_scale"] =
			StateVariables::Value::Aspect(viewport.anamorphicScale);
		variables["automatic_crop"] =
			StateVariables::Value::Boolean(viewport.automaticCrop);
		variables["ar_oscillation_protection_seconds"] =
			StateVariables::Value::Number(viewport.arOscillationProtectionMs / 1000.0);
		variables["crop_narrower_content_to_fill_screen"] =
			StateVariables::Value::Boolean(
				viewport.cropNarrowerContentToFillScreen);
		if (viewport.hasCropNarrowerContentAspectLimit)
			variables["crop_narrower_content_aspect_limit"] =
				StateVariables::Value::Aspect(
					viewport.cropNarrowerContentAspectLimit);
		variables["crop_wider_content_to_fill_screen"] =
			StateVariables::Value::Boolean(
				viewport.cropWiderContentToFillScreen);
		if (viewport.hasCropWiderContentAspectLimit)
			variables["crop_wider_content_aspect_limit"] =
				StateVariables::Value::Aspect(
					viewport.cropWiderContentAspectLimit);
		if (viewport.hasFixedCropAspect)
			variables["fixed_crop_aspect"] = StateVariables::Value::Aspect(
				viewport.fixedCropAspect);
		variables["subtitle_fit"] =
			StateVariables::Value::Boolean(viewport.subtitleFit);
		variables["hdr_peak_analysis_picture_only"] =
			StateVariables::Value::Boolean(
				viewport.hdrPeakAnalysisPictureOnly);
		variables["hdr_peak_analysis_motion_compensation"] =
			StateVariables::Value::Boolean(
				viewport.hdrPeakAnalysisMotionCompensation);
		variables["hdr_peak_analysis_height_percent"] =
			StateVariables::Value::Number(
				static_cast<double>(viewport.hdrPeakAnalysisHeightPercent));
		variables["hdr_peak_analysis_position"] =
			StateVariables::Value::Text(viewport.hdrPeakAnalysisPosition);
		variables["subtitle_hold_seconds"] =
			StateVariables::Value::Number(
				viewport.subtitleHoldMilliseconds / 1000.0);
		variables["subtitle_engage_drift_ms"] =
			StateVariables::Value::Number(
				static_cast<double>(viewport.subtitleEngageDriftMilliseconds));
		variables["subtitle_release_drift_ms"] =
			StateVariables::Value::Number(
				static_cast<double>(viewport.subtitleReleaseDriftMilliseconds));
		variables["subtitle_padding_pixels"] =
			StateVariables::Value::Number(
				static_cast<double>(viewport.subtitlePaddingPixels));
		variables["subtitle_target_buffer_pixels"] =
			StateVariables::Value::Number(
				static_cast<double>(viewport.subtitleTargetBufferPixels));
		variables["viewport_generation"] =
			StateVariables::Value::Number(
				static_cast<double>(generation));
		for (const auto& selection : effective)
		{
			if (selection.second.empty()) continue;
			const bool stateOnly = RendererProfileConfig::IsStateSection(selection.first);
			variables[stateOnly ? selection.first : "profile." + selection.first] =
				StateVariables::Value::Text(
					RendererProfileConfig::FormatSelection(selection.second));
			if (selection.first == "viewport")
			{
				std::string label = selection.second.front();
				const auto profile = m_model.profiles.find(
					"viewport." + selection.second.front());
				if (profile != m_model.profiles.end() && !profile->second.label.empty())
					label = profile->second.label;
				variables["screen_config"] =
					StateVariables::Value::Text(label);
				variables["profile.viewport_name"] =
					StateVariables::Value::Text(label);
			}
			else if (selection.first == "zoom")
			{
				std::string label = selection.second.front();
				const auto profile = m_model.profiles.find(
					"zoom." + selection.second.front());
				if (profile != m_model.profiles.end() && !profile->second.label.empty())
					label = profile->second.label;
				variables["zoom_config"] = StateVariables::Value::Text(label);
				variables["profile.zoom_name"] =
					StateVariables::Value::Text(label);
			}
		}

		std::shared_ptr<Snapshot> next(new Snapshot());
		next->configuration = m_configuration;
		next->generation = generation;
		next->manualSelections = manualSelections;
		next->effectiveSelections = effective;
		if (previous)
			for (const auto& entry : previous->effectiveSelections)
				if (!effective.count(entry.first))
					next->selectionRevisions[entry.first] = generation;
		for (const auto& entry : effective)
			next->selectionRevisions[entry.first] = previous &&
				GroupSelection(previous->effectiveSelections, entry.first) == entry.second ?
				SelectionRevision(*previous, entry.first) : generation;
		next->managesShaderProfiles = std::any_of(m_model.groups.begin(),
			m_model.groups.end(), [](const RendererProfileConfig::Group& group)
			{
				return group.name == "nls" ||
					group.name == "standard_shaders";
			});
		next->viewport = viewport;
		next->queue = queue;
		next->lldv = lldv;
        const auto selectedDisplay = effective.find("output_display");
        if (selectedDisplay != effective.end() && !selectedDisplay->second.empty()) {
            const auto& name = selectedDisplay->second.front();
            next->outputDisplayMonitor = RendererProfileConfig::ResolveOutputDisplayMonitor(m_model, name);
            next->preferIndependentFlip = RendererProfileConfig::PreferIndependentFlip(m_model, name);
        }
		next->variables = StateVariables::Snapshot(
			generation, variables);
		snapshot = next;
		return true;
	}

}
