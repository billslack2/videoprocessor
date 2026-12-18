#pragma once

#include "RendererProfileConfig.h"
#include "EventActionLauncher.h"
#include "StateVariables.h"
#include "AspectRatioOsd.h"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>


namespace UnifiedProfileRuntime
{
	struct Snapshot
	{
		uint64_t generation = 0;
		// Parsed once per accepted configuration, shared across source/profile updates.
		std::shared_ptr<const ConfigFile> configuration;
		// Manual selections are durable user choices. Effective selections also
		// include configured defaults and automatic source-driven choices.
		RendererProfileConfig::Selections manualSelections;
		RendererProfileConfig::Selections effectiveSelections;
		bool managesShaderProfiles = false;
		RendererProfileConfig::ResolvedViewport viewport;
		RendererProfileConfig::ResolvedQueue queue;
		RendererProfileConfig::ResolvedLldv lldv;
        std::string outputDisplayMonitor;
        bool preferIndependentFlip = true;
		StateVariables::Snapshot variables;
		// Last effective transition per group, also retained when a group is removed.
		std::map<std::string, uint64_t> selectionRevisions;

		bool LookupVariable(const std::string& name, std::string& value) const
		{
			return variables.Lookup(name, value);
		}
	};

	// A resolved action launch request. Matching happens against the immutable
	// snapshots at the transition boundary; the UI owns asynchronous process
	// launch and cancellation.
	struct ActionInvocation
	{
		RendererProfileConfig::Model::EventAction action;
		std::string event;
		std::string reason;
		std::shared_ptr<const Snapshot> previous;
		std::shared_ptr<const Snapshot> current;
		std::map<std::string, std::string> eventValues;
		std::set<std::string> stateInputs;
		std::set<std::string> activationChain;
		uint64_t aspectRevision = 0;
	};

	struct SelectionResult
	{
		bool changed = false;
		bool rendererChanged = false;
		std::vector<RendererProfileConfig::KeySelection> selections;
		std::shared_ptr<const Snapshot> snapshot;
		std::vector<ActionInvocation> actions;
	};

	struct RefreshResult
	{
		bool changed = false;
		bool rendererChanged = false;
		// Source-driven rules were deliberately left on the committed snapshot
		// because capture has no valid source context yet.
		bool deferred = false;
		std::shared_ptr<const Snapshot> snapshot;
		std::vector<ActionInvocation> actions;
	};

	// Application-owned coordinator for unified profile selection. Renderer
	// backends consume Snapshot values; they do not parse keys or persist state.
	class Runtime
	{
	public:
		Runtime();

		bool Initialize(const ConfigFile& config,
			const DisplayRuleExpression::ValueLookup& sourceValues,
			std::string& error);

		// Replaces the parsed configuration while retaining valid manual profile
		// selections. The newly resolved snapshot is published atomically only
		// after the complete candidate configuration has resolved successfully.
		bool Reload(const ConfigFile& config,
			const DisplayRuleExpression::ValueLookup& sourceValues,
			RefreshResult& result, std::string& error,
			bool stateOnly = false);

		bool SelectKey(const std::string& key,
			const DisplayRuleExpression::ValueLookup& sourceValues,
			SelectionResult& result, std::string& error);
		bool SelectProfile(const std::string& group, const std::string& profile,
			bool enabled, const DisplayRuleExpression::ValueLookup& sourceValues,
			SelectionResult& result, std::string& error);
		void ResetSourceAspect();
		bool ObserveSourceAspect(const DetectedPictureAspect& reading,
			std::vector<ActionInvocation>& actions, std::string& error);
		bool PrepareManualAction(const std::string& name,
			ActionInvocation& invocation, std::string& error) const;
		bool CollectStartupActionInvocations(std::vector<ActionInvocation>& actions,
			std::string& error);
		bool ActivateProfiles(const ActionInvocation& invocation,
			const DisplayRuleExpression::ValueLookup& sourceValues,
			SelectionResult& result, std::string& error);
		bool IsCurrentActionInvocation(const ActionInvocation& invocation) const;

		// Advances each ordered group whose profiles share this cycle key.
		bool SelectCycleKey(const std::string& key,
			const DisplayRuleExpression::ValueLookup& sourceValues,
			SelectionResult& result, std::string& error);

		// Re-resolves automatic profiles after source state changes. Persisted
		// choices are fallbacks; a live shortcut remains a session override.
		bool Refresh(const DisplayRuleExpression::ValueLookup& sourceValues,
			RefreshResult& result, std::string& error);
		bool Refresh(const DisplayRuleExpression::ValueLookup& sourceValues,
			bool sourceContextAvailable, RefreshResult& result,
			std::string& error);

		// Releases every live shortcut override and immediately resolves the
		// configured rules again. Durable manual selections remain available as
		// fallbacks and are not rewritten.
		bool ReapplyRules(const DisplayRuleExpression::ValueLookup& sourceValues,
			RefreshResult& result, std::vector<std::string>& clearedGroups,
			std::string& error);
		bool ReapplyRules(const DisplayRuleExpression::ValueLookup& sourceValues,
			bool sourceContextAvailable, RefreshResult& result,
			std::vector<std::string>& clearedGroups, std::string& error);

		// Emits an event against the current committed snapshot. This is used for
		// renderer-ready, which has no profile transition of its own.
		bool CollectActionInvocations(const std::string& event,
			const std::string& reason,
			const std::shared_ptr<const Snapshot>& previous,
			const std::shared_ptr<const Snapshot>& current,
			std::vector<ActionInvocation>& actions, std::string& error,
			const EventActionLauncher::ActionValueLookup& eventValues = {}) const;

		std::shared_ptr<const Snapshot> GetSnapshot() const;
		bool HasActionForEvent(const std::string& event) const;
		bool IsInitialized() const;
		std::string StatePath() const;
		std::string ConfigPath() const;

	private:
		bool IsCurrentActionInvocationUnlocked(const ActionInvocation& invocation) const;
		bool CommitSelections(
			const DisplayRuleExpression::ValueLookup& sourceValues,
			const std::string& reason, SelectionResult& result, std::string& error,
			const std::set<std::string>& activationChain = {});
		bool LoadPersistedSelections(
			RendererProfileConfig::Selections& selections,
			std::string& error) const;
		bool PersistSelections(
			const RendererProfileConfig::Selections& previous,
			const RendererProfileConfig::Selections& selections,
			std::string& error) const;
		bool BuildStateSnapshot(const Snapshot& previous,
			const RendererProfileConfig::Selections& manualSelections,
			std::set<std::string>& sessionOverrideGroups,
			std::shared_ptr<const Snapshot>& snapshot, std::string& error) const;
		bool BuildSnapshot(
			const RendererProfileConfig::Selections& manualSelections,
			std::set<std::string>& sessionOverrideGroups,
			const DisplayRuleExpression::ValueLookup& sourceValues,
			uint64_t generation, std::shared_ptr<const Snapshot>& snapshot,
			std::string& error,
			const std::vector<RendererProfileConfig::KeySelection>* selections = nullptr,
			bool nativeAction = false, bool reapplyRules = false) const;
		bool ResolveContextualRendering(const Snapshot* previous,
			const RendererProfileConfig::Selections& manualSelections,
			std::set<std::string>& sessionOverrideGroups,
			RendererProfileConfig::Selections& effective,
			const DisplayRuleExpression::ValueLookup& sourceValues,
			bool reapplyRules, std::string& error) const;
		bool CollectTransitionActionInvocations(
			const std::shared_ptr<const Snapshot>& previous,
			const std::shared_ptr<const Snapshot>& current,
			const std::string& reason,
			std::vector<ActionInvocation>& actions, std::string& error,
			const std::set<std::string>& activationChain = {}) const;
		bool CollectActionInvocationsUnlocked(const std::string& event,
			const std::string& reason,
			const std::shared_ptr<const Snapshot>& previous,
			const std::shared_ptr<const Snapshot>& current,
			std::vector<ActionInvocation>& actions, std::string& error,
			const EventActionLauncher::ActionValueLookup& eventValues = {},
			const std::set<std::string>& activationChain = {}) const;

		// Action-only data. An aspect change must not rebuild rendering profiles.
		DetectedPictureAspect m_sourceAspect;
		double m_previousSourceAspect = 0;
		uint64_t m_aspectRevision = 0;
		mutable std::mutex m_mutex;
		RendererProfileConfig::Model m_model;
		std::shared_ptr<const ConfigFile> m_configuration;
		std::string m_statePath;
		std::string m_configPath;
		bool m_initialized = false;
		bool m_startupActionsCollected = false;
		uint64_t m_generation = 0;
		// Runtime-only origin state. Keep it outside Snapshot because Snapshot is
		// passed across the separately deployed VP Renderer DLL boundary.
		std::set<std::string> m_sessionOverrideGroups;
		std::shared_ptr<const Snapshot> m_snapshot;
	};
}
